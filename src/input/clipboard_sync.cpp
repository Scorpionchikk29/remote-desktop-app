#include "rmt/input/clipboard_sync.hpp"

#include <cstring>
#include <format>

namespace rdp::input {

namespace {

#ifdef _WIN32
constexpr wchar_t kClipboardWndClassName[] = L"RdpClipboardMonitorHiddenClass";

std::string WideToUtf8(std::wstring_view wstr) {
    if (wstr.empty()) {
        return {};
    }
    const int size_needed = WideCharToMultiByte(
        CP_UTF8, 0, wstr.data(), static_cast<int>(wstr.size()), nullptr, 0, nullptr, nullptr
    );
    if (size_needed <= 0) {
        return {};
    }
    std::string result(static_cast<std::size_t>(size_needed), '\0');
    WideCharToMultiByte(
        CP_UTF8, 0, wstr.data(), static_cast<int>(wstr.size()), result.data(), size_needed, nullptr, nullptr
    );
    return result;
}

std::wstring Utf8ToWide(std::string_view str) {
    if (str.empty()) {
        return {};
    }
    const int size_needed = MultiByteToWideChar(
        CP_UTF8, 0, str.data(), static_cast<int>(str.size()), nullptr, 0
    );
    if (size_needed <= 0) {
        return {};
    }
    std::wstring result(static_cast<std::size_t>(size_needed), L'\0');
    MultiByteToWideChar(
        CP_UTF8, 0, str.data(), static_cast<int>(str.size()), result.data(), size_needed
    );
    return result;
}
#endif

} // namespace

ClipboardSync::ClipboardSync() = default;

ClipboardSync::~ClipboardSync() {
    StopMonitor();
}

std::uint64_t ClipboardSync::ComputeFnv1a64(std::string_view data) noexcept {
    std::uint64_t hash = 14695981039346656037ULL;
    for (unsigned char c : data) {
        hash ^= static_cast<std::uint64_t>(c);
        hash *= 1099511628211ULL;
    }
    return hash;
}

std::expected<void, std::string> ClipboardSync::StartMonitor(ClipboardChangedCallback callback) {
#ifdef _WIN32
    if (running_.load(std::memory_order_acquire)) {
        return std::unexpected("Мониторинг буфера обмена уже запущен.");
    }

    callback_ = std::move(callback);

    std::promise<std::expected<void, std::string>> init_promise;
    auto init_future = init_promise.get_future();

    monitor_thread_ = std::jthread([this, p = std::move(init_promise)]() mutable {
        MonitorThreadMain(std::move(p));
    });

    return init_future.get();
#else
    (void)callback;
    return std::unexpected("ClipboardSync поддерживается только на Windows.");
#endif
}

void ClipboardSync::StopMonitor() {
#ifdef _WIN32
    if (!running_.exchange(false, std::memory_order_acq_rel)) {
        return;
    }

    if (hwnd_ != nullptr) {
        PostMessageW(hwnd_, WM_CLOSE, 0, 0);
    } else if (thread_id_ != 0) {
        PostThreadMessageW(thread_id_, WM_QUIT, 0, 0);
    }

    if (monitor_thread_.joinable()) {
        monitor_thread_.join();
    }

    hwnd_ = nullptr;
    thread_id_ = 0;
#endif
}

#ifdef _WIN32

void ClipboardSync::MonitorThreadMain(std::promise<std::expected<void, std::string>> init_promise) {
    thread_id_ = GetCurrentThreadId();
    HINSTANCE hInstance = GetModuleHandleW(nullptr);

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(WNDCLASSEXW);
    wc.lpfnWndProc = &ClipboardSync::WindowProc;
    wc.hInstance = hInstance;
    wc.lpszClassName = kClipboardWndClassName;

    // Класс может быть уже зарегистрирован при повторном запуске монитора
    RegisterClassExW(&wc);

    hwnd_ = CreateWindowExW(
        0,
        kClipboardWndClassName,
        L"RdpClipboardMonitor",
        0,
        0, 0, 0, 0,
        HWND_MESSAGE,
        nullptr,
        hInstance,
        this
    );

    if (hwnd_ == nullptr) {
        init_promise.set_value(std::unexpected(std::format("CreateWindowExW failed (code {})", GetLastError())));
        return;
    }

    if (!AddClipboardFormatListener(hwnd_)) {
        const DWORD err = GetLastError();
        DestroyWindow(hwnd_);
        hwnd_ = nullptr;
        init_promise.set_value(std::unexpected(std::format("AddClipboardFormatListener failed (code {})", err)));
        return;
    }

    running_.store(true, std::memory_order_release);
    init_promise.set_value({});

    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    if (hwnd_ != nullptr) {
        RemoveClipboardFormatListener(hwnd_);
        DestroyWindow(hwnd_);
        hwnd_ = nullptr;
    }
    running_.store(false, std::memory_order_release);
}

LRESULT CALLBACK ClipboardSync::WindowProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (msg == WM_NCCREATE) {
        const auto* cs = reinterpret_cast<const CREATESTRUCTW*>(lParam);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
        return TRUE;
    }

    auto* self = reinterpret_cast<ClipboardSync*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));

    if (msg == WM_CLIPBOARDUPDATE && self != nullptr) {
        auto current = ReadLocalClipboard();
        if (current.has_value() && !current->utf8_text.empty()) {
            const std::uint64_t new_hash = ComputeFnv1a64(current->utf8_text);
            bool is_echo = false;

            {
                std::scoped_lock lock(self->hash_mutex_);
                if (new_hash == self->last_applied_hash_) {
                    is_echo = true;
                } else {
                    self->last_applied_hash_ = new_hash;
                }
            }

            if (!is_echo && self->callback_) {
                self->callback_(*current);
            }
        }
        return 0;
    }

    if (msg == WM_CLOSE) {
        PostQuitMessage(0);
        return 0;
    }

    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

#endif

std::expected<ClipboardPayload, std::string> ClipboardSync::ReadLocalClipboard() {
#ifdef _WIN32
    if (!IsClipboardFormatAvailable(CF_UNICODETEXT)) {
        return ClipboardPayload{};
    }

    // Буфер обмена может быть кратковременно заблокирован другим процессом — делаем 3 попытки
    bool opened = false;
    for (int attempt = 0; attempt < 3; ++attempt) {
        if (OpenClipboard(nullptr)) {
            opened = true;
            break;
        }
        Sleep(5);
    }

    if (!opened) {
        return std::unexpected(std::format("OpenClipboard failed (code {})", GetLastError()));
    }

    HANDLE hData = GetClipboardData(CF_UNICODETEXT);
    if (hData == nullptr) {
        CloseClipboard();
        return std::unexpected(std::format("GetClipboardData failed (code {})", GetLastError()));
    }

    const auto* wptr = static_cast<const wchar_t*>(GlobalLock(hData));
    if (wptr == nullptr) {
        CloseClipboard();
        return std::unexpected("GlobalLock failed при чтении буфера обмена.");
    }

    std::wstring_view wview(wptr);
    ClipboardPayload payload{};
    payload.type = ClipboardDataType::Utf8Text;
    payload.utf8_text = WideToUtf8(wview);

    GlobalUnlock(hData);
    CloseClipboard();
    return payload;
#else
    return std::unexpected("ClipboardSync поддерживается только на Windows.");
#endif
}

std::expected<void, std::string> ClipboardSync::WriteRemoteClipboard(const ClipboardPayload& payload) {
#ifdef _WIN32
    if (payload.type != ClipboardDataType::Utf8Text) {
        return std::unexpected("Неподдерживаемый тип данных буфера обмена.");
    }

    const std::wstring wide_text = Utf8ToWide(payload.utf8_text);
    const std::size_t bytes_needed = (wide_text.size() + 1) * sizeof(wchar_t);

    HGLOBAL hMem = GlobalAlloc(GMEM_MOVEABLE, bytes_needed);
    if (hMem == nullptr) {
        return std::unexpected("GlobalAlloc failed при записи в буфер обмена.");
    }

    void* dst = GlobalLock(hMem);
    if (dst == nullptr) {
        GlobalFree(hMem);
        return std::unexpected("GlobalLock failed при записи в буфер обмена.");
    }

    std::memcpy(dst, wide_text.c_str(), bytes_needed);
    GlobalUnlock(hMem);

    // Запоминаем хэш до вызова SetClipboardData, чтобы обработчик WM_CLIPBOARDUPDATE не отправил данные обратно
    {
        std::scoped_lock lock(hash_mutex_);
        last_applied_hash_ = ComputeFnv1a64(payload.utf8_text);
    }

    bool opened = false;
    for (int attempt = 0; attempt < 3; ++attempt) {
        if (OpenClipboard(nullptr)) {
            opened = true;
            break;
        }
        Sleep(5);
    }

    if (!opened) {
        GlobalFree(hMem);
        return std::unexpected(std::format("OpenClipboard failed (code {})", GetLastError()));
    }

    EmptyClipboard();
    if (SetClipboardData(CF_UNICODETEXT, hMem) == nullptr) {
        const DWORD err = GetLastError();
        CloseClipboard();
        GlobalFree(hMem);
        return std::unexpected(std::format("SetClipboardData failed (code {})", err));
    }

    // После успешного SetClipboardData владение hMem переходит системе
    CloseClipboard();
    return {};
#else
    (void)payload;
    return std::unexpected("ClipboardSync поддерживается только на Windows.");
#endif
}

std::vector<std::uint8_t> ClipboardSync::Serialize(const ClipboardPayload& payload) {
    const std::uint32_t text_len = static_cast<std::uint32_t>(payload.utf8_text.size());
    std::vector<std::uint8_t> buffer(1 + sizeof(std::uint32_t) + text_len);

    buffer[0] = static_cast<std::uint8_t>(payload.type);
    std::memcpy(buffer.data() + 1, &text_len, sizeof(std::uint32_t));
    if (text_len > 0) {
        std::memcpy(buffer.data() + 1 + sizeof(std::uint32_t), payload.utf8_text.data(), text_len);
    }
    return buffer;
}

std::expected<ClipboardPayload, std::string> ClipboardSync::Deserialize(std::span<const std::uint8_t> data) {
    constexpr std::size_t kHeaderSize = 1 + sizeof(std::uint32_t);
    if (data.size() < kHeaderSize) {
        return std::unexpected("Слишком короткий пакет буфера обмена.");
    }

    ClipboardPayload payload{};
    payload.type = static_cast<ClipboardDataType>(data[0]);

    std::uint32_t text_len = 0;
    std::memcpy(&text_len, data.data() + 1, sizeof(std::uint32_t));

    if (data.size() < kHeaderSize + text_len) {
        return std::unexpected("Повреждённый пакет буфера обмена: несоответствие длины.");
    }

    payload.utf8_text.assign(
        reinterpret_cast<const char*>(data.data() + kHeaderSize),
        text_len
    );
    return payload;
}

} // namespace rdp::input
