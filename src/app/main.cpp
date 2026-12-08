#include "rmt/app/main_window.hpp"
#include "rmt/app/orchestrator.hpp"
#include "rmt/common/app_context.hpp"
#include "rmt/common/cli_parser.hpp"

#include <atomic>
#include <chrono>
#include <csignal>
#include <format>
#include <thread>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#include <objbase.h>
#include <shellapi.h>
#endif

namespace {

std::atomic<bool> g_headless_stop_requested{false};

void SignalHandler(int) {
    g_headless_stop_requested.store(true, std::memory_order_release);
}

#ifdef _WIN32
std::vector<std::string> GetUtf8CommandLineArgs() {
    int argc = 0;
    LPWSTR* argv_w = CommandLineToArgvW(GetCommandLineW(), &argc);
    std::vector<std::string> args;
    if (argv_w == nullptr) {
        return args;
    }

    args.reserve(static_cast<std::size_t>(argc));
    for (int i = 0; i < argc; ++i) {
        std::wstring_view warg(argv_w[i]);
        const int len = WideCharToMultiByte(CP_UTF8, 0, warg.data(), static_cast<int>(warg.size()), nullptr, 0, nullptr, nullptr);
        std::string utf8_arg(len > 0 ? static_cast<std::size_t>(len) : 0, '\0');
        if (len > 0) {
            WideCharToMultiByte(CP_UTF8, 0, warg.data(), static_cast<int>(warg.size()), utf8_arg.data(), len, nullptr, nullptr);
        }
        args.push_back(std::move(utf8_arg));
    }
    LocalFree(argv_w);
    return args;
}

void ShowInfoMessageBox(const std::string& title, const std::string& text) {
    const int w_title_len = MultiByteToWideChar(CP_UTF8, 0, title.data(), static_cast<int>(title.size()), nullptr, 0);
    std::wstring w_title(w_title_len > 0 ? static_cast<std::size_t>(w_title_len) : 0, L'\0');
    if (w_title_len > 0) {
        MultiByteToWideChar(CP_UTF8, 0, title.data(), static_cast<int>(title.size()), w_title.data(), w_title_len);
    }

    const int w_text_len = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
    std::wstring w_text(w_text_len > 0 ? static_cast<std::size_t>(w_text_len) : 0, L'\0');
    if (w_text_len > 0) {
        MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), w_text.data(), w_text_len);
    }

    MessageBoxW(nullptr, w_text.c_str(), w_title.c_str(), MB_OK | MB_ICONINFORMATION);
}
#endif

} // namespace

#ifdef _WIN32
int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
    // Включаем Per-Monitor DPI Awareness v2 для чёткого захвата и отрисовки на 4K/HiDPI экранах
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

    // Инициализация COM (необходима для WASAPI и системных диалогов)
    const HRESULT com_hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);

    const std::vector<std::string> raw_args = GetUtf8CommandLineArgs();
    std::vector<std::string_view> arg_views;
    arg_views.reserve(raw_args.size());
    for (const auto& a : raw_args) {
        arg_views.emplace_back(a);
    }

    auto cli_res = rdp::common::CliParser::ParseArgs(arg_views);
    if (!cli_res) {
        ShowInfoMessageBox("Ошибка параметров запуска", cli_res.error());
        if (SUCCEEDED(com_hr)) CoUninitialize();
        return 1;
    }

    const rdp::common::CliOptions options = *cli_res;
    if (options.show_help) {
        ShowInfoMessageBox("Справка — RemoteDesktopApp", rdp::common::CliParser::GetHelpText());
        if (SUCCEEDED(com_hr)) CoUninitialize();
        return 0;
    }

    auto& ctx = rdp::common::AppContext::Instance();
    (void)ctx.LoadConfig(options.config_path);
    const auto cfg = ctx.GetConfig();
    (void)ctx.InitLogger(cfg.log_file_path, rdp::common::LogLevel::Info);

    rdp::common::LogInfo("Запуск приложения RemoteDesktopApp...");

    rdp::app::Orchestrator orchestrator;

    // Режим фонового сервера без графического окна (--host --headless)
    if (options.headless && options.mode == rdp::common::RunMode::Host) {
        const std::uint16_t port = options.port.value_or(cfg.port);
        const std::string password = options.password.value_or("");
        if (password.empty()) {
            rdp::common::LogError("Для запуска в режиме --headless необходимо указать --password.");
            if (SUCCEEDED(com_hr)) CoUninitialize();
            return 1;
        }

        std::signal(SIGINT, SignalHandler);
        std::signal(SIGTERM, SignalHandler);

        if (auto host_res = orchestrator.StartHostMode(port, password); !host_res) {
            rdp::common::LogError(std::format("Ошибка запуска сервера: {}", host_res.error()));
            if (SUCCEEDED(com_hr)) CoUninitialize();
            return 1;
        }

        while (!g_headless_stop_requested.load(std::memory_order_acquire)) {
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }

        orchestrator.Shutdown();
        if (SUCCEEDED(com_hr)) CoUninitialize();
        return 0;
    }

    // Стандартный оконный режим (Win32 + DirectX 11 + Dear ImGui)
    rdp::app::MainWindow main_window(orchestrator);
    if (auto win_res = main_window.CreateAppWindow(1280, 720, options); !win_res) {
        rdp::common::LogError(std::format("Критическая ошибка инициализации окна: {}", win_res.error()));
        ShowInfoMessageBox("Ошибка инициализации", win_res.error());
        if (SUCCEEDED(com_hr)) CoUninitialize();
        return 1;
    }

    const int exit_code = main_window.RunMessageLoop();

    orchestrator.Shutdown();
    ctx.ShutdownLogger();

    if (SUCCEEDED(com_hr)) {
        CoUninitialize();
    }
    return exit_code;
}
#else
int main(int argc, char* argv[]) {
    (void)argc;
    (void)argv;
    return 0;
}
#endif
