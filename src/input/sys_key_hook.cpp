#include "rmt/input/sys_key_hook.hpp"

#include <format>
#include <future>

namespace rdp::input {

SysKeyHook::SysKeyHook() = default;

SysKeyHook::~SysKeyHook() {
    RemoveHook();
}

void SysKeyHook::SetCaptureActive(bool active) noexcept {
    capture_active_.store(active, std::memory_order_release);
}

bool SysKeyHook::IsCaptureActive() const noexcept {
    return capture_active_.load(std::memory_order_acquire);
}

std::expected<void, std::string> SysKeyHook::InstallHook(KeyCallback callback) {
#ifdef _WIN32
    if (running_.load(std::memory_order_acquire)) {
        return std::unexpected("Низкоуровневый хук клавиатуры уже установлен.");
    }

    callback_ = std::move(callback);
    active_instance_ = this;

    std::promise<std::expected<void, std::string>> init_promise;
    auto init_future = init_promise.get_future();

    hook_thread_ = std::jthread([this, p = std::move(init_promise)]() mutable {
        HookThreadMain(std::move(p));
    });

    return init_future.get();
#else
    (void)callback;
    return std::unexpected("SysKeyHook поддерживается только на Windows.");
#endif
}

void SysKeyHook::RemoveHook() {
#ifdef _WIN32
    if (!running_.exchange(false, std::memory_order_acq_rel)) {
        return;
    }

    if (thread_id_ != 0) {
        PostThreadMessageW(thread_id_, WM_QUIT, 0, 0);
    }

    if (hook_thread_.joinable()) {
        hook_thread_.join();
    }

    thread_id_ = 0;
    active_instance_ = nullptr;
#endif
}

#ifdef _WIN32

void SysKeyHook::HookThreadMain(std::promise<std::expected<void, std::string>> init_promise) {
    thread_id_ = GetCurrentThreadId();

    // Создаём очередь сообщений потока до установки хука
    MSG msg{};
    PeekMessageW(&msg, nullptr, WM_USER, WM_USER, PM_NOREMOVE);

    hook_handle_ = SetWindowsHookExW(
        WH_KEYBOARD_LL,
        &SysKeyHook::LowLevelKeyboardProc,
        GetModuleHandleW(nullptr),
        0
    );

    if (hook_handle_ == nullptr) {
        const DWORD err = GetLastError();
        init_promise.set_value(std::unexpected(std::format("SetWindowsHookExW failed (code {})", err)));
        return;
    }

    running_.store(true, std::memory_order_release);
    init_promise.set_value({});

    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    if (hook_handle_ != nullptr) {
        UnhookWindowsHookEx(hook_handle_);
        hook_handle_ = nullptr;
    }
    running_.store(false, std::memory_order_release);
}

LRESULT CALLBACK SysKeyHook::LowLevelKeyboardProc(int nCode, WPARAM wParam, LPARAM lParam) {
    SysKeyHook* self = active_instance_;

    if (nCode == HC_ACTION && self != nullptr && self->IsCaptureActive()) {
        const auto* kb = reinterpret_cast<const KBDLLHOOKSTRUCT*>(lParam);
        const bool is_down = (wParam == WM_KEYDOWN || wParam == WM_SYSKEYDOWN);
        const bool alt_pressed = (kb->flags & LLKHF_ALTDOWN) != 0;
        const bool ctrl_pressed = (GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0;

        bool intercept = false;

        // Системные клавиши и комбинации, которые Windows перехватывает до окна приложения
        switch (kb->vkCode) {
            case VK_LWIN:
            case VK_RWIN:
            case VK_APPS:
                intercept = true;
                break;

            case VK_TAB:
            case VK_ESCAPE:
            case VK_F4:
                if (alt_pressed) {
                    intercept = true;
                }
                break;

            default:
                break;
        }

        // Ctrl + Esc (открытие меню Пуск)
        if (kb->vkCode == VK_ESCAPE && ctrl_pressed) {
            intercept = true;
        }

        if (intercept) {
            if (self->callback_) {
                const bool is_extended = (kb->flags & LLKHF_EXTENDED) != 0;
                const auto pkt = MasterCapture::MakeKeyPacket(
                    static_cast<std::uint16_t>(kb->scanCode),
                    is_extended,
                    is_down
                );
                self->callback_(pkt);
            }
            // Блокируем обработку клавиши локальной системой
            return 1;
        }
    }

    return CallNextHookEx(nullptr, nCode, wParam, lParam);
}

#endif

} // namespace rdp::input
