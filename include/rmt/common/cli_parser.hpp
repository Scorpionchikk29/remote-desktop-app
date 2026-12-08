#pragma once

#include <cstdint>
#include <expected>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace rdp::common {

enum class RunMode : std::uint8_t {
    AutoMenu,   // Запуск с графическим меню выбора режима
    Host,       // Фоновый или оконный режим сервера (--host)
    Master      // Режим управляющего клиента (--master)
};

struct CliOptions {
    RunMode mode = RunMode::AutoMenu;
    std::optional<std::string> connect_ip;
    std::optional<std::uint16_t> port;
    std::optional<std::string> password;
    std::filesystem::path config_path = "config.json";
    bool show_help = false;
    bool headless = false;
};

class CliParser {
public:
    [[nodiscard]] static std::expected<CliOptions, std::string> ParseArgs(std::span<const std::string_view> args);
    [[nodiscard]] static std::expected<CliOptions, std::string> ParseArgs(int argc, char* argv[]);
    [[nodiscard]] static std::string GetHelpText();

private:
    [[nodiscard]] static std::expected<void, std::string> ValidateOptions(const CliOptions& options);
    [[nodiscard]] static bool IsValidIpv4(std::string_view ip) noexcept;
};

} // namespace rdp::common
