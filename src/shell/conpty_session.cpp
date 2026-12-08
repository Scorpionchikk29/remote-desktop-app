#include "rmt/shell/conpty_session.hpp"

#include <format>
#include <vector>

namespace rdp::shell {

ConPtySession::ConPtySession() = default;

ConPtySession::~ConPtySession() {
    Terminate();
}

std::expected<void, std::string> ConPtySession::Start(
    std::wstring_view command_line,
    std::uint16_t cols,
    std::uint16_t rows
) {
#ifdef _WIN32
    std::scoped_lock lock(session_mutex_);
    if (active_) {
        return std::unexpected("Сессия ConPTY уже запущена.");
    }

    HANDLE pipe_in_read = INVALID_HANDLE_VALUE;
    HANDLE pipe_out_write = INVALID_HANDLE_VALUE;

    // Создаём два анонимных канала для обмена данными с псевдоконсолью
    if (!CreatePipe(&pipe_in_read, &pipe_in_write_, nullptr, 0)) {
        return std::unexpected(std::format("CreatePipe(in) failed (code {})", GetLastError()));
    }

    if (!CreatePipe(&pipe_out_read_, &pipe_out_write, nullptr, 0)) {
        const DWORD err = GetLastError();
        CloseHandle(pipe_in_read);
        CloseHandle(pipe_in_write_);
        pipe_in_write_ = INVALID_HANDLE_VALUE;
        return std::unexpected(std::format("CreatePipe(out) failed (code {})", err));
    }

    COORD size{};
    size.X = static_cast<SHORT>(cols > 0 ? cols : 80);
    size.Y = static_cast<SHORT>(rows > 0 ? rows : 25);

    HRESULT hr = CreatePseudoConsole(size, pipe_in_read, pipe_out_write, 0, &hpc_);

    // После передачи концов каналов в CreatePseudoConsole локальные копии нужно закрыть
    CloseHandle(pipe_in_read);
    CloseHandle(pipe_out_write);

    if (FAILED(hr)) {
        CloseHandle(pipe_in_write_);
        CloseHandle(pipe_out_read_);
        pipe_in_write_ = INVALID_HANDLE_VALUE;
        pipe_out_read_ = INVALID_HANDLE_VALUE;
        return std::unexpected(std::format("CreatePseudoConsole failed (HRESULT 0x{:08X})", static_cast<unsigned int>(hr)));
    }

    // Инициализируем список атрибутов потока для привязки HPCON к дочернему процессу
    SIZE_T attr_list_size = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &attr_list_size);

    std::vector<std::uint8_t> attr_buffer(attr_list_size);
    auto* attr_list = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attr_buffer.data());

    if (!InitializeProcThreadAttributeList(attr_list, 1, 0, &attr_list_size)) {
        const DWORD err = GetLastError();
        Terminate();
        return std::unexpected(std::format("InitializeProcThreadAttributeList failed (code {})", err));
    }

    if (!UpdateProcThreadAttribute(
            attr_list,
            0,
            PROC_THREAD_ATTRIBUTE_PSEUDOCONSOLE,
            hpc_,
            sizeof(HPCON),
            nullptr,
            nullptr
        )) {
        const DWORD err = GetLastError();
        DeleteProcThreadAttributeList(attr_list);
        Terminate();
        return std::unexpected(std::format("UpdateProcThreadAttribute failed (code {})", err));
    }

    STARTUPINFOEXW si_ex{};
    si_ex.StartupInfo.cb = sizeof(STARTUPINFOEXW);
    si_ex.lpAttributeList = attr_list;

    // CreateProcessW требует изменяемый буфер командной строки
    std::wstring cmd_mutable(command_line);

    BOOL created = CreateProcessW(
        nullptr,
        cmd_mutable.data(),
        nullptr,
        nullptr,
        FALSE,
        EXTENDED_STARTUPINFO_PRESENT,
        nullptr,
        nullptr,
        &si_ex.StartupInfo,
        &proc_info_
    );

    DeleteProcThreadAttributeList(attr_list);

    if (!created) {
        const DWORD err = GetLastError();
        Terminate();
        return std::unexpected(std::format("CreateProcessW failed (code {})", err));
    }

    active_ = true;
    return {};
#else
    (void)command_line;
    (void)cols;
    (void)rows;
    return std::unexpected("ConPtySession поддерживается только на Windows.");
#endif
}

std::expected<std::size_t, std::string> ConPtySession::WriteInput(std::span<const std::uint8_t> data) {
#ifdef _WIN32
    if (data.empty()) {
        return 0;
    }

    HANDLE write_handle = INVALID_HANDLE_VALUE;
    {
        std::scoped_lock lock(session_mutex_);
        if (!active_ || pipe_in_write_ == INVALID_HANDLE_VALUE) {
            return std::unexpected("Сессия ConPTY не активна.");
        }
        write_handle = pipe_in_write_;
    }

    DWORD bytes_written = 0;
    if (!WriteFile(write_handle, data.data(), static_cast<DWORD>(data.size()), &bytes_written, nullptr)) {
        return std::unexpected(std::format("WriteFile(ConPTY) failed (code {})", GetLastError()));
    }

    return static_cast<std::size_t>(bytes_written);
#else
    (void)data;
    return std::unexpected("ConPtySession поддерживается только на Windows.");
#endif
}

std::expected<std::size_t, std::string> ConPtySession::ReadOutput(std::span<std::uint8_t> buffer) {
#ifdef _WIN32
    if (buffer.empty()) {
        return 0;
    }

    HANDLE read_handle = INVALID_HANDLE_VALUE;
    {
        std::scoped_lock lock(session_mutex_);
        if (!active_ || pipe_out_read_ == INVALID_HANDLE_VALUE) {
            return std::unexpected("Сессия ConPTY не активна.");
        }
        read_handle = pipe_out_read_;
    }

    DWORD bytes_read = 0;
    if (!ReadFile(read_handle, buffer.data(), static_cast<DWORD>(buffer.size()), &bytes_read, nullptr)) {
        const DWORD err = GetLastError();
        if (err == ERROR_BROKEN_PIPE) {
            return 0; // Процесс оболочки завершился
        }
        return std::unexpected(std::format("ReadFile(ConPTY) failed (code {})", err));
    }

    return static_cast<std::size_t>(bytes_read);
#else
    (void)buffer;
    return std::unexpected("ConPtySession поддерживается только на Windows.");
#endif
}

std::expected<void, std::string> ConPtySession::ResizeConsole(std::uint16_t cols, std::uint16_t rows) {
#ifdef _WIN32
    std::scoped_lock lock(session_mutex_);
    if (!active_ || hpc_ == nullptr) {
        return std::unexpected("Сессия ConPTY не активна.");
    }

    COORD size{};
    size.X = static_cast<SHORT>(cols > 0 ? cols : 80);
    size.Y = static_cast<SHORT>(rows > 0 ? rows : 25);

    const HRESULT hr = ResizePseudoConsole(hpc_, size);
    if (FAILED(hr)) {
        return std::unexpected(std::format("ResizePseudoConsole failed (HRESULT 0x{:08X})", static_cast<unsigned int>(hr)));
    }
    return {};
#else
    (void)cols;
    (void)rows;
    return std::unexpected("ConPtySession поддерживается только на Windows.");
#endif
}

void ConPtySession::Terminate() noexcept {
#ifdef _WIN32
    std::scoped_lock lock(session_mutex_);

    if (hpc_ != nullptr) {
        ClosePseudoConsole(hpc_);
        hpc_ = nullptr;
    }

    if (pipe_in_write_ != INVALID_HANDLE_VALUE) {
        CloseHandle(pipe_in_write_);
        pipe_in_write_ = INVALID_HANDLE_VALUE;
    }

    if (pipe_out_read_ != INVALID_HANDLE_VALUE) {
        CloseHandle(pipe_out_read_);
        pipe_out_read_ = INVALID_HANDLE_VALUE;
    }

    if (proc_info_.hProcess != nullptr) {
        TerminateProcess(proc_info_.hProcess, 0);
        CloseHandle(proc_info_.hProcess);
        proc_info_.hProcess = nullptr;
    }

    if (proc_info_.hThread != nullptr) {
        CloseHandle(proc_info_.hThread);
        proc_info_.hThread = nullptr;
    }

    active_ = false;
#endif
}

bool ConPtySession::IsRunning() const noexcept {
#ifdef _WIN32
    std::scoped_lock lock(session_mutex_);
    if (!active_ || proc_info_.hProcess == nullptr) {
        return false;
    }
    DWORD exit_code = 0;
    if (GetExitCodeProcess(proc_info_.hProcess, &exit_code)) {
        return exit_code == STILL_ACTIVE;
    }
    return false;
#else
    return false;
#endif
}

} // namespace rdp::shell
