#include "rmt/common/app_context.hpp"

#include <chrono>
#include <fstream>
#include <iostream>
#include <nlohmann/json.hpp>

#ifdef _WIN32
#include <windows.h>
#include <shlobj.h>
#endif

namespace rdp::common {

namespace {

std::filesystem::path GetDefaultDownloadsFolder() {
#ifdef _WIN32
    PWSTR path_tmp = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Downloads, 0, nullptr, &path_tmp))) {
        std::filesystem::path result(path_tmp);
        CoTaskMemFree(path_tmp);
        return result;
    }
#endif
    return std::filesystem::current_path() / "Downloads";
}

constexpr std::string_view LogLevelToString(LogLevel level) noexcept {
    switch (level) {
        case LogLevel::Debug:   return "DEBUG";
        case LogLevel::Info:    return "INFO ";
        case LogLevel::Warning: return "WARN ";
        case LogLevel::Error:   return "ERROR";
    }
    return "UNKN ";
}

} // namespace

AppContext& AppContext::Instance() noexcept {
    static AppContext instance;
    return instance;
}

AppContext::AppContext() {
    config_.default_download_dir = GetDefaultDownloadsFolder();
}

AppContext::~AppContext() {
    ShutdownLogger();
}

std::expected<void, std::string> AppContext::LoadConfig(const std::filesystem::path& path) {
    std::error_code ec;
    if (!std::filesystem::exists(path, ec)) {
        return std::unexpected(std::format("Файл конфигурации не найден: {}", path.string()));
    }

    std::ifstream file(path);
    if (!file.is_open()) {
        return std::unexpected(std::format("Не удалось открыть файл конфигурации: {}", path.string()));
    }

    try {
        nlohmann::json j;
        file >> j;

        std::scoped_lock lock(config_mutex_);
        if (j.contains("port")) config_.port = j["port"].get<std::uint16_t>();
        if (j.contains("bind_address")) config_.bind_address = j["bind_address"].get<std::string>();
        if (j.contains("password_hash")) config_.password_hash = j["password_hash"].get<std::string>();
        if (j.contains("target_fps")) config_.target_fps = j["target_fps"].get<std::uint32_t>();
        if (j.contains("compression_quality")) config_.compression_quality = j["compression_quality"].get<std::uint8_t>();
        if (j.contains("enable_audio")) config_.enable_audio = j["enable_audio"].get<bool>();
        if (j.contains("enable_clipboard_sync")) config_.enable_clipboard_sync = j["enable_clipboard_sync"].get<bool>();
        if (j.contains("default_download_dir")) {
            config_.default_download_dir = j["default_download_dir"].get<std::string>();
        }
        if (j.contains("log_file_path")) {
            config_.log_file_path = j["log_file_path"].get<std::string>();
        }
    } catch (const std::exception& ex) {
        return std::unexpected(std::format("Ошибка парсинга JSON: {}", ex.what()));
    }

    return {};
}

std::expected<void, std::string> AppContext::SaveConfig(const std::filesystem::path& path) const {
    nlohmann::json j;
    {
        std::scoped_lock lock(config_mutex_);
        j["port"] = config_.port;
        j["bind_address"] = config_.bind_address;
        j["password_hash"] = config_.password_hash;
        j["target_fps"] = config_.target_fps;
        j["compression_quality"] = config_.compression_quality;
        j["enable_audio"] = config_.enable_audio;
        j["enable_clipboard_sync"] = config_.enable_clipboard_sync;
        j["default_download_dir"] = config_.default_download_dir.string();
        j["log_file_path"] = config_.log_file_path.string();
    }

    std::error_code ec;
    if (path.has_parent_path()) {
        std::filesystem::create_directories(path.parent_path(), ec);
    }

    std::ofstream file(path);
    if (!file.is_open()) {
        return std::unexpected(std::format("Не удалось открыть файл для записи: {}", path.string()));
    }

    file << j.dump(4);
    return {};
}

AppConfig AppContext::GetConfig() const {
    std::scoped_lock lock(config_mutex_);
    return config_;
}

void AppContext::UpdateConfig(const AppConfig& new_config) {
    std::scoped_lock lock(config_mutex_);
    config_ = new_config;
}

std::expected<void, std::string> AppContext::InitLogger(const std::filesystem::path& log_path, LogLevel min_level) {
    std::scoped_lock lock(log_mutex_);
    min_log_level_ = min_level;

    if (log_file_ != nullptr) {
        std::fclose(log_file_);
        log_file_ = nullptr;
    }

    std::error_code ec;
    if (log_path.has_parent_path()) {
        std::filesystem::create_directories(log_path.parent_path(), ec);
    }

#ifdef _WIN32
    errno_t err = _wfopen_s(&log_file_, log_path.c_str(), L"a");
    if (err != 0 || log_file_ == nullptr) {
        return std::unexpected(std::format("Не удалось открыть лог-файл: {}", log_path.string()));
    }
#else
    log_file_ = std::fopen(log_path.c_str(), "a");
    if (log_file_ == nullptr) {
        return std::unexpected(std::format("Не удалось открыть лог-файл: {}", log_path.string()));
    }
#endif

    return {};
}

void AppContext::ShutdownLogger() {
    std::scoped_lock lock(log_mutex_);
    if (log_file_ != nullptr) {
        std::fflush(log_file_);
        std::fclose(log_file_);
        log_file_ = nullptr;
    }
}

void AppContext::Log(LogLevel level, std::string_view message, std::source_location loc) {
    if (level < min_log_level_) {
        return;
    }

    const auto now = std::chrono::system_clock::now();
    const auto time_str = std::format("{:%Y-%m-%d %H:%M:%S}", std::chrono::floor<std::chrono::milliseconds>(now));
    const std::filesystem::path file_path(loc.file_name());
    const std::string formatted = std::format(
        "[{}] [{}] [{}:{}] {}\n",
        time_str,
        LogLevelToString(level),
        file_path.filename().string(),
        loc.line(),
        message
    );

    std::scoped_lock lock(log_mutex_);
    if (log_file_ != nullptr) {
        std::fwrite(formatted.data(), 1, formatted.size(), log_file_);
        if (level >= LogLevel::Warning) {
            std::fflush(log_file_);
        }
    }

#ifdef _WIN32
    OutputDebugStringA(formatted.c_str());
#endif
}

} // namespace rdp::common
