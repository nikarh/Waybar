#pragma once

#include <gdk/gdk.h>
#include <sigc++/connection.h>
#include <sigc++/functors/slot.h>
#include <wayland-client.h>

#include <cstdint>
#include <list>
#include <string>

struct xdg_activation_token_v1;
struct xdg_activation_v1;

namespace waybar::util {

/**
 * Requests xdg-activation-v1 tokens for clicks on a bar, to pass on to the application the click is
 * meant for: without one it can't focus its window.
 *
 * GdkAppLaunchContext is no use here. It blocks until the compositor answers, and it ties the token
 * to the surface with keyboard focus, which a bar normally doesn't have. GDK 3 doesn't expose the
 * serial of an event either, so presses are read from wl_pointer objects of our own.
 */
class XdgActivation {
 public:
  using SlotToken = sigc::slot<void, const std::string&>;

  static XdgActivation& inst();

  /**
   * Calls the slot once: with the token when it arrives, or with an empty string when there is none
   * to be had (right away if that is known already) or it takes too long. Never blocks. The slot is
   * dropped when it belongs to a sigc::trackable that is destroyed first.
   */
  void requestToken(const GdkEventButton* ev, struct wl_surface* surface, const SlotToken& slot);

  void handleGlobal(struct wl_registry* registry, uint32_t name, const char* interface,
                    uint32_t version);
  void handleGlobalRemove(uint32_t name);

 private:
  struct Seat {
    uint32_t name;
    struct wl_seat* seat;
    struct wl_pointer* pointer = nullptr;
    // The last button press
    bool pressed = false;
    uint32_t serial = 0;
    uint32_t time = 0;

    void handleCapabilities(uint32_t capabilities);
    void releasePointer();
  };

  struct Request {
    struct xdg_activation_token_v1* token;
    SlotToken slot;
    sigc::connection timeout;
  };

  XdgActivation();
  void finishRequest(struct xdg_activation_token_v1* object, const std::string& token);

  uint32_t activation_name_ = 0;
  struct xdg_activation_v1* activation_ = nullptr;
  // Lists: the Wayland listeners keep pointers to the seats
  std::list<Seat> seats_;
  std::list<Request> requests_;
};

}  // namespace waybar::util
