#pragma once

#include <array>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>

namespace rdp::fs {

inline constexpr std::size_t kSha256DigestSize = 32;
using Sha256Digest = std::array<std::uint8_t, kSha256DigestSize>;

class IntegrityVerifier {
public:
    // Потоково вычисляет SHA-256 файла на диске блоками по 64 КБ
    [[nodiscard]] static std::expected<Sha256Digest, std::string> ComputeFileSha256(
        const std::filesystem::path& file_path
    );

    // Вычисляет SHA-256 буфера в памяти
    [[nodiscard]] static std::expected<Sha256Digest, std::string> ComputeBufferSha256(
        std::span<const std::uint8_t> data
    );

    // Сверка хэша принятого файла с эталонным значением от отправителя
    [[nodiscard]] static std::expected<bool, std::string> VerifyFileChecksum(
        const std::filesystem::path& file_path,
        const Sha256Digest& expected_digest
    );

    // Вспомогательные функции конвертации в/из hex-строки
    [[nodiscard]] static std::string ToHexString(const Sha256Digest& digest);
    [[nodiscard]] static std::expected<Sha256Digest, std::string> FromHexString(std::string_view hex);
};

} // namespace rdp::fs
