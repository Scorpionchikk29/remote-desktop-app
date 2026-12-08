#include "rmt/shell/ansi_parser.hpp"

#include <algorithm>
#include <charconv>

namespace rdp::shell {

namespace {

constexpr TerminalColor kDefaultFg{204, 204, 204, 255};
constexpr TerminalColor kDefaultBg{12, 12, 12, 255};

std::vector<int> ParseCsiParameters(std::string_view raw) {
    std::vector<int> params;
    if (raw.empty()) {
        return params;
    }

    // Пропускаем приватные префиксы вроде '?' (например, \x1b[?25l)
    if (!raw.empty() && (raw.front() == '?' || raw.front() == '>' || raw.front() == '!')) {
        raw.remove_prefix(1);
    }

    std::size_t start = 0;
    while (start <= raw.size()) {
        const std::size_t semi = raw.find(';', start);
        const std::string_view token = (semi == std::string_view::npos)
            ? raw.substr(start)
            : raw.substr(start, semi - start);

        if (token.empty()) {
            params.push_back(0);
        } else {
            int val = 0;
            std::from_chars(token.data(), token.data() + token.size(), val);
            params.push_back(val);
        }

        if (semi == std::string_view::npos) {
            break;
        }
        start = semi + 1;
    }
    return params;
}

} // namespace

AnsiParser::AnsiParser(std::uint16_t cols, std::uint16_t rows)
    : cols_(cols > 0 ? cols : 80),
      rows_(rows > 0 ? rows : 25) {
    current_style_.fg = kDefaultFg;
    current_style_.bg = kDefaultBg;
    buffer_.resize(static_cast<std::size_t>(cols_) * rows_, current_style_);
}

void AnsiParser::FeedData(std::span<const std::uint8_t> data) {
    std::scoped_lock lock(mutex_);
    for (std::uint8_t byte : data) {
        ProcessByte(byte);
    }
}

void AnsiParser::Resize(std::uint16_t cols, std::uint16_t rows) {
    std::scoped_lock lock(mutex_);
    const std::uint16_t new_cols = cols > 0 ? cols : 80;
    const std::uint16_t new_rows = rows > 0 ? rows : 25;

    if (new_cols == cols_ && new_rows == rows_) {
        return;
    }

    TerminalCell blank{};
    blank.fg = kDefaultFg;
    blank.bg = kDefaultBg;

    std::vector<TerminalCell> new_buffer(static_cast<std::size_t>(new_cols) * new_rows, blank);
    const std::uint16_t copy_cols = std::min(cols_, new_cols);
    const std::uint16_t copy_rows = std::min(rows_, new_rows);

    for (std::uint16_t r = 0; r < copy_rows; ++r) {
        for (std::uint16_t c = 0; c < copy_cols; ++c) {
            new_buffer[static_cast<std::size_t>(r) * new_cols + c] =
                buffer_[static_cast<std::size_t>(r) * cols_ + c];
        }
    }

    cols_ = new_cols;
    rows_ = new_rows;
    buffer_ = std::move(new_buffer);
    cursor_x_ = std::min<std::uint16_t>(cursor_x_, cols_ - 1);
    cursor_y_ = std::min<std::uint16_t>(cursor_y_, rows_ - 1);
}

void AnsiParser::Reset() {
    std::scoped_lock lock(mutex_);
    current_style_ = TerminalCell{};
    current_style_.fg = kDefaultFg;
    current_style_.bg = kDefaultBg;
    std::fill(buffer_.begin(), buffer_.end(), current_style_);
    cursor_x_ = 0;
    cursor_y_ = 0;
    cursor_visible_ = true;
    state_ = ParseState::Ground;
    csi_buffer_.clear();
    utf8_remaining_ = 0;
}

TerminalSnapshot AnsiParser::GetScreenBuffer() const {
    std::scoped_lock lock(mutex_);
    return TerminalSnapshot{
        .cols = cols_,
        .rows = rows_,
        .cursor_x = cursor_x_,
        .cursor_y = cursor_y_,
        .cursor_visible = cursor_visible_,
        .cells = buffer_
    };
}

void AnsiParser::ProcessByte(std::uint8_t byte) {
    // Управляющий символ ESC прерывает текущую последовательность
    if (byte == 0x1B) {
        state_ = ParseState::Escape;
        csi_buffer_.clear();
        utf8_remaining_ = 0;
        return;
    }

    switch (state_) {
        case ParseState::Ground: {
            if (byte == '\r') {
                cursor_x_ = 0;
                return;
            }
            if (byte == '\n') {
                NewLine();
                return;
            }
            if (byte == '\b') {
                if (cursor_x_ > 0) {
                    --cursor_x_;
                }
                return;
            }
            if (byte == '\t') {
                const std::uint16_t next_tab = static_cast<std::uint16_t>((cursor_x_ / 8 + 1) * 8);
                cursor_x_ = std::min<std::uint16_t>(next_tab, cols_ - 1);
                return;
            }
            if (byte == '\a' || byte < 0x20) {
                return; // Игнорируем прочие C0-символы (BEL и т.д.)
            }

            // Декодирование UTF-8
            if (utf8_remaining_ > 0) {
                if ((byte & 0xC0) == 0x80) {
                    utf8_codepoint_ = (utf8_codepoint_ << 6) | (byte & 0x3F);
                    if (--utf8_remaining_ == 0) {
                        PutCodepoint(utf8_codepoint_);
                    }
                    return;
                }
                utf8_remaining_ = 0; // Битая последовательность UTF-8
            }

            if (byte < 0x80) {
                PutCodepoint(static_cast<char32_t>(byte));
            } else if ((byte & 0xE0) == 0xC0) {
                utf8_codepoint_ = byte & 0x1F;
                utf8_remaining_ = 1;
            } else if ((byte & 0xF0) == 0xE0) {
                utf8_codepoint_ = byte & 0x0F;
                utf8_remaining_ = 2;
            } else if ((byte & 0xF8) == 0xF0) {
                utf8_codepoint_ = byte & 0x07;
                utf8_remaining_ = 3;
            }
            break;
        }

        case ParseState::Escape: {
            if (byte == '[') {
                state_ = ParseState::CsiEntry;
                csi_buffer_.clear();
            } else if (byte == ']') {
                state_ = ParseState::OscString;
            } else if (byte == '7') {
                saved_cursor_x_ = cursor_x_;
                saved_cursor_y_ = cursor_y_;
                state_ = ParseState::Ground;
            } else if (byte == '8') {
                cursor_x_ = std::min<std::uint16_t>(saved_cursor_x_, cols_ - 1);
                cursor_y_ = std::min<std::uint16_t>(saved_cursor_y_, rows_ - 1);
                state_ = ParseState::Ground;
            } else {
                state_ = ParseState::Ground;
            }
            break;
        }

        case ParseState::CsiEntry: {
            if (byte >= 0x40 && byte <= 0x7E) {
                ExecuteCsi(static_cast<char>(byte));
                state_ = ParseState::Ground;
            } else if (csi_buffer_.size() < 64) {
                csi_buffer_.push_back(static_cast<char>(byte));
            } else {
                state_ = ParseState::Ground;
            }
            break;
        }

        case ParseState::OscString: {
            // Завершение OSC по BEL (0x07) или ST (ESC \)
            if (byte == 0x07 || byte == '\\') {
                state_ = ParseState::Ground;
            }
            break;
        }
    }
}

void AnsiParser::PutCodepoint(char32_t cp) {
    if (cursor_x_ >= cols_) {
        cursor_x_ = 0;
        NewLine();
    }

    TerminalCell cell = current_style_;
    cell.codepoint = cp;
    if (cell.inverse) {
        std::swap(cell.fg, cell.bg);
    }

    buffer_[static_cast<std::size_t>(cursor_y_) * cols_ + cursor_x_] = cell;
    ++cursor_x_;
}

void AnsiParser::ExecuteCsi(char final_byte) {
    const bool is_private = !csi_buffer_.empty() && csi_buffer_.front() == '?';
    const std::vector<int> params = ParseCsiParameters(csi_buffer_);
    const auto get_param = [&](std::size_t idx, int def_val) -> int {
        if (idx >= params.size() || params[idx] <= 0) {
            return def_val;
        }
        return params[idx];
    };

    if (is_private) {
        const int mode = params.empty() ? 0 : params[0];
        if (mode == 25) {
            if (final_byte == 'h') cursor_visible_ = true;
            if (final_byte == 'l') cursor_visible_ = false;
        }
        return;
    }

    switch (final_byte) {
        case 'A': { // Курсор вверх
            const int n = get_param(0, 1);
            cursor_y_ = static_cast<std::uint16_t>(std::max(0, static_cast<int>(cursor_y_) - n));
            break;
        }
        case 'B': { // Курсор вниз
            const int n = get_param(0, 1);
            cursor_y_ = static_cast<std::uint16_t>(std::min<int>(rows_ - 1, cursor_y_ + n));
            break;
        }
        case 'C': { // Курсор вправо
            const int n = get_param(0, 1);
            cursor_x_ = static_cast<std::uint16_t>(std::min<int>(cols_ - 1, cursor_x_ + n));
            break;
        }
        case 'D': { // Курсор влево
            const int n = get_param(0, 1);
            cursor_x_ = static_cast<std::uint16_t>(std::max(0, static_cast<int>(cursor_x_) - n));
            break;
        }
        case 'G': { // Абсолютная колонка
            const int col = get_param(0, 1) - 1;
            cursor_x_ = static_cast<std::uint16_t>(std::clamp(col, 0, static_cast<int>(cols_ - 1)));
            break;
        }
        case 'H':
        case 'f': { // Позиционирование курсора (row;col)
            const int row = get_param(0, 1) - 1;
            const int col = get_param(1, 1) - 1;
            cursor_y_ = static_cast<std::uint16_t>(std::clamp(row, 0, static_cast<int>(rows_ - 1)));
            cursor_x_ = static_cast<std::uint16_t>(std::clamp(col, 0, static_cast<int>(cols_ - 1)));
            break;
        }
        case 'J': { // Очистка экрана
            const int mode = params.empty() ? 0 : params[0];
            ClearScreen(mode);
            break;
        }
        case 'K': { // Очистка строки
            const int mode = params.empty() ? 0 : params[0];
            if (mode == 0) {
                ClearLine(cursor_y_, cursor_x_, cols_);
            } else if (mode == 1) {
                ClearLine(cursor_y_, 0, cursor_x_ + 1);
            } else if (mode == 2) {
                ClearLine(cursor_y_, 0, cols_);
            }
            break;
        }
        case 'S': { // Прокрутка вверх
            ScrollUp(static_cast<std::uint16_t>(get_param(0, 1)));
            break;
        }
        case 'm': { // SGR — цвета и атрибуты текста
            ApplySgrParams(params);
            break;
        }
        default:
            break;
    }
}

void AnsiParser::ApplySgrParams(const std::vector<int>& params) {
    if (params.empty()) {
        current_style_.fg = kDefaultFg;
        current_style_.bg = kDefaultBg;
        current_style_.bold = false;
        current_style_.underline = false;
        current_style_.inverse = false;
        return;
    }

    for (std::size_t i = 0; i < params.size(); ++i) {
        const int code = params[i];
        if (code == 0) {
            current_style_.fg = kDefaultFg;
            current_style_.bg = kDefaultBg;
            current_style_.bold = false;
            current_style_.underline = false;
            current_style_.inverse = false;
        } else if (code == 1) {
            current_style_.bold = true;
        } else if (code == 4) {
            current_style_.underline = true;
        } else if (code == 7) {
            current_style_.inverse = true;
        } else if (code == 22) {
            current_style_.bold = false;
        } else if (code == 24) {
            current_style_.underline = false;
        } else if (code == 27) {
            current_style_.inverse = false;
        } else if (code >= 30 && code <= 37) {
            current_style_.fg = GetStandardColor(code - 30, current_style_.bold);
        } else if (code == 39) {
            current_style_.fg = kDefaultFg;
        } else if (code >= 40 && code <= 47) {
            current_style_.bg = GetStandardColor(code - 40, false);
        } else if (code == 49) {
            current_style_.bg = kDefaultBg;
        } else if (code >= 90 && code <= 97) {
            current_style_.fg = GetStandardColor(code - 90, true);
        } else if (code >= 100 && code <= 107) {
            current_style_.bg = GetStandardColor(code - 100, true);
        } else if (code == 38 || code == 48) {
            const bool is_fg = (code == 38);
            if (i + 2 < params.size() && params[i + 1] == 5) {
                const TerminalColor col = Get256Color(params[i + 2]);
                if (is_fg) current_style_.fg = col;
                else current_style_.bg = col;
                i += 2;
            } else if (i + 4 < params.size() && params[i + 1] == 2) {
                const TerminalColor col{
                    static_cast<std::uint8_t>(std::clamp(params[i + 2], 0, 255)),
                    static_cast<std::uint8_t>(std::clamp(params[i + 3], 0, 255)),
                    static_cast<std::uint8_t>(std::clamp(params[i + 4], 0, 255)),
                    255
                };
                if (is_fg) current_style_.fg = col;
                else current_style_.bg = col;
                i += 4;
            }
        }
    }
}

void AnsiParser::NewLine() {
    if (cursor_y_ + 1 < rows_) {
        ++cursor_y_;
    } else {
        ScrollUp(1);
    }
}

void AnsiParser::ScrollUp(std::uint16_t lines) {
    if (lines == 0) {
        return;
    }
    if (lines >= rows_) {
        ClearScreen(2);
        return;
    }

    const std::size_t shift = static_cast<std::size_t>(lines) * cols_;
    std::move(buffer_.begin() + static_cast<std::ptrdiff_t>(shift), buffer_.end(), buffer_.begin());

    TerminalCell blank = current_style_;
    blank.codepoint = U' ';
    std::fill(buffer_.end() - static_cast<std::ptrdiff_t>(shift), buffer_.end(), blank);
}

void AnsiParser::ClearLine(std::uint16_t row, std::uint16_t start_col, std::uint16_t end_col) {
    if (row >= rows_) {
        return;
    }
    const std::uint16_t s = std::min(start_col, cols_);
    const std::uint16_t e = std::min(end_col, cols_);

    TerminalCell blank = current_style_;
    blank.codepoint = U' ';
    for (std::uint16_t c = s; c < e; ++c) {
        buffer_[static_cast<std::size_t>(row) * cols_ + c] = blank;
    }
}

void AnsiParser::ClearScreen(int mode) {
    TerminalCell blank = current_style_;
    blank.codepoint = U' ';

    if (mode == 2 || mode == 3) {
        std::fill(buffer_.begin(), buffer_.end(), blank);
    } else if (mode == 0) {
        const std::size_t pos = static_cast<std::size_t>(cursor_y_) * cols_ + cursor_x_;
        if (pos < buffer_.size()) {
            std::fill(buffer_.begin() + static_cast<std::ptrdiff_t>(pos), buffer_.end(), blank);
        }
    } else if (mode == 1) {
        const std::size_t pos = static_cast<std::size_t>(cursor_y_) * cols_ + cursor_x_ + 1;
        if (pos <= buffer_.size()) {
            std::fill(buffer_.begin(), buffer_.begin() + static_cast<std::ptrdiff_t>(pos), blank);
        }
    }
}

TerminalColor AnsiParser::GetStandardColor(int index, bool bright) noexcept {
    static constexpr TerminalColor kNormal[8] = {
        {12, 12, 12, 255},      // Black
        {197, 15, 31, 255},     // Red
        {19, 161, 14, 255},     // Green
        {193, 156, 0, 255},     // Yellow
        {0, 55, 218, 255},      // Blue
        {136, 23, 152, 255},    // Magenta
        {58, 150, 221, 255},    // Cyan
        {204, 204, 204, 255}    // White
    };
    static constexpr TerminalColor kBright[8] = {
        {118, 118, 118, 255},   // Bright Black
        {231, 72, 86, 255},     // Bright Red
        {22, 198, 12, 255},     // Bright Green
        {249, 241, 165, 255},   // Bright Yellow
        {59, 120, 255, 255},    // Bright Blue
        {180, 0, 158, 255},     // Bright Magenta
        {97, 214, 214, 255},    // Bright Cyan
        {242, 242, 242, 255}    // Bright White
    };

    const int idx = std::clamp(index, 0, 7);
    return bright ? kBright[idx] : kNormal[idx];
}

TerminalColor AnsiParser::Get256Color(int index) noexcept {
    const int idx = std::clamp(index, 0, 255);
    if (idx < 8) {
        return GetStandardColor(idx, false);
    }
    if (idx < 16) {
        return GetStandardColor(idx - 8, true);
    }
    if (idx < 232) {
        const int c = idx - 16;
        const int r = c / 36;
        const int g = (c / 6) % 6;
        const int b = c % 6;
        auto to_val = [](int v) -> std::uint8_t {
            return v == 0 ? 0 : static_cast<std::uint8_t>(55 + v * 40);
        };
        return TerminalColor{to_val(r), to_val(g), to_val(b), 255};
    }
    const std::uint8_t gray = static_cast<std::uint8_t>(8 + (idx - 232) * 10);
    return TerminalColor{gray, gray, gray, 255};
}

} // namespace rdp::shell
