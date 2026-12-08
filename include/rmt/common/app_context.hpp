#pragma once

#include <cstdint>
#include <expected>
#include <filesystem>
#include <format>
#include <mutex>
#include <source_location>
#include <string>
#include <string_view>

namespace rdp::common {

enum class LogLevel : std::uint8_t {
    Debug,
    Info,
    Warning,
    Error
};

struct AppConfig {
    std::uint16_t port = 3390;
    std::string bind_address = "0.0.0.0";
    std::string password_hash;
    
    // Настройки видео и звука
    std::uint32_t target_fps = 60;
    std::uint8_t compression_quality = 80; // 1..100
    bool enable_audio = true;
    bool enable_clipboard_sync = true;

    // Пути
    std::filesystem::path default_download_dir;
    std::filesystem::path log_file_path = "logs/rdp_app.log";
};

class AppContext {
public:
    static AppContext& Instance() noexcept;

    AppContext(const AppContext&) = delete;
    AppContext& operator=(const AppContext&) = delete;

    // Работа с конфигурацией
    [[nodiscard]] std::expected<void, std::string> LoadConfig(const std::filesystem::path& path);
    [[nodiscard]] std::expected<void, std::string> SaveConfig(const std::filesystem::path& path) const;
    
    [[nodiscard]] AppConfig GetConfig() const;
    void UpdateConfig(const AppConfig& new_config);

    // Система логирования
    [[nodiscard]] std::expected<void, std::string> InitLogger(const std::filesystem::path& log_path, LogLevel min_level = LogLevel::Info);
    void ShutdownLogger();

    void Log(LogLevel level, std::string_view message, std::source_location loc = std::source_location::current());

    template <typename... Args>
    void LogFmt(LogLevel level, std::format_string<Args...> fmt, Args&&... args) {
        Log(level, std::format(fmt, std::forward<Args>(args)...));
    }

private:
    AppContext();
    ~AppContext();

    mutable std::mutex config_mutex_;
    AppConfig config_;

    std::mutex log_mutex_;
    std::FILE* log_file_ = nullptr;
    LogLevel min_log_level_ = LogLevel::Info;
};

// Удобные глобальные обёртки для логирования
inline void LogDebug(std::string_view msg, std::source_location loc = std::source_location::current()) {
    AppContext::Instance().Log(LogLevel::Debug, msg, loc);
}

inline void LogInfo(std::string_view msg, std::source_location loc = std::source_location::current()) {
    AppContext::Instance().Log(LogLevel::Info, msg, loc);
}

inline void LogWarn(std::string_view msg, std::source_location loc = std::source_location::current()) {
    AppContext::Instance().Log(LogLevel::Warning, msg, loc);
}

inline void LogError(std::string_view msg, std::source_location loc = std::source_location::current()) {
    AppContext::Instance().Log(LogLevel::Error, msg, loc);
}

} // namespace rdp::common
