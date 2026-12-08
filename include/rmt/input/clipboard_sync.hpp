#pragma once

#include <atomic>
#include <cstdint>
#include <expected>
#include <functional>
#include <future>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#endif

namespace rdp::input {

enum class ClipboardDataType : std::uint8_t {
    Utf8Text = 1
};

struct ClipboardPayload {
    ClipboardDataType type = ClipboardDataType::Utf8Text;
    std::string utf8_text;
};

class ClipboardSync {
public:
    using ClipboardChangedCallback = std::function<void(const ClipboardPayload&)>;

    ClipboardSync();
    ~ClipboardSync();

    ClipboardSync(const ClipboardSync&) = delete;
    ClipboardSync& operator=(const ClipboardSync&) = delete;

    // Запускает мониторинг системного буфера обмена в выделенном потоке сообщений
    [[nodiscard]] std::expected<void, std::string> StartMonitor(ClipboardChangedCallback callback);
    void StopMonitor();

    // Чтение текущего текста из локального буфера обмена
    [[nodiscard]] static std::expected<ClipboardPayload, std::string> ReadLocalClipboard();

    // Запись полученных по сети данных в локальный буфер обмена без повторной отправки (anti-echo)
    [[nodiscard]] std::expected<void, std::string> WriteRemoteClipboard(const ClipboardPayload& payload);

    // Сериализация и десериализация для передачи по сетевому каналу
    [[nodiscard]] static std::vector<std::uint8_t> Serialize(const ClipboardPayload& payload);
    [[nodiscard]] static std::expected<ClipboardPayload, std::string> Deserialize(std::span<const std::uint8_t> data);

private:
    [[nodiscard]] static std::uint64_t ComputeFnv1a64(std::string_view data) noexcept;

#ifdef _WIN32
    static LRESULT CALLBACK WindowProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    void MonitorThreadMain(std::promise<std::expected<void, std::string>> init_promise);

    HWND hwnd_ = nullptr;
    DWORD thread_id_ = 0;
#endif
    std::jthread monitor_thread_;
    ClipboardChangedCallback callback_;
    std::atomic<bool> running_{false};

    std::mutex hash_mutex_;
    std::uint64_t last_applied_hash_ = 0;
};

} // namespace rdp::input
