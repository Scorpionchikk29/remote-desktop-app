#include "rmt/app/console_window.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <imgui.h>

namespace rdp::app {

namespace {

// Кодирование Unicode codepoint (UTF-32) в UTF-8 для отрисовки в ImGui
void AppendCodepointUtf8(std::string& out, char32_t cp) {
    if (cp < 0x80) {
        out.push_back(static_cast<char>(cp));
    } else if (cp < 0x800) {
        out.push_back(static_cast<char>(0xC0 | ((cp >> 6) & 0x1F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else if (cp < 0x10000) {
        out.push_back(static_cast<char>(0xE0 | ((cp >> 12) & 0x0F)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else if (cp <= 0x10FFFF) {
        out.push_back(static_cast<char>(0xF0 | ((cp >> 18) & 0x07)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    }
}

ImU32 ToImColor(const shell::TerminalColor& c) noexcept {
    return IM_COL32(c.r, c.g, c.b, c.a);
}

} // namespace

ConsoleWindow::ConsoleWindow(Orchestrator& orchestrator)
    : orchestrator_(orchestrator) {}

void ConsoleWindow::RenderTerminal(bool* is_open) {
    if (is_open == nullptr || !*is_open) {
        return;
    }

    ImGui::SetNextWindowSize(ImVec2(860.0f, 520.0f), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin("Удалённый терминал (ConPTY)", is_open, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse)) {
        ImGui::End();
        return;
    }

    // При первом открытии отправляем перевод строки, чтобы инициировать приглашение оболочки на хосте
    if (!initialized_shell_ && orchestrator_.GetState() == SessionState::Connected) {
        orchestrator_.SendShellInput("\r\n");
        initialized_shell_ = true;
    }

    // Панель быстрых действий
    if (ImGui::Button("Очистить экран")) {
        orchestrator_.GetTerminalParser().Reset();
    }
    ImGui::SameLine();
    if (ImGui::Button("Ctrl+C")) {
        orchestrator_.SendShellInput("\x03");
    }
    ImGui::SameLine();
    if (ImGui::Button("Вставить из буфера")) {
        const char* clip = ImGui::GetClipboardText();
        if (clip != nullptr && clip[0] != '\0') {
            orchestrator_.SendShellInput(clip);
        }
    }
    ImGui::SameLine();
    ImGui::TextDisabled("(%ux%u)", last_cols_, last_rows_);

    ImGui::Separator();

    const ImVec2 avail = ImGui::GetContentRegionAvail();
    CheckAutoResize(avail.x, avail.y);

    // Область отрисовки сетки символов терминала
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.047f, 0.047f, 0.047f, 1.0f));
    if (ImGui::BeginChild("TerminalViewport", avail, false, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse)) {
        if (ImGui::IsWindowHovered() && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
            ImGui::SetWindowFocus();
        }

        if (ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows)) {
            HandleTerminalInput();
        }

        const shell::TerminalSnapshot snap = orchestrator_.GetTerminalParser().GetScreenBuffer();
        ImDrawList* draw_list = ImGui::GetWindowDrawList();
        const ImVec2 origin = ImGui::GetCursorScreenPos();
        const ImVec2 char_size = ImGui::CalcTextSize("M");
        const float cell_w = char_size.x > 0.0f ? char_size.x : 8.0f;
        const float cell_h = ImGui::GetTextLineHeight();

        std::string cell_utf8;
        cell_utf8.reserve(8);

        for (std::uint16_t r = 0; r < snap.rows; ++r) {
            const float y0 = origin.y + static_cast<float>(r) * cell_h;
            const float y1 = y0 + cell_h;

            for (std::uint16_t c = 0; c < snap.cols; ++c) {
                const auto& cell = snap.cells[static_cast<std::size_t>(r) * snap.cols + c];
                const float x0 = origin.x + static_cast<float>(c) * cell_w;
                const float x1 = x0 + cell_w;

                // Фон ячейки (рисуем только если отличается от стандартного чёрного)
                if (cell.bg.r != 12 || cell.bg.g != 12 || cell.bg.b != 12) {
                    draw_list->AddRectFilled(ImVec2(x0, y0), ImVec2(x1, y1), ToImColor(cell.bg));
                }

                // Символ ячейки
                if (cell.codepoint != U' ' && cell.codepoint != 0) {
                    cell_utf8.clear();
                    AppendCodepointUtf8(cell_utf8, cell.codepoint);
                    draw_list->AddText(ImVec2(x0, y0), ToImColor(cell.fg), cell_utf8.c_str());
                }

                // Подчёркивание
                if (cell.underline) {
                    draw_list->AddLine(ImVec2(x0, y1 - 1.0f), ImVec2(x1, y1 - 1.0f), ToImColor(cell.fg));
                }
            }
        }

        // Мигающий курсор
        if (snap.cursor_visible && std::fmod(ImGui::GetTime(), 1.0) < 0.55) {
            const float cx0 = origin.x + static_cast<float>(snap.cursor_x) * cell_w;
            const float cy0 = origin.y + static_cast<float>(snap.cursor_y) * cell_h;
            draw_list->AddRectFilled(
                ImVec2(cx0, cy0),
                ImVec2(cx0 + cell_w, cy0 + cell_h),
                IM_COL32(220, 220, 220, 180)
            );
        }
    }
    ImGui::EndChild();
    ImGui::PopStyleColor();

    ImGui::End();
}

void ConsoleWindow::CheckAutoResize(float avail_width, float avail_height) {
    const ImVec2 char_size = ImGui::CalcTextSize("M");
    const float cell_w = char_size.x > 0.0f ? char_size.x : 8.0f;
    const float cell_h = ImGui::GetTextLineHeight();

    if (cell_w <= 0.0f || cell_h <= 0.0f || avail_width <= 32.0f || avail_height <= 32.0f) {
        return;
    }

    const std::uint16_t new_cols = static_cast<std::uint16_t>(std::clamp(static_cast<int>(avail_width / cell_w), 40, 300));
    const std::uint16_t new_rows = static_cast<std::uint16_t>(std::clamp(static_cast<int>(avail_height / cell_h), 10, 120));

    if (new_cols != last_cols_ || new_rows != last_rows_) {
        last_cols_ = new_cols;
        last_rows_ = new_rows;
        orchestrator_.SendShellResize(new_cols, new_rows);
    }
}

void ConsoleWindow::HandleTerminalInput() {
    ImGuiIO& io = ImGui::GetIO();

    // Блокируем передачу клавиш на рабочий стол, пока фокус в терминале
    io.WantCaptureKeyboard = true;

    // 1. Введённые печатные символы (UTF-16 -> UTF-8)
    if (!io.InputQueueCharacters.empty()) {
        std::string utf8_batch;
        for (ImWchar ch : io.InputQueueCharacters) {
            if (ch >= 0x20) {
                AppendCodepointUtf8(utf8_batch, static_cast<char32_t>(ch));
            }
        }
        io.InputQueueCharacters.resize(0);
        if (!utf8_batch.empty()) {
            orchestrator_.SendShellInput(utf8_batch);
        }
    }

    // 2. Управляющие и навигационные клавиши (VT100 escape-коды)
    if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_C)) {
        orchestrator_.SendShellInput("\x03");
        return;
    }
    if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_D)) {
        orchestrator_.SendShellInput("\x04");
        return;
    }
    if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_Z)) {
        orchestrator_.SendShellInput("\x1A");
        return;
    }
    if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_V)) {
        const char* clip = ImGui::GetClipboardText();
        if (clip != nullptr && clip[0] != '\0') {
            orchestrator_.SendShellInput(clip);
        }
        return;
    }

    if (ImGui::IsKeyPressed(ImGuiKey_Enter) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter)) {
        orchestrator_.SendShellInput("\r");
    }
    if (ImGui::IsKeyPressed(ImGuiKey_Backspace)) {
        orchestrator_.SendShellInput("\x7F");
    }
    if (ImGui::IsKeyPressed(ImGuiKey_Tab)) {
        orchestrator_.SendShellInput("\t");
    }
    if (ImGui::IsKeyPressed(ImGuiKey_Escape)) {
        orchestrator_.SendShellInput("\x1B");
    }
    if (ImGui::IsKeyPressed(ImGuiKey_UpArrow)) {
        orchestrator_.SendShellInput("\x1B[A");
    }
    if (ImGui::IsKeyPressed(ImGuiKey_DownArrow)) {
        orchestrator_.SendShellInput("\x1B[B");
    }
    if (ImGui::IsKeyPressed(ImGuiKey_RightArrow)) {
        orchestrator_.SendShellInput("\x1B[C");
    }
    if (ImGui::IsKeyPressed(ImGuiKey_LeftArrow)) {
        orchestrator_.SendShellInput("\x1B[D");
    }
    if (ImGui::IsKeyPressed(ImGuiKey_Home)) {
        orchestrator_.SendShellInput("\x1B[H");
    }
    if (ImGui::IsKeyPressed(ImGuiKey_End)) {
        orchestrator_.SendShellInput("\x1B[F");
    }
    if (ImGui::IsKeyPressed(ImGuiKey_Delete)) {
        orchestrator_.SendShellInput("\x1B[3~");
    }
}

} // namespace rdp::app
