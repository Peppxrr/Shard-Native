// A low-level hook (WH_KEYBOARD_LL) rather than RegisterHotKey: it only
// observes, so a key keeps working in games and in programs that use it too.
//
// Windows calls the hook for every key on the desktop and waits for it, so the
// callback decides with a table lookup and leaves the work to a message. Its
// thread runs at the highest priority: in a game that takes every core, a hook
// that waits for its turn would make typing lag everywhere.
#include "platform/key_filter.h"

#include "platform/threads.h"
#include "platform/windows/win_util.h"

#include <future>
#include <thread>

namespace shard::ui::platform {

namespace {

constexpr UINT kKeyMessage = WM_APP + 1;
constexpr UINT kReinstallMessage = WM_APP + 2;

// A hook procedure has no user data; there is one hook per process.
std::atomic<KeyFilter*> gFilter{nullptr};

bool ourWindowHasFocus()
{
  DWORD process = 0;
  GetWindowThreadProcessId(GetForegroundWindow(), &process);
  return process == GetCurrentProcessId();
}

LRESULT CALLBACK keyboardProc(int code, WPARAM message, LPARAM data)
{
  if (code == HC_ACTION)
    if (KeyFilter* filter = gFilter.load(std::memory_order_acquire)) {
      const bool down = message == WM_KEYDOWN || message == WM_SYSKEYDOWN;
      // The asynchronous key state still shows the moment before this event.
      const auto verdict = filter->handle(
          reinterpret_cast<const KBDLLHOOKSTRUCT*>(data)->vkCode, down,
          [](uint32_t vk) { return (GetAsyncKeyState(static_cast<int>(vk)) & 0x8000) != 0; }, ourWindowHasFocus);
      if (verdict.report) {
        const auto& p = verdict.press;
        const LPARAM flags = int{p.ctrl} | p.alt << 1 | p.shift << 2 | p.meta << 3 | p.down << 4 | p.repeat << 5;
        PostThreadMessageW(GetCurrentThreadId(), kKeyMessage, p.vk, flags); // we are on our own thread here
      }
      if (verdict.swallow)
        return 1;
    }
  return CallNextHookEx(nullptr, code, message, data);
}

class WindowsKeyboardHook final : public KeyboardHook {
public:
  explicit WindowsKeyboardHook(Handler handler) : handler_(std::move(handler))
  {
    std::promise<void> ready;
    auto started = ready.get_future();
    thread_ = std::thread([this, &ready] { run(ready); });
    started.get();
  }

  ~WindowsKeyboardHook() override
  {
    PostThreadMessageW(threadId_, WM_QUIT, 0, 0);
    thread_.join();
  }

  void watch(const std::vector<uint32_t>& keys) override { filter_.watch(keys); }
  void setExclusive(bool exclusive) override { filter_.setExclusive(exclusive); }
  void reinstall() override { PostThreadMessageW(threadId_, kReinstallMessage, 0, 0); }
  bool installed() const override { return installed_; }

private:
  void run(std::promise<void>& ready)
  {
    setThreadName("hotkeys");
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
    threadId_ = GetCurrentThreadId();
    MSG message;
    PeekMessageW(&message, nullptr, WM_USER, WM_USER, PM_NOREMOVE); // creates the queue before anyone posts
    gFilter.store(&filter_, std::memory_order_release);
    HHOOK hook = nullptr;
    const auto install = [&] {
      if (hook)
        UnhookWindowsHookEx(hook);
      hook = SetWindowsHookExW(WH_KEYBOARD_LL, keyboardProc, GetModuleHandleW(nullptr), 0);
      installed_ = hook != nullptr;
    };
    install();
    ready.set_value();
    while (GetMessageW(&message, nullptr, 0, 0) > 0) {
      if (message.message == kKeyMessage) {
        const auto bit = [&](int index) { return (message.lParam >> index & 1) != 0; };
        handler_({static_cast<uint32_t>(message.wParam), bit(0), bit(1), bit(2), bit(3), bit(4), bit(5)});
      } else if (message.message == kReinstallMessage) {
        install();
      }
    }
    if (hook)
      UnhookWindowsHookEx(hook);
    gFilter.store(nullptr, std::memory_order_release);
  }

  Handler handler_;
  KeyFilter filter_;
  std::atomic<bool> installed_{false};
  DWORD threadId_ = 0;
  std::thread thread_;
};

// Layout of the window the user is typing in, like the key they mean.
HKL currentLayout()
{
  return GetKeyboardLayout(GetWindowThreadProcessId(GetForegroundWindow(), nullptr));
}

} // namespace

std::unique_ptr<KeyboardHook> createKeyboardHook(KeyboardHook::Handler handler)
{
  return std::make_unique<WindowsKeyboardHook>(std::move(handler));
}

uint32_t keyForCharacter(char32_t character)
{
  if (character > 0xffff)
    return 0;
  const SHORT scan = VkKeyScanExW(static_cast<WCHAR>(character), currentLayout());
  // The shift state in the high byte is left out: an accelerator names its
  // modifiers itself ("Ctrl+Shift+!").
  return scan == -1 ? 0 : LOBYTE(scan);
}

std::string characterOfKey(uint32_t vk)
{
  const UINT mapped = MapVirtualKeyExW(vk, MAPVK_VK_TO_CHAR, currentLayout());
  const auto character = static_cast<wchar_t>(mapped & 0xffff); // the top bit marks dead keys
  return character > 0x20 ? narrow(std::wstring(1, character)) : std::string();
}

} // namespace shard::ui::platform
