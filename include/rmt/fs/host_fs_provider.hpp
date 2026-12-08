#pragma once

#include <cstdint>
#include <expected>
#include <filesystem>
#include <span>
#include <string>
#include <vector>

#ifdef CreateDirectory
#undef CreateDirectory
#endif

namespace rdp::fs {

struct DriveInfo {
    std::string root_path;      // Например, "C:\\"
    std::string volume_label;   // Метка тома
    std::uint64_t total_bytes = 0;
    std::uint64_t free_bytes = 0;
};

struct FileEntry {
    std::string name;
    bool is_directory = false;
    bool is_hidden = false;
    bool is_readonly = false;
    std::uint64_t size_bytes = 0;
    std::int64_t last_write_unix_sec = 0;
};

class HostFsProvider {
public:
    // Возвращает список логических дисков с объёмом свободного места
    [[nodiscard]] static std::expected<std::vector<DriveInfo>, std::string> GetLogicalDrives();

    // Читает содержимое указанной директории (папки отсортированы первыми, далее по имени)
    [[nodiscard]] static std::expected<std::vector<FileEntry>, std::string> ListDirectory(
        const std::filesystem::path& dir_path
    );

    // Создаёт директорию (включая родительские при необходимости)
    [[nodiscard]] static std::expected<void, std::string> CreateDirectory(
        const std::filesystem::path& dir_path
    );

    // Удаляет файл или директорию рекурсивно
    [[nodiscard]] static std::expected<void, std::string> DeletePath(
        const std::filesystem::path& target_path
    );

    // Переименовывает или перемещает файл/папку
    [[nodiscard]] static std::expected<void, std::string> RenamePath(
        const std::filesystem::path& old_path,
        const std::filesystem::path& new_path
    );

    // Возвращает метаданные конкретного файла или папки
    [[nodiscard]] static std::expected<FileEntry, std::string> GetFileMetadata(
        const std::filesystem::path& target_path
    );

    // Сериализация списка файлов для передачи по сети в UI клиента
    [[nodiscard]] static std::vector<std::uint8_t> SerializeEntries(const std::vector<FileEntry>& entries);
    [[nodiscard]] static std::expected<std::vector<FileEntry>, std::string> DeserializeEntries(
        std::span<const std::uint8_t> data
    );
};

} // namespace rdp::fs
