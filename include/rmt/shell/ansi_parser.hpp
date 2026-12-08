#pragma once

#include <cstdint>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace rdp::shell {

struct TerminalColor {
    std::uint8_t r = 204;
    std::uint8_t g = 204;
    std::uint8_t b = 204;
    std::uint8_t a = 255;

    constexpr bool operator==(const TerminalColor&) const noexcept = default;
};

struct TerminalCell {
    char32_t codepoint = U' ';
    TerminalColor fg{204, 204, 204, 255};
    TerminalColor bg{12, 12, 12, 255};
    bool bold = false;
    bool underline = false;
    bool inverse = false;
};

struct TerminalSnapshot {
    std::uint16_t cols = 120;
    std::uint16_t rows = 30;
    std::uint16_t cursor_x = 0;
    std::uint16_t cursor_y = 0;
    bool cursor_visible = true;
    std::vector<TerminalCell> cells; // Размер: cols * rows
};

class AnsiParser {
public:
    AnsiParser(std::uint16_t cols = 120, std::uint16_t rows = 30);

    // Подаёт сырой поток байт из ConPTY в парсер
    void FeedData(std::span<const std::uint8_t> data);
    void FeedData(std::string_view text) {
        FeedData(std::span<const std::uint8_t>(
            reinterpret_cast<const std::uint8_t*>(text.data()),
            text.size()
        ));
    }

    // Изменяет размер сетки буфера терминала
    void Resize(std::uint16_t cols, std::uint16_t rows);

    // Сбрасывает состояние терминала и очищает экран
    void Reset();

    // Возвращает потокобезопасную копию сетки символов для отрисовки в UI
    [[nodiscard]] TerminalSnapshot GetScreenBuffer() const;

private:
    enum class ParseState : std::uint8_t {
        Ground,
        Escape,
        CsiEntry,
        OscString
    };

    void ProcessByte(std::uint8_t byte);
    void PutCodepoint(char32_t cp);
    void ExecuteCsi(char final_byte);
    void ApplySgrParams(const std::vector<int>& params);

    void NewLine();
    void ScrollUp(std::uint16_t lines = 1);
    void ClearLine(std::uint16_t row, std::uint16_t start_col, std::uint16_t end_col);
    void ClearScreen(int mode);

    [[nodiscard]] static TerminalColor GetStandardColor(int index, bool bright) noexcept;
    [[nodiscard]] static TerminalColor Get256Color(int index) noexcept;

    mutable std::mutex mutex_;
    std::uint16_t cols_ = 120;
    std::uint16_t rows_ = 30;
    std::uint16_t cursor_x_ = 0;
    std::uint16_t cursor_y_ = 0;
    std::uint16_t saved_cursor_x_ = 0;
    std::uint16_t saved_cursor_y_ = 0;
    bool cursor_visible_ = true;

    TerminalCell current_style_{};
    std::vector<TerminalCell> buffer_;

    ParseState state_ = ParseState::Ground;
    std::string csi_buffer_;

    // Буфер декодирования UTF-8
    char32_t utf8_codepoint_ = 0;
    int utf8_remaining_ = 0;
};

} // namespace rdp::shell
