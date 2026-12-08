#include "rmt/common/cli_parser.hpp"

#include <charconv>
#include <format>
#include <vector>

namespace rdp::common {

std::expected<CliOptions, std::string> CliParser::ParseArgs(int argc, char* argv[]) {
    std::vector<std::string_view> args;
    args.reserve(static_cast<std::size_t>(argc));
    for (int i = 0; i < argc; ++i) {
        args.emplace_back(argv[i]);
    }
    return ParseArgs(args);
}

std::expected<CliOptions, std::string> CliParser::ParseArgs(std::span<const std::string_view> args) {
    CliOptions options;

    for (std::size_t i = 1; i < args.size(); ++i) {
        const std::string_view arg = args[i];

        if (arg == "-h" || arg == "--help") {
            options.show_help = true;
            return options;
        }
        if (arg == "--host") {
            if (options.mode == RunMode::Master) {
                return std::unexpected("Нельзя одновременно указать --host и --master.");
            }
            options.mode = RunMode::Host;
        } else if (arg == "--master") {
            if (options.mode == RunMode::Host) {
                return std::unexpected("Нельзя одновременно указать --host и --master.");
            }
            options.mode = RunMode::Master;
        } else if (arg == "--headless") {
            options.headless = true;
        } else if (arg == "-c" || arg == "--connect") {
            if (i + 1 >= args.size()) {
                return std::unexpected("Флаг --connect требует указания IP-адреса.");
            }
            options.connect_ip = std::string(args[++i]);
            if (options.mode == RunMode::AutoMenu) {
                options.mode = RunMode::Master;
            }
        } else if (arg == "-p" || arg == "--port") {
            if (i + 1 >= args.size()) {
                return std::unexpected("Флаг --port требует указания номера порта.");
            }
            const std::string_view port_str = args[++i];
            std::uint16_t parsed_port = 0;
            const auto [ptr, ec] = std::from_chars(port_str.data(), port_str.data() + port_str.size(), parsed_port);
            if (ec != std::errc() || ptr != port_str.data() + port_str.size() || parsed_port == 0) {
                return std::unexpected(std::format("Некорректный номер порта: {}", port_str));
            }
            options.port = parsed_port;
        } else if (arg == "--password") {
            if (i + 1 >= args.size()) {
                return std::unexpected("Флаг --password требует указания пароля.");
            }
            options.password = std::string(args[++i]);
        } else if (arg == "--config") {
            if (i + 1 >= args.size()) {
                return std::unexpected("Флаг --config требует указания пути к файлу.");
            }
            options.config_path = std::filesystem::path(args[++i]);
        } else {
            return std::unexpected(std::format("Неизвестный аргумент командной строки: {}", arg));
        }
    }

    if (auto valid = ValidateOptions(options); !valid) {
        return std::unexpected(valid.error());
    }

    return options;
}

std::string CliParser::GetHelpText() {
    return
        "Использование: RemoteDesktopApp.exe [ПАРАМЕТРЫ]\n\n"
        "Параметры:\n"
        "  -h, --help              Показать эту справку и выйти\n"
        "  --host                  Запустить в режиме удалённого хоста (сервера)\n"
        "  --master                Запустить в режиме управляющего клиента\n"
        "  --headless              Запустить хост без графического интерфейса\n"
        "  -c, --connect <IP>      Сразу подключиться к указанному IPv4-адресу\n"
        "  -p, --port <PORT>       Сетевой порт (по умолчанию 3390)\n"
        "  --password <PASS>       Пароль доступа для сессии\n"
        "  --config <PATH>         Путь к JSON-файлу конфигурации (по умолчанию config.json)\n";
}

std::expected<void, std::string> CliParser::ValidateOptions(const CliOptions& options) {
    if (options.connect_ip.has_value()) {
        if (options.mode == RunMode::Host) {
            return std::unexpected("Флаг --connect несовместим с режимом --host.");
        }
        if (!IsValidIpv4(*options.connect_ip)) {
            return std::unexpected(std::format("Некорректный IPv4-адрес: {}", *options.connect_ip));
        }
    }

    if (options.headless && options.mode != RunMode::Host) {
        return std::unexpected("Флаг --headless доступен только в режиме --host.");
    }

    return {};
}

bool CliParser::IsValidIpv4(std::string_view ip) noexcept {
    int octets = 0;
    std::size_t start = 0;

    while (start < ip.size()) {
        const std::size_t dot = ip.find('.', start);
        const std::string_view part = (dot == std::string_view::npos)
            ? ip.substr(start)
            : ip.substr(start, dot - start);

        if (part.empty() || part.size() > 3) {
            return false;
        }

        int value = -1;
        const auto [ptr, ec] = std::from_chars(part.data(), part.data() + part.size(), value);
        if (ec != std::errc() || ptr != part.data() + part.size() || value < 0 || value > 255) {
            return false;
        }

        ++octets;
        if (dot == std::string_view::npos) {
            break;
        }
        start = dot + 1;
        if (start == ip.size()) {
            return false; // Завершающая точка без октета
        }
    }

    return octets == 4;
}

} // namespace rdp::common
