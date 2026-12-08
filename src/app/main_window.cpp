#include "rmt/app/main_window.hpp"
#include "rmt/common/app_context.hpp"

#include <format>
#include <imgui.h>
#include <imgui_impl_dx11.h>
#include <imgui_impl_win32.h>

#ifdef _WIN32
#include <windowsx.h>
// Объявляем внешний обработчик сообщений Win32 из бэкенда Dear ImGui
extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);
#endif

namespace rdp::app {

namespace {
#ifdef _WIN32
constexpr wchar_t kMainWindowClassName[] = L"RdpRemoteDesktopMainWindowClass";
#endif
} // namespace

MainWindow::MainWindow(Orchestrator& orchestrator)
    : orchestrator_(orchestrator),
      startup_menu_(orchestrator),
      console_window_(orchestrator),
      file_manager_window_(orchestrator),
      settings_window_("config.json") {}

MainWindow::~MainWindow() {
#ifdef _WIN32
    orchestrator_.SetGpuRenderer(nullptr);

    if (imgui_initialized_) {
        ImGui_ImplDX11_Shutdown();
        ImGui_ImplWin32_Shutdown();
        ImGui::DestroyContext();
        imgui_initialized_ = false;
    }

    if (hwnd_ != nullptr) {
        DestroyWindow(hwnd_);
        hwnd_ = nullptr;
    }

    if (hinstance_ != nullptr) {
        UnregisterClassW(kMainWindowClassName, hinstance_);
    }
#endif
}

std::expected<void, std::string> MainWindow::CreateAppWindow(
    int width,
    int height,
    const common::CliOptions& initial_options
) {
#ifdef _WIN32
    hinstance_ = GetModuleHandleW(nullptr);

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(WNDCLASSEXW);
    wc.style = CS_CLASSDC;
    wc.lpfnWndProc = &MainWindow::WndProc;
    wc.hInstance = hinstance_;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = kMainWindowClassName;

    if (!RegisterClassExW(&wc)) {
        const DWORD err = GetLastError();
        if (err != ERROR_CLASS_ALREADY_EXISTS) {
            return std::unexpected(std::format("RegisterClassExW failed (code {})", err));
        }
    }

    hwnd_ = CreateWindowExW(
        0,
        kMainWindowClassName,
        L"RemoteDesktopApp — Удалённый доступ и управление",
        WS_OVERLAPPEDWINDOW,
        CW_USEDEFAULT, CW_USEDEFAULT,
        width, height,
        nullptr,
        nullptr,
        hinstance_,
        this
    );

    if (hwnd_ == nullptr) {
        return std::unexpected(std::format("CreateWindowExW failed (code {})", GetLastError()));
    }

    // Инициализация DirectX 11 SwapChain и текстуры удалённого экрана
    if (auto gfx = gpu_renderer_.InitializeSwapChain(hwnd_, width, height); !gfx) {
        return std::unexpected(gfx.error());
    }

    orchestrator_.SetGpuRenderer(&gpu_renderer_);

    // Инициализация Dear ImGui
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    io.IniFilename = nullptr; // Отключаем создание imgui.ini в рабочей папке

    ImGui::StyleColorsDark();

    // Подгружаем системный шрифт с поддержкой кириллицы
    if (ImFont* font = io.Fonts->AddFontFromFileTTF("C:\\Windows\\Fonts\\segoeui.ttf", 16.0f, nullptr, io.Fonts->GetGlyphRangesCyrillic()); font == nullptr) {
        io.Fonts->AddFontDefault();
    }

    if (!ImGui_ImplWin32_Init(hwnd_)) {
        return std::unexpected("ImGui_ImplWin32_Init failed.");
    }
    if (!ImGui_ImplDX11_Init(gpu_renderer_.GetDevice(), gpu_renderer_.GetContext())) {
        ImGui_ImplWin32_Shutdown();
        return std::unexpected("ImGui_ImplDX11_Init failed.");
    }
    imgui_initialized_ = true;

    ShowWindow(hwnd_, SW_SHOWDEFAULT);
    UpdateWindow(hwnd_);

    ApplyCliAutoStart(initial_options);
    return {};
#else
    (void)width;
    (void)height;
    (void)initial_options;
    return std::unexpected("MainWindow поддерживается только на Windows.");
#endif
}

void MainWindow::ApplyCliAutoStart(const common::CliOptions& options) {
    const auto cfg = common::AppContext::Instance().GetConfig();
    const std::uint16_t port = options.port.value_or(cfg.port);
    const std::string password = options.password.value_or("");

    startup_menu_.SetPort(port);
    if (options.connect_ip.has_value()) {
        startup_menu_.SetTargetIp(*options.connect_ip);
    }
    if (!password.empty()) {
        startup_menu_.SetPassword(password);
    }

    if (options.mode == common::RunMode::Host && !password.empty()) {
        (void)orchestrator_.StartHostMode(port, password);
    } else if (options.mode == common::RunMode::Master && options.connect_ip.has_value() && !password.empty()) {
        (void)orchestrator_.ConnectToPeer(*options.connect_ip, port, password);
    }
}

int MainWindow::RunMessageLoop() {
#ifdef _WIN32
    MSG msg{};
    while (msg.message != WM_QUIT) {
        if (PeekMessageW(&msg, nullptr, 0U, 0U, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
            continue;
        }

        RenderFrame();
    }
    return static_cast<int>(msg.wParam);
#else
    return 0;
#endif
}

void MainWindow::RenderFrame() {
#ifdef _WIN32
    ImGui_ImplDX11_NewFrame();
    ImGui_ImplWin32_NewFrame();
    ImGui::NewFrame();

    const SessionState state = orchestrator_.GetState();
    const bool is_connected = (state == SessionState::Connected);

    const std::string status_str = orchestrator_.GetStatusMessage();
    const bool is_host_active = (state == SessionState::HostingWaiting) ||
                                (is_connected && status_str.find("Клиент подключён") != std::string::npos);

    if (is_host_active) {
        const ImGuiViewport* vp = ImGui::GetMainViewport();
        ImGui::SetNextWindowPos(vp->GetCenter(), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
        ImGui::SetNextWindowSize(ImVec2(460.0f, 180.0f), ImGuiCond_Always);
        if (ImGui::Begin("Режим сервера (Хост)", nullptr, ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoResize)) {
            ImGui::TextColored(ImVec4(0.4f, 0.95f, 0.4f, 1.0f), "Статус: %s", status_str.c_str());
            ImGui::Spacing();
            ImGui::TextWrapped("Управление этим компьютером разрешено. Не закрывайте это окно во время сессии.");
            ImGui::Spacing();
            ImGui::Separator();
            ImGui::Spacing();
            if (ImGui::Button("Остановить сервер", ImVec2(180.0f, 32.0f))) {
                orchestrator_.Shutdown();
            }
        }
        ImGui::End();
    } else if (is_connected) {
        if (void* srv = gpu_renderer_.GetDesktopSrv(); srv != nullptr) {
            const auto vp = gpu_renderer_.GetVideoViewport();
            ImGui::GetBackgroundDrawList()->AddImage(
                reinterpret_cast<ImTextureID>(srv),
                ImVec2(static_cast<float>(vp.left), static_cast<float>(vp.top)),
                ImVec2(static_cast<float>(vp.right), static_cast<float>(vp.bottom))
            );
        }
        RenderToolbar();
        console_window_.RenderTerminal(&show_console_window_);
        file_manager_window_.RenderDualPane(&show_file_manager_);
    } else {
        startup_menu_.Render(&show_settings_modal_);
    }

    settings_window_.RenderSettingsModal(&show_settings_modal_);

    ImGui::Render();

    // Отрисовка текстуры удалённого экрана (если подключены) + наложение Dear ImGui поверх
    gpu_renderer_.RenderFrame([]() {
        ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
    });
#endif
}

void MainWindow::RenderToolbar() {
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(ImVec2(viewport->WorkPos.x + viewport->WorkSize.x * 0.5f, viewport->WorkPos.y + 8.0f), ImGuiCond_Always, ImVec2(0.5f, 0.0f));

    constexpr ImGuiWindowFlags bar_flags =
        ImGuiWindowFlags_NoDecoration |
        ImGuiWindowFlags_AlwaysAutoResize |
        ImGuiWindowFlags_NoSavedSettings |
        ImGuiWindowFlags_NoFocusOnAppearing |
        ImGuiWindowFlags_NoNav;

    ImGui::SetNextWindowBgAlpha(0.85f);
    if (ImGui::Begin("##TopSessionToolbar", nullptr, bar_flags)) {
        ImGui::TextColored(ImVec4(0.4f, 0.95f, 0.4f, 1.0f), "Подключено");
        ImGui::SameLine();
        ImGui::TextDisabled("| RTT: %u мс | %ux%u (тайлов: %llu) |", orchestrator_.GetCurrentRttMs(), gpu_renderer_.GetDesktopWidth(), gpu_renderer_.GetDesktopHeight(), static_cast<unsigned long long>(gpu_renderer_.GetUpdatedTileCount()));
        ImGui::SameLine();

        if (ImGui::Button(show_console_window_ ? "Терминал [Активен]" : "Терминал")) {
            show_console_window_ = !show_console_window_;
        }
        ImGui::SameLine();

        if (ImGui::Button(show_file_manager_ ? "Файлы [Активен]" : "Файлы")) {
            show_file_manager_ = !show_file_manager_;
        }
        ImGui::SameLine();

        if (ImGui::Button("Настройки")) {
            settings_window_.SyncFromContext();
            show_settings_modal_ = true;
        }
        ImGui::SameLine();

        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.75f, 0.2f, 0.2f, 1.0f));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.9f, 0.25f, 0.25f, 1.0f));
        if (ImGui::Button("Отключиться")) {
            show_console_window_ = false;
            show_file_manager_ = false;
            orchestrator_.Shutdown();
        }
        ImGui::PopStyleColor(2);
    }
    ImGui::End();
}

#ifdef _WIN32
LRESULT CALLBACK MainWindow::WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (msg == WM_NCCREATE) {
        const auto* cs = reinterpret_cast<const CREATESTRUCTW*>(lParam);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
        return TRUE;
    }

    auto* self = reinterpret_cast<MainWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (self != nullptr) {
        return self->HandleMessage(hwnd, msg, wParam, lParam);
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT MainWindow::HandleMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (ImGui_ImplWin32_WndProcHandler(hwnd, msg, wParam, lParam)) {
        return TRUE;
    }

    switch (msg) {
        case WM_SIZE: {
            if (wParam != SIZE_MINIMIZED) {
                const int new_w = LOWORD(lParam);
                const int new_h = HIWORD(lParam);
                (void)gpu_renderer_.ResizeBuffers(new_w, new_h);
            }
            return 0;
        }

        case WM_SETFOCUS: {
            orchestrator_.GetSysKeyHook().SetCaptureActive(true);
            return 0;
        }

        case WM_KILLFOCUS: {
            orchestrator_.GetSysKeyHook().SetCaptureActive(false);
            return 0;
        }

        case WM_DESTROY: {
            orchestrator_.Shutdown();
            PostQuitMessage(0);
            return 0;
        }

        default:
            break;
    }

    // Перехват событий мыши и клавиатуры для отправки на удалённый хост
    if (orchestrator_.GetState() == SessionState::Connected && imgui_initialized_) {
        const ImGuiIO& io = ImGui::GetIO();
        const auto vp = gpu_renderer_.GetVideoViewport();

        if (!io.WantCaptureMouse) {
            switch (msg) {
                case WM_MOUSEMOVE: {
                    const int x = GET_X_LPARAM(lParam);
                    const int y = GET_Y_LPARAM(lParam);
                    const auto pkt = orchestrator_.GetMasterCapture().HandleMouseMove(
                        x, y, vp.left, vp.top, vp.Width(), vp.Height()
                    );
                    last_norm_x_ = pkt.norm_x;
                    last_norm_y_ = pkt.norm_y;
                    orchestrator_.SendInputPacket(pkt);
                    return 0;
                }
                case WM_LBUTTONDOWN:
                case WM_LBUTTONUP: {
                    const auto pkt = orchestrator_.GetMasterCapture().HandleMouseButton(
                        input::MouseButton::Left, msg == WM_LBUTTONDOWN, last_norm_x_, last_norm_y_
                    );
                    orchestrator_.SendInputPacket(pkt);
                    return 0;
                }
                case WM_RBUTTONDOWN:
                case WM_RBUTTONUP: {
                    const auto pkt = orchestrator_.GetMasterCapture().HandleMouseButton(
                        input::MouseButton::Right, msg == WM_RBUTTONDOWN, last_norm_x_, last_norm_y_
                    );
                    orchestrator_.SendInputPacket(pkt);
                    return 0;
                }
                case WM_MBUTTONDOWN:
                case WM_MBUTTONUP: {
                    const auto pkt = orchestrator_.GetMasterCapture().HandleMouseButton(
                        input::MouseButton::Middle, msg == WM_MBUTTONDOWN, last_norm_x_, last_norm_y_
                    );
                    orchestrator_.SendInputPacket(pkt);
                    return 0;
                }
                case WM_XBUTTONDOWN:
                case WM_XBUTTONUP: {
                    const auto btn = (GET_XBUTTON_WPARAM(wParam) == XBUTTON1)
                        ? input::MouseButton::X1
                        : input::MouseButton::X2;
                    const auto pkt = orchestrator_.GetMasterCapture().HandleMouseButton(
                        btn, msg == WM_XBUTTONDOWN, last_norm_x_, last_norm_y_
                    );
                    orchestrator_.SendInputPacket(pkt);
                    return TRUE;
                }
                case WM_MOUSEWHEEL: {
                    const auto delta = static_cast<std::int16_t>(GET_WHEEL_DELTA_WPARAM(wParam));
                    const auto pkt = orchestrator_.GetMasterCapture().HandleMouseWheel(
                        delta, false, last_norm_x_, last_norm_y_
                    );
                    orchestrator_.SendInputPacket(pkt);
                    return 0;
                }
                case WM_MOUSEHWHEEL: {
                    const auto delta = static_cast<std::int16_t>(GET_WHEEL_DELTA_WPARAM(wParam));
                    const auto pkt = orchestrator_.GetMasterCapture().HandleMouseWheel(
                        delta, true, last_norm_x_, last_norm_y_
                    );
                    orchestrator_.SendInputPacket(pkt);
                    return 0;
                }
                default:
                    break;
            }
        }

        if (!io.WantCaptureKeyboard) {
            if (msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN || msg == WM_KEYUP || msg == WM_SYSKEYUP) {
                const bool is_down = (msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN);
                const auto pkt = orchestrator_.GetMasterCapture().HandleWin32KeyMessage(
                    static_cast<std::uint32_t>(wParam),
                    static_cast<std::int64_t>(lParam),
                    is_down
                );
                orchestrator_.SendInputPacket(pkt);
                return 0;
            }
        }
    }

    return DefWindowProcW(hwnd, msg, wParam, lParam);
}
#endif

} // namespace rdp::app
