#include "touch_injector.h"

#include <cstdio>
#include <cstdlib>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {

using touch::Action;
using touch::InjectedContact;

// Keep checks active in Release builds, where assert() is disabled.
void require(bool passed, const char* expression, int line) {
  if (!passed) {
    throw std::runtime_error("touch_tests.cpp:" + std::to_string(line) + ": " + expression);
  }
}
#define CHECK(expression) require((expression), #expression, __LINE__)

bool same(const InjectedContact& c, uint32_t id, Action action, int32_t x, int32_t y) {
  return c.id == id && c.action == action && c.x == x && c.y == y;
}

void decoding() {
  // The iPad app must produce exactly these bytes: finger 2 down at (0x1234, 0xFFFF), finger 0 up.
  const std::vector<uint8_t> good = {2, 0, 0, 0, 2, 0, 0, 0, 0x34, 0x12, 0xFF, 0xFF, 0, 2, 0, 0, 1, 0, 0, 0x80};
  std::vector<proto::TouchContact> out;
  CHECK(proto::decodeTouchContacts(good.data(), good.size(), out));
  CHECK(out.size() == 2);
  CHECK(out[0].id == 2 && out[0].phase == proto::kTouchDown && out[0].x == 0x1234 && out[0].y == 0xFFFF);
  CHECK(out[1].id == 0 && out[1].phase == proto::kTouchUp && out[1].x == 1 && out[1].y == 0x8000);

  const uint8_t none[4] = {0, 0, 0, 0};
  CHECK(proto::decodeTouchContacts(none, sizeof(none), out) && out.empty());

  auto rejected = [&](size_t index, uint8_t value) {
    std::vector<uint8_t> bad = good;
    bad[index] = value;
    return !proto::decodeTouchContacts(bad.data(), bad.size(), out);
  };
  CHECK(rejected(0, 1));   // count does not match the length
  CHECK(rejected(0, 11));  // too many fingers
  CHECK(rejected(4, 10));  // id out of range
  CHECK(rejected(5, 4));   // unknown phase
  CHECK(rejected(12, 2));  // the same finger twice
  CHECK(!proto::decodeTouchContacts(good.data(), good.size() - 1, out));
  CHECK(!proto::decodeTouchContacts(good.data(), 0, out));

  // Also the iPad app's bytes: 5 right, 3 up, 240 wheel units down, primary button held.
  std::vector<uint8_t> pointer = {5, 0, 0xFD, 0xFF, 0, 0, 0x10, 0xFF, 1, 0, 0, 0};
  proto::PointerInput input;
  CHECK(proto::decodePointerInput(pointer.data(), pointer.size(), input));
  CHECK(input.dx == 5 && input.dy == -3 && input.wheelX == 0 && input.wheelY == -240 && input.buttons == 1);
  CHECK(!proto::decodePointerInput(pointer.data(), pointer.size() - 1, input));
  pointer[8] = 4;  // unknown button
  CHECK(!proto::decodePointerInput(pointer.data(), pointer.size(), input));
}

void mapping() {
  CHECK(touch::mapAxis(0, 0, 1920) == 0);
  CHECK(touch::mapAxis(65535, 0, 1920) == 1919);
  CHECK(touch::mapAxis(32768, 0, 1920) == 960);
  CHECK(touch::mapAxis(0, -2732, 2732) == -2732);  // display to the left of the primary one
  CHECK(touch::mapAxis(65535, -2732, 2732) == -1);
  CHECK(touch::mapAxis(65535, 1920, 7680) == 9599);
}

void contacts() {
  const touch::DisplayRect display{100, 200, 65536, 65536};  // one pixel per unit
  touch::TouchState state;
  CHECK(!state.active() && state.hold().empty() && state.cancelAll().empty());

  // A finger that was already down when touch was switched on is ignored.
  CHECK(state.apply({{3, proto::kTouchMove, 5, 5}}, display).empty() && !state.active());
  CHECK(state.apply({{3, proto::kTouchUp, 5, 5}}, display).empty());

  auto out = state.apply({{0, proto::kTouchDown, 10, 20}}, display);
  CHECK(out.size() == 1 && same(out[0], 0, Action::Down, 110, 220));
  CHECK(state.active());

  out = state.apply({{0, proto::kTouchMove, 11, 21}, {1, proto::kTouchDown, 30, 40}}, display);
  CHECK(out.size() == 2 && same(out[0], 0, Action::Update, 111, 221) && same(out[1], 1, Action::Down, 130, 240));
  out = state.hold();
  CHECK(out.size() == 2 && same(out[0], 0, Action::Update, 111, 221) && same(out[1], 1, Action::Update, 130, 240));

  // Windows rejects a finger lifted anywhere but its last position.
  out = state.apply({{0, proto::kTouchUp, 99, 99}, {1, proto::kTouchMove, 31, 41}}, display);
  CHECK(out.size() == 2 && same(out[0], 0, Action::Up, 111, 221) && same(out[1], 1, Action::Update, 131, 241));

  // A finger missing from a message is cancelled, and the id can be used again.
  out = state.apply({{0, proto::kTouchDown, 1, 1}}, display);
  CHECK(out.size() == 2 && same(out[0], 0, Action::Down, 101, 201) && same(out[1], 1, Action::Cancel, 131, 241));
  out = state.cancelAll();
  CHECK(out.size() == 1 && same(out[0], 0, Action::Cancel, 101, 201) && !state.active());
}

struct Received {
  int downs = 0;
  int ups = 0;
  bool canceled = false;
  int leftDowns = 0;
  int leftUps = 0;
  int rightUps = 0;
  int wheel = 0;
  int wheelX = 0;
  POINT at{};
};

LRESULT CALLBACK windowProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
  auto* received = reinterpret_cast<Received*>(GetWindowLongPtrW(window, GWLP_USERDATA));
  POINTER_INFO info{};
  if (received && (message == WM_POINTERDOWN || message == WM_POINTERUP) &&
      GetPointerInfo(GET_POINTERID_WPARAM(wParam), &info) && info.pointerType == PT_TOUCH) {
    if (message == WM_POINTERDOWN) {
      ++received->downs;
      received->at = info.ptPixelLocation;
    } else {
      ++received->ups;
      received->canceled = (info.pointerFlags & POINTER_FLAG_CANCELED) != 0;
    }
    return 0;
  }
  if (received) {
    if (message == WM_LBUTTONDOWN) ++received->leftDowns;
    if (message == WM_LBUTTONUP) ++received->leftUps;
    if (message == WM_RBUTTONUP) ++received->rightUps;
    if (message == WM_MOUSEWHEEL) received->wheel += GET_WHEEL_DELTA_WPARAM(wParam);
    if (message == WM_MOUSEHWHEEL) received->wheelX += GET_WHEEL_DELTA_WPARAM(wParam);
  }
  return DefWindowProcW(window, message, wParam, lParam);
}

// Injects real touches into a window of this test on the primary display.
void injection() {
  SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
  const std::wstring primary = touch::primaryDisplayName();
  CHECK(!primary.empty());
  const int width = GetSystemMetrics(SM_CXSCREEN), height = GetSystemMetrics(SM_CYSCREEN);

  WNDCLASSW wc{};
  wc.lpfnWndProc = windowProc;
  wc.hInstance = GetModuleHandleW(nullptr);
  wc.lpszClassName = L"ipad-monitor-touch-test";
  CHECK(RegisterClassW(&wc) != 0);
  HWND window = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW, wc.lpszClassName, L"", WS_POPUP | WS_VISIBLE,
                                width / 4, height / 4, width / 2, height / 2, nullptr, nullptr, wc.hInstance, nullptr);
  CHECK(window != nullptr);
  Received received;
  SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(&received));

  auto pumpUntil = [&](DWORD timeout, auto done) {
    const ULONGLONG end = GetTickCount64() + timeout;
    while (!done() && GetTickCount64() < end) {
      MSG message;
      while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&message);
      Sleep(5);
    }
    return done();
  };
  const auto never = [] { return false; };
  pumpUntil(300, never);

  touch::TouchInjector injector;
  injector.setDisplay(primary);
  injector.submit({{0, proto::kTouchDown, 32768, 32768}});  // still switched off
  pumpUntil(300, never);
  CHECK(received.downs == 0);

  injector.setEnabled(true);
  injector.submit({{0, proto::kTouchDown, 32768, 32768}});
  CHECK(pumpUntil(3000, [&] { return received.downs == 1; }));
  CHECK(std::abs(received.at.x - width / 2) <= 1 && std::abs(received.at.y - height / 2) <= 1);

  // One message, then silence: the finger must stay down.
  pumpUntil(1500, never);
  CHECK(received.ups == 0);
  injector.submit({{0, proto::kTouchUp, 0, 0}});
  CHECK(pumpUntil(3000, [&] { return received.ups == 1; }));
  CHECK(!received.canceled);

  // Switching touch off releases a held finger.
  injector.submit({{0, proto::kTouchDown, 32768, 32768}});
  CHECK(pumpUntil(3000, [&] { return received.downs == 2; }));
  injector.setEnabled(false);
  CHECK(pumpUntil(3000, [&] { return received.ups == 2; }));
  CHECK(received.canceled);

  // Trackpad mode. Windows applies the pointer speed, so check only the direction of movement.
  injector.setEnabled(true);
  SetForegroundWindow(window);
  CHECK(SetCursorPos(width / 2, height / 2));
  received = {};
  injector.submit(proto::PointerInput{20, -10, 0, 0, 0});
  POINT cursor{};
  CHECK(pumpUntil(3000, [&] { return GetCursorPos(&cursor) && cursor.x > width / 2 && cursor.y < height / 2; }));
  injector.submit(proto::PointerInput{0, 0, 0, 0, proto::kButtonPrimary});
  injector.submit(proto::PointerInput{});
  CHECK(pumpUntil(3000, [&] { return received.leftDowns == 1 && received.leftUps == 1; }));
  injector.submit(proto::PointerInput{0, 0, 0, 0, proto::kButtonSecondary});
  injector.submit(proto::PointerInput{});
  CHECK(pumpUntil(3000, [&] { return received.rightUps == 1; }));
  injector.submit(proto::PointerInput{0, 0, 30, -240, 0});
  CHECK(pumpUntil(3000, [&] { return received.wheel == -240 && received.wheelX == 30; }));

  // Switching touch off in the middle of a drag releases the button.
  injector.submit(proto::PointerInput{0, 0, 0, 0, proto::kButtonPrimary});
  CHECK(pumpUntil(3000, [&] { return received.leftDowns == 2; }));
  injector.setEnabled(false);
  CHECK(pumpUntil(3000, [&] { return received.leftUps == 2; }));
  DestroyWindow(window);
}

}  // namespace

int main(int argc, char** argv) {
  if (argc != 2) return 2;
  const std::string_view group = argv[1];
  try {
    if (group == "decoding") decoding();
    else if (group == "mapping") mapping();
    else if (group == "contacts") contacts();
    else if (group == "injection") injection();
    else return 2;
  } catch (const std::exception& error) {
    std::fprintf(stderr, "\nFAILED %s: %s\n", argv[1], error.what());
    return 1;
  }
  std::printf("\nPASS %s\n", argv[1]);
  return 0;
}
