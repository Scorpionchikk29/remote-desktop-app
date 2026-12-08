#pragma once

#include "rmt/app/orchestrator.hpp"

#include <cstdint>

namespace rdp::app {

class ConsoleWindow {
public:
    explicit ConsoleWindow(Orchestrator& orchestrator);

    // Отрисовывает окно удалённого терминала, если *is_open == true
    void RenderTerminal(bool* is_open);

private:
    void HandleTerminalInput();
    void CheckAutoResize(float avail_width, float avail_height);

    Orchestrator& orchestrator_;
    std::uint16_t last_cols_ = 120;
    std::uint16_t last_rows_ = 30;
    bool initialized_shell_ = false;
};

} // namespace rdp::app
