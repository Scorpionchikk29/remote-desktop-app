#include "rmt/fs/host_fs_provider.hpp"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <format>

#ifdef _WIN32
#include <windows.h>
#ifdef CreateDirectory
#undef CreateDirectory
#endif
#endif

namespace rdp::fs {

namespace {

std::int64_t FileTimeToUnixSeconds(std::filesystem::file_time_type ftime) {
    using namespace std::chrono;
    const auto sctp = time_point_cast<system_clock::duration>(
        ftime - std::filesystem::file_time_type::clock::now() + system_clock::now()
    );
    return duration_cast<seconds>(sctp.time_since_epoch()).count();
}

#ifdef _WIN32
std::string WideToUtf8(std::wstring_view wstr) {
    if (wstr.empty()) return {};
    const int len = WideCharToMultiByte(CP_UTF8, 0, wstr.data(), static_cast<int>(wstr.size()), nullptr, 0, nullptr, nullptr);
    if (len <= 0) return {};
    std::string out(static_cast<std::size_t>(len), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wstr.data(), static_cast<int>(wstr.size()), out.data(), len, nullptr, nullptr);
    return out;
}
#endif

} // namespace

std::expected<std::vector<DriveInfo>, std::string> HostFsProvider::GetLogicalDrives() {
    std::vector<DriveInfo> drives;

#ifdef _WIN32
    const DWORD mask = ::GetLogicalDrives();
    if (mask == 0) {
        return std::unexpected(std::format("GetLogicalDrives failed (code {})", GetLastError()));
    }

    for (int i = 0; i < 26; ++i) {
        if ((mask & (1u << i)) == 0) {
            continue;
        }

        wchar_t root_w[4] = { static_cast<wchar_t>(L'A' + i), L':', L'\\', L'\0' };
        DriveInfo info{};
        info.root_path = { static_cast<char>('A' + i), ':', '\\' };

        wchar_t vol_name[MAX_PATH + 1]{};
        if (GetVolumeInformationW(root_w, vol_name, MAX_PATH, nullptr, nullptr, nullptr, nullptr, 0)) {
            info.volume_label = WideToUtf8(vol_name);
        }

        ULARGE_INTEGER free_avail{}, total_bytes{}, total_free{};
        if (GetDiskFreeSpaceExW(root_w, &free_avail, &total_bytes, &total_free)) {
            info.total_bytes = total_bytes.QuadPart;
            info.free_bytes = free_avail.QuadPart;
        }

        drives.push_back(std::move(info));
    }
#else
    drives.push_back(DriveInfo{ .root_path = "/", .volume_label = "root" });
#endif

    return drives;
}

std::expected<std::vector<FileEntry>, std::string> HostFsProvider::ListDirectory(
    const std::filesystem::path& dir_path
) {
    std::error_code ec;
    if (!std::filesystem::exists(dir_path, ec) || !std::filesystem::is_directory(dir_path, ec)) {
        return std::unexpected(std::format("Директория не существует: {}", dir_path.string()));
    }

    std::vector<FileEntry> entries;
    std::filesystem::directory_iterator it(
        dir_path,
        std::filesystem::directory_options::skip_permission_denied,
        ec
    );

    if (ec) {
        return std::unexpected(std::format("Ошибка открытия директории {}: {}", dir_path.string(), ec.message()));
    }

    for (const auto& entry : it) {
        std::error_code item_ec;
        FileEntry item{};
        item.name = entry.path().filename().u8string().empty()
            ? entry.path().filename().string()
            : reinterpret_cast<const char*>(entry.path().filename().u8string().c_str());

        item.is_directory = entry.is_directory(item_ec);
        if (!item.is_directory) {
            item.size_bytes = entry.file_size(item_ec);
        }

        const auto ftime = entry.last_write_time(item_ec);
        if (!item_ec) {
            item.last_write_unix_sec = FileTimeToUnixSeconds(ftime);
        }

#ifdef _WIN32
        const DWORD attrs = GetFileAttributesW(entry.path().c_str());
        if (attrs != INVALID_FILE_ATTRIBUTES) {
            item.is_hidden = (attrs & FILE_ATTRIBUTE_HIDDEN) != 0;
            item.is_readonly = (attrs & FILE_ATTRIBUTE_READONLY) != 0;
        }
#endif
        entries.push_back(std::move(item));
    }

    // Сортировка: сначала директории, затем файлы по алфавиту (без учёта регистра)
    std::sort(entries.begin(), entries.end(), [](const FileEntry& a, const FileEntry& b) {
        if (a.is_directory != b.is_directory) {
            return a.is_directory > b.is_directory;
        }
        return std::lexicographical_compare(
            a.name.begin(), a.name.end(),
            b.name.begin(), b.name.end(),
            [](unsigned char c1, unsigned char c2) {
                return std::tolower(c1) < std::tolower(c2);
            }
        );
    });

    return entries;
}

std::expected<void, std::string> HostFsProvider::CreateDirectory(const std::filesystem::path& dir_path) {
    std::error_code ec;
    std::filesystem::create_directories(dir_path, ec);
    if (ec) {
        return std::unexpected(std::format("Не удалось создать директорию {}: {}", dir_path.string(), ec.message()));
    }
    return {};
}

std::expected<void, std::string> HostFsProvider::DeletePath(const std::filesystem::path& target_path) {
    std::error_code ec;
    if (!std::filesystem::exists(target_path, ec)) {
        return std::unexpected(std::format("Путь не найден: {}", target_path.string()));
    }

    std::filesystem::remove_all(target_path, ec);
    if (ec) {
        return std::unexpected(std::format("Ошибка удаления {}: {}", target_path.string(), ec.message()));
    }
    return {};
}

std::expected<void, std::string> HostFsProvider::RenamePath(
    const std::filesystem::path& old_path,
    const std::filesystem::path& new_path
) {
    std::error_code ec;
    std::filesystem::rename(old_path, new_path, ec);
    if (ec) {
        return std::unexpected(std::format("Ошибка переименования: {}", ec.message()));
    }
    return {};
}

std::expected<FileEntry, std::string> HostFsProvider::GetFileMetadata(const std::filesystem::path& target_path) {
    std::error_code ec;
    if (!std::filesystem::exists(target_path, ec)) {
        return std::unexpected(std::format("Файл не найден: {}", target_path.string()));
    }

    FileEntry item{};
    const auto u8name = target_path.filename().u8string();
    item.name.assign(reinterpret_cast<const char*>(u8name.data()), u8name.size());
    item.is_directory = std::filesystem::is_directory(target_path, ec);

    if (!item.is_directory) {
        item.size_bytes = std::filesystem::file_size(target_path, ec);
        if (ec) {
            return std::unexpected(std::format("Не удалось получить размер файла: {}", ec.message()));
        }
    }

    const auto ftime = std::filesystem::last_write_time(target_path, ec);
    if (!ec) {
        item.last_write_unix_sec = FileTimeToUnixSeconds(ftime);
    }

    return item;
}

std::vector<std::uint8_t> HostFsProvider::SerializeEntries(const std::vector<FileEntry>& entries) {
    std::vector<std::uint8_t> out;
    const std::uint32_t count = static_cast<std::uint32_t>(entries.size());
    out.resize(sizeof(std::uint32_t));
    std::memcpy(out.data(), &count, sizeof(std::uint32_t));

    for (const auto& e : entries) {
        const std::uint16_t name_len = static_cast<std::uint16_t>(e.name.size());
        const std::uint8_t flags = (e.is_directory ? 1u : 0u) |
                                   (e.is_hidden ? 2u : 0u) |
                                   (e.is_readonly ? 4u : 0u);

        const std::size_t offset = out.size();
        out.resize(offset + sizeof(std::uint16_t) + name_len + 1 + sizeof(std::uint64_t) + sizeof(std::int64_t));

        std::uint8_t* ptr = out.data() + offset;
        std::memcpy(ptr, &name_len, sizeof(std::uint16_t));
        ptr += sizeof(std::uint16_t);

        std::memcpy(ptr, e.name.data(), name_len);
        ptr += name_len;

        *ptr++ = flags;
        std::memcpy(ptr, &e.size_bytes, sizeof(std::uint64_t));
        ptr += sizeof(std::uint64_t);

        std::memcpy(ptr, &e.last_write_unix_sec, sizeof(std::int64_t));
    }

    return out;
}

std::expected<std::vector<FileEntry>, std::string> HostFsProvider::DeserializeEntries(
    std::span<const std::uint8_t> data
) {
    if (data.size() < sizeof(std::uint32_t)) {
        return std::unexpected("Повреждённый пакет списка файлов.");
    }

    std::uint32_t count = 0;
    std::memcpy(&count, data.data(), sizeof(std::uint32_t));
    std::size_t pos = sizeof(std::uint32_t);

    std::vector<FileEntry> entries;
    entries.reserve(count);

    for (std::uint32_t i = 0; i < count; ++i) {
        if (pos + sizeof(std::uint16_t) > data.size()) {
            return std::unexpected("Неожиданный конец буфера при чтении имени файла.");
        }

        std::uint16_t name_len = 0;
        std::memcpy(&name_len, data.data() + pos, sizeof(std::uint16_t));
        pos += sizeof(std::uint16_t);

        const std::size_t tail_size = name_len + 1 + sizeof(std::uint64_t) + sizeof(std::int64_t);
        if (pos + tail_size > data.size()) {
            return std::unexpected("Неожиданный конец буфера при чтении метаданных файла.");
        }

        FileEntry item{};
        item.name.assign(reinterpret_cast<const char*>(data.data() + pos), name_len);
        pos += name_len;

        const std::uint8_t flags = data[pos++];
        item.is_directory = (flags & 1u) != 0;
        item.is_hidden = (flags & 2u) != 0;
        item.is_readonly = (flags & 4u) != 0;

        std::memcpy(&item.size_bytes, data.data() + pos, sizeof(std::uint64_t));
        pos += sizeof(std::uint64_t);

        std::memcpy(&item.last_write_unix_sec, data.data() + pos, sizeof(std::int64_t));
        pos += sizeof(std::int64_t);

        entries.push_back(std::move(item));
    }

    return entries;
}

} // namespace rdp::fs
