#include "util/xdg_activation.hpp"

#include <glibmm/main.h>
#include <spdlog/spdlog.h>

#include <algorithm>
#include <cstring>

#include "client.hpp"
#include "xdg-activation-v1-client-protocol.h"

namespace waybar::util {

// The compositor normally answers within a frame; a click must not feel delayed when it doesn't
static constexpr unsigned TOKEN_TIMEOUT_MS = 200;
// The first version with wl_pointer.release, and before the events that later ones add
static constexpr uint32_t SEAT_VERSION = 3;

static const struct wl_registry_listener REGISTRY_LISTENER = {
    .global =
        [](void* data, struct wl_registry* registry, uint32_t name, const char* interface,
           uint32_t version) {
          static_cast<XdgActivation*>(data)->handleGlobal(registry, name, interface, version);
        },
    .global_remove =
        [](void* data, struct wl_registry* /*registry*/, uint32_t name) {
          static_cast<XdgActivation*>(data)->handleGlobalRemove(name);
        },
};

XdgActivation& XdgActivation::inst() {
  // Never destroyed, like the Wayland connection it uses
  static auto* activation = new XdgActivation();
  return *activation;
}

XdgActivation::XdgActivation() {
  auto* registry = wl_display_get_registry(Client::inst()->wl_display);
  // No roundtrip: there is nothing to click on yet
  wl_registry_add_listener(registry, &REGISTRY_LISTENER, this);
}

void XdgActivation::handleGlobal(struct wl_registry* registry, uint32_t name, const char* interface,
                                 uint32_t version) {
  if (std::strcmp(interface, xdg_activation_v1_interface.name) == 0 && activation_ == nullptr) {
    activation_name_ = name;
    activation_ = static_cast<struct xdg_activation_v1*>(
        wl_registry_bind(registry, name, &xdg_activation_v1_interface, 1));
  } else if (std::strcmp(interface, wl_seat_interface.name) == 0 && version >= SEAT_VERSION) {
    static const struct wl_seat_listener seat_listener = {
        .capabilities =
            [](void* data, struct wl_seat* /*seat*/, uint32_t capabilities) {
              static_cast<Seat*>(data)->handleCapabilities(capabilities);
            },
        .name = [](void*, struct wl_seat*, const char*) {},
    };
    auto* seat = static_cast<struct wl_seat*>(
        wl_registry_bind(registry, name, &wl_seat_interface, SEAT_VERSION));
    wl_seat_add_listener(seat, &seat_listener, &seats_.emplace_back(Seat{name, seat}));
  }
}

void XdgActivation::handleGlobalRemove(uint32_t name) {
  if (activation_ != nullptr && name == activation_name_) {
    xdg_activation_v1_destroy(activation_);
    activation_ = nullptr;
    return;
  }
  seats_.remove_if([name](Seat& seat) {
    if (seat.name != name) {
      return false;
    }
    seat.releasePointer();
    wl_seat_destroy(seat.seat);
    return true;
  });
}

void XdgActivation::Seat::handleCapabilities(uint32_t capabilities) {
  static const struct wl_pointer_listener pointer_listener = {
      .enter = [](void*, struct wl_pointer*, uint32_t, struct wl_surface*, wl_fixed_t,
                  wl_fixed_t) {},
      .leave = [](void*, struct wl_pointer*, uint32_t, struct wl_surface*) {},
      .motion = [](void*, struct wl_pointer*, uint32_t, wl_fixed_t, wl_fixed_t) {},
      .button =
          [](void* data, struct wl_pointer* /*pointer*/, uint32_t serial, uint32_t time,
             uint32_t /*button*/, uint32_t state) {
            if (state == WL_POINTER_BUTTON_STATE_PRESSED) {
              auto* seat = static_cast<Seat*>(data);
              seat->pressed = true;
              seat->serial = serial;
              seat->time = time;
            }
          },
      .axis = [](void*, struct wl_pointer*, uint32_t, uint32_t, wl_fixed_t) {},
  };

  const bool has_pointer = (capabilities & WL_SEAT_CAPABILITY_POINTER) != 0;
  if (has_pointer && pointer == nullptr) {
    pointer = wl_seat_get_pointer(seat);
    wl_pointer_add_listener(pointer, &pointer_listener, this);
  } else if (!has_pointer) {
    releasePointer();
  }
}

void XdgActivation::Seat::releasePointer() {
  if (pointer != nullptr) {
    wl_pointer_release(pointer);
    pointer = nullptr;
    pressed = false;
  }
}

void XdgActivation::requestToken(const GdkEventButton* ev, struct wl_surface* surface,
                                 const SlotToken& slot) {
  // The time tells which press the event is for. There is none for one that GTK made from a touch.
  auto seat = std::find_if(seats_.begin(), seats_.end(), [ev](const Seat& seat) {
    return seat.pressed && seat.time == ev->time;
  });
  if (activation_ == nullptr || surface == nullptr || seat == seats_.end()) {
    slot("");
    return;
  }

  static const struct xdg_activation_token_v1_listener token_listener = {
      .done =
          [](void* data, struct xdg_activation_token_v1* object, const char* token) {
            static_cast<XdgActivation*>(data)->finishRequest(object, token);
          },
  };
  auto* object = xdg_activation_v1_get_activation_token(activation_);
  xdg_activation_token_v1_add_listener(object, &token_listener, this);
  xdg_activation_token_v1_set_serial(object, seat->serial, seat->seat);
  xdg_activation_token_v1_set_surface(object, surface);
  xdg_activation_token_v1_commit(object);

  auto on_timeout = [this, object]() {
    spdlog::debug("No activation token from the compositor within {} ms", TOKEN_TIMEOUT_MS);
    finishRequest(object, "");
    return false;
  };
  requests_.push_back({object, slot, Glib::signal_timeout().connect(on_timeout, TOKEN_TIMEOUT_MS)});
}

void XdgActivation::finishRequest(struct xdg_activation_token_v1* object,
                                  const std::string& token) {
  auto it = std::find_if(requests_.begin(), requests_.end(),
                         [object](const Request& request) { return request.token == object; });
  if (it == requests_.end()) {
    return;
  }
  auto slot = it->slot;
  it->timeout.disconnect();
  xdg_activation_token_v1_destroy(object);
  requests_.erase(it);
  slot(token);
}

}  // namespace waybar::util
