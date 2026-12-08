#pragma once

#include <cstdint>
#include <expected>
#include <mutex>
#include <span>
#include <string>
#include <string_view>

#ifdef _WIN32
#include <windows.h>
#endif

namespace rdp::shell {

class ConPtySession {
public:
    ConPtySession();
    ~ConPtySession();

    ConPtySession(const ConPtySession&) = delete;
    ConPtySession& operator=(const ConPtySession&) = delete;

    // Создаёт псевдоконсоль указанного размера и запускает процесс оболочки (например, L"cmd.exe" или L"powershell.exe")
    [[nodiscard]] std::expected<void, std::string> Start(
        std::wstring_view command_line = L"cmd.exe",
        std::uint16_t cols = 120,
        std::uint16_t rows = 30
    );

    // Передаёт ввод пользователя (клавиши / команды) в стандартный ввод псевдоконсоли
    [[nodiscard]] std::expected<std::size_t, std::string> WriteInput(std::span<const std::uint8_t> data);
    [[nodiscard]] std::expected<std::size_t, std::string> WriteInput(std::string_view text) {
        return WriteInput(std::span<const std::uint8_t>(
            reinterpret_cast<const std::uint8_t*>(text.data()),
            text.size()
        ));
    }

    // Блокирующее чтение порции выходного потока терминала (вызывается из StreamWorker)
    [[nodiscard]] std::expected<std::size_t, std::string> ReadOutput(std::span<std::uint8_t> buffer);

    // Изменяет размеры виртуального экрана псевдоконсоли
    [[nodiscard]] std::expected<void, std::string> ResizeConsole(std::uint16_t cols, std::uint16_t rows);

    // Завершает процесс оболочки и освобождает все дескрипторы
    void Terminate() noexcept;

    [[nodiscard]] bool IsRunning() const noexcept;

private:
#ifdef _WIN32
    HPCON hpc_ = nullptr;
    HANDLE pipe_in_write_ = INVALID_HANDLE_VALUE;   // Запись в stdin оболочки
    HANDLE pipe_out_read_ = INVALID_HANDLE_VALUE;   // Чтение stdout/stderr оболочки
    PROCESS_INFORMATION proc_info_{};
#endif
    mutable std::mutex session_mutex_;
    bool active_ = false;
};

} // namespace rdp::shell
