// Turns touch messages from the iPad into the contact frames Windows expects. No Windows calls, so
// the tests can run it without injecting anything.
#pragma once

#include <array>
#include <cstdint>
#include <vector>

#include "protocol.h"

namespace touch {

// A display in physical virtual-desktop pixels. left/top are negative for a display placed to the
// left of or above the primary one.
struct DisplayRect {
  int32_t left = 0;
  int32_t top = 0;
  int32_t width = 0;
  int32_t height = 0;
};

enum class Action { Down, Update, Up, Cancel };

struct InjectedContact {
  uint32_t id = 0;
  Action action = Action::Cancel;
  int32_t x = 0;
  int32_t y = 0;
};

// Maps 0..65535 onto the pixels origin .. origin + size - 1.
inline int32_t mapAxis(uint16_t v, int32_t origin, int32_t size) {
  return origin + static_cast<int32_t>((static_cast<int64_t>(v) * (size - 1) + 32767) / 65535);
}

// Windows wants every active contact in every frame, and a lifted contact at its last position.
class TouchState {
 public:
  bool active() const {
    for (const Slot& s : slots_) {
      if (s.down) return true;
    }
    return false;
  }

  std::vector<InjectedContact> apply(const std::vector<proto::TouchContact>& contacts, const DisplayRect& display) {
    std::vector<InjectedContact> out;
    std::array<bool, proto::kMaxTouches> listed{};
    for (const proto::TouchContact& c : contacts) {
      if (c.id >= slots_.size()) continue;
      listed[c.id] = true;
      Slot& s = slots_[c.id];
      const bool ends = c.phase == proto::kTouchUp || c.phase == proto::kTouchCancel;
      // A finger whose start we never saw (touch was off at the time) stays ignored until it lifts.
      if (!s.down && c.phase != proto::kTouchDown) continue;
      if (ends) {
        out.push_back({c.id, c.phase == proto::kTouchUp ? Action::Up : Action::Cancel, s.x, s.y});
        s.down = false;
        continue;
      }
      const Action action = s.down ? Action::Update : Action::Down;
      s.down = true;
      s.x = mapAxis(c.x, display.left, display.width);
      s.y = mapAxis(c.y, display.top, display.height);
      out.push_back({c.id, action, s.x, s.y});
    }
    for (uint32_t id = 0; id < slots_.size(); ++id) {
      if (slots_[id].down && !listed[id]) {
        out.push_back({id, Action::Cancel, slots_[id].x, slots_[id].y});
        slots_[id].down = false;
      }
    }
    return out;
  }

  // Repeats the current contacts. Windows cancels a finger that is held still without updates.
  std::vector<InjectedContact> hold() const {
    std::vector<InjectedContact> out;
    for (uint32_t id = 0; id < slots_.size(); ++id) {
      if (slots_[id].down) out.push_back({id, Action::Update, slots_[id].x, slots_[id].y});
    }
    return out;
  }

  std::vector<InjectedContact> cancelAll() { return apply({}, {}); }

 private:
  struct Slot {
    bool down = false;
    int32_t x = 0;
    int32_t y = 0;
  };
  std::array<Slot, proto::kMaxTouches> slots_{};
};

}  // namespace touch
