#include "rmt/fs/integrity_verifier.hpp"

#include <array>
#include <charconv>
#include <format>
#include <fstream>
#include <memory>

#include <openssl/crypto.h>
#include <openssl/evp.h>

namespace rdp::fs {

namespace {

struct EvpMdCtxDeleter {
    void operator()(EVP_MD_CTX* ctx) const noexcept { EVP_MD_CTX_free(ctx); }
};
using EvpMdCtxPtr = std::unique_ptr<EVP_MD_CTX, EvpMdCtxDeleter>;

constexpr std::size_t kHashChunkSize = 65536; // 64 КБ

} // namespace

std::expected<Sha256Digest, std::string> IntegrityVerifier::ComputeFileSha256(
    const std::filesystem::path& file_path
) {
    std::ifstream file(file_path, std::ios::binary);
    if (!file.is_open()) {
        return std::unexpected(std::format("Не удалось открыть файл для расчёта SHA-256: {}", file_path.string()));
    }

    EvpMdCtxPtr ctx(EVP_MD_CTX_new());
    if (!ctx || EVP_DigestInit_ex(ctx.get(), EVP_sha256(), nullptr) != 1) {
        return std::unexpected("Не удалось инициализировать контекст SHA-256.");
    }

    std::array<char, kHashChunkSize> buffer{};
    while (file) {
        file.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
        const std::streamsize bytes_read = file.gcount();
        if (bytes_read > 0) {
            if (EVP_DigestUpdate(ctx.get(), buffer.data(), static_cast<std::size_t>(bytes_read)) != 1) {
                return std::unexpected("Ошибка обновления хэша SHA-256 при чтении файла.");
            }
        }
    }

    if (file.bad()) {
        return std::unexpected(std::format("Ошибка ввода-вывода при чтении файла: {}", file_path.string()));
    }

    Sha256Digest digest{};
    unsigned int out_len = 0;
    if (EVP_DigestFinal_ex(ctx.get(), digest.data(), &out_len) != 1 || out_len != kSha256DigestSize) {
        return std::unexpected("Ошибка финализации хэша SHA-256.");
    }

    return digest;
}

std::expected<Sha256Digest, std::string> IntegrityVerifier::ComputeBufferSha256(
    std::span<const std::uint8_t> data
) {
    EvpMdCtxPtr ctx(EVP_MD_CTX_new());
    if (!ctx || EVP_DigestInit_ex(ctx.get(), EVP_sha256(), nullptr) != 1) {
        return std::unexpected("Не удалось инициализировать контекст SHA-256.");
    }

    if (!data.empty()) {
        if (EVP_DigestUpdate(ctx.get(), data.data(), data.size()) != 1) {
            return std::unexpected("Ошибка вычисления SHA-256 буфера.");
        }
    }

    Sha256Digest digest{};
    unsigned int out_len = 0;
    if (EVP_DigestFinal_ex(ctx.get(), digest.data(), &out_len) != 1 || out_len != kSha256DigestSize) {
        return std::unexpected("Ошибка финализации SHA-256 буфера.");
    }

    return digest;
}

std::expected<bool, std::string> IntegrityVerifier::VerifyFileChecksum(
    const std::filesystem::path& file_path,
    const Sha256Digest& expected_digest
) {
    auto actual = ComputeFileSha256(file_path);
    if (!actual) {
        return std::unexpected(actual.error());
    }
    return CRYPTO_memcmp(actual->data(), expected_digest.data(), kSha256DigestSize) == 0;
}

std::string IntegrityVerifier::ToHexString(const Sha256Digest& digest) {
    std::string hex;
    hex.reserve(kSha256DigestSize * 2);
    for (std::uint8_t byte : digest) {
        hex += std::format("{:02x}", byte);
    }
    return hex;
}

std::expected<Sha256Digest, std::string> IntegrityVerifier::FromHexString(std::string_view hex) {
    if (hex.size() != kSha256DigestSize * 2) {
        return std::unexpected("Некорректная длина hex-строки SHA-256 (ожидается 64 символа).");
    }

    Sha256Digest digest{};
    for (std::size_t i = 0; i < kSha256DigestSize; ++i) {
        const std::string_view byte_str = hex.substr(i * 2, 2);
        std::uint8_t val = 0;
        const auto [ptr, ec] = std::from_chars(byte_str.data(), byte_str.data() + 2, val, 16);
        if (ec != std::errc() || ptr != byte_str.data() + 2) {
            return std::unexpected("Некорректный hex-символ в строке SHA-256.");
        }
        digest[i] = val;
    }
    return digest;
}

} // namespace rdp::fs
