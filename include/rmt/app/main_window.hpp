#pragma once

#include "rmt/app/console_window.hpp"
#include "rmt/app/file_manager_window.hpp"
#include "rmt/app/orchestrator.hpp"
#include "rmt/app/settings_window.hpp"
#include "rmt/app/startup_menu.hpp"
#include "rmt/common/cli_parser.hpp"
#include "rmt/video/gpu_renderer.hpp"

#include <cstdint>
#include <expected>
#include <string>

#ifdef _WIN32
#include <windows.h>
#endif

namespace rdp::app {

class MainWindow {
public:
    explicit MainWindow(Orchestrator& orchestrator);
    ~MainWindow();

    MainWindow(const MainWindow&) = delete;
    MainWindow& operator=(const MainWindow&) = delete;

    // Регистрирует класс окна Win32, создаёт окно, инициализирует DX11 и Dear ImGui
    [[nodiscard]] std::expected<void, std::string> CreateAppWindow(
        int width = 1280,
        int height = 720,
        const common::CliOptions& initial_options = {}
    );

    // Запускает главный цикл сообщений и отрисовки кадров
    int RunMessageLoop();

private:
#ifdef _WIN32
    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    LRESULT HandleMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);

    HWND hwnd_ = nullptr;
    HINSTANCE hinstance_ = nullptr;
#endif
    void RenderFrame();
    void RenderToolbar();
    void ApplyCliAutoStart(const common::CliOptions& options);

    Orchestrator& orchestrator_;
    video::GpuRenderer gpu_renderer_;

    StartupMenu startup_menu_;
    ConsoleWindow console_window_;
    FileManagerWindow file_manager_window_;
    SettingsWindow settings_window_;

    bool show_console_window_ = false;
    bool show_file_manager_ = false;
    bool show_settings_modal_ = false;
    bool imgui_initialized_ = false;

    std::uint16_t last_norm_x_ = 0;
    std::uint16_t last_norm_y_ = 0;
};

} // namespace rdp::app
