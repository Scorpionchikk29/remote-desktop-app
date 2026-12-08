#pragma once

#include "rmt/input/master_capture.hpp"

#include <atomic>
#include <cstdint>
#include <expected>
#include <functional>
#include <future>
#include <string>
#include <thread>

#ifdef _WIN32
#include <windows.h>
#endif

namespace rdp::input {

class SysKeyHook {
public:
    using KeyCallback = std::function<void(const InputPacket&)>;

    SysKeyHook();
    ~SysKeyHook();

    SysKeyHook(const SysKeyHook&) = delete;
    SysKeyHook& operator=(const SysKeyHook&) = delete;

    // Устанавливает хук в выделенном потоке с циклом сообщений
    [[nodiscard]] std::expected<void, std::string> InstallHook(KeyCallback callback);
    void RemoveHook();

    // Включает или отключает перехват системных клавиш (вызывать при получении/потере фокуса окном)
    void SetCaptureActive(bool active) noexcept;
    [[nodiscard]] bool IsCaptureActive() const noexcept;

private:
#ifdef _WIN32
    static LRESULT CALLBACK LowLevelKeyboardProc(int nCode, WPARAM wParam, LPARAM lParam);
    void HookThreadMain(std::promise<std::expected<void, std::string>> init_promise);

    static inline SysKeyHook* active_instance_ = nullptr;

    HHOOK hook_handle_ = nullptr;
    DWORD thread_id_ = 0;
#endif
    std::jthread hook_thread_;
    KeyCallback callback_;
    std::atomic<bool> capture_active_{false};
    std::atomic<bool> running_{false};
};

} // namespace rdp::input
