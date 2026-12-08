#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <expected>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace rdp::crypto {

inline constexpr std::size_t kX25519KeySize   = 32;
inline constexpr std::size_t kAes256KeySize   = 32;
inline constexpr std::size_t kGcmIvSize       = 12;
inline constexpr std::size_t kGcmTagSize      = 16;
inline constexpr std::size_t kHmacSha256Size  = 32;
inline constexpr std::size_t kChallengeSize   = 32;

using PublicKeyBytes = std::array<std::uint8_t, kX25519KeySize>;
using HmacDigest     = std::array<std::uint8_t, kHmacSha256Size>;
using ChallengeBytes = std::array<std::uint8_t, kChallengeSize>;

class CryptoSession {
public:
    CryptoSession();
    ~CryptoSession();

    CryptoSession(const CryptoSession&) = delete;
    CryptoSession& operator=(const CryptoSession&) = delete;
    CryptoSession(CryptoSession&&) noexcept;
    CryptoSession& operator=(CryptoSession&&) noexcept;

    // 1. Генерация эфемерной пары ключей X25519 для рукопожатия
    [[nodiscard]] std::expected<PublicKeyBytes, std::string> GenerateKeyPair();

    // 2. Вычисление общего секрета и выработка AES-256 ключа через HKDF-SHA256
    [[nodiscard]] std::expected<void, std::string> DeriveSharedSecret(
        std::span<const std::uint8_t, kX25519KeySize> peer_public_key,
        std::string_view context_info = "rdp-session-v1"
    );

    // 3. Генерация случайного challenge для проверки пароля
    [[nodiscard]] static std::expected<ChallengeBytes, std::string> GenerateChallenge();

    // 4. Вычисление и проверка HMAC-SHA256 (защита от timing-атак через CRYPTO_memcmp)
    [[nodiscard]] static std::expected<HmacDigest, std::string> ComputePasswordHmac(
        std::string_view password,
        std::span<const std::uint8_t> challenge
    );

    [[nodiscard]] static bool VerifyPasswordHmac(
        std::string_view password,
        std::span<const std::uint8_t> challenge,
        std::span<const std::uint8_t, kHmacSha256Size> received_hmac
    );

    // 5. Шифрование и расшифрование пакетов (AES-256-GCM)
    // Формат выходного буфера: [12 байт IV] + [N байт Ciphertext] + [16 байт GCM Tag]
    [[nodiscard]] std::expected<std::vector<std::uint8_t>, std::string> EncryptPacket(
        std::span<const std::uint8_t> plaintext,
        std::span<const std::uint8_t> aad = {}
    );

    [[nodiscard]] std::expected<std::vector<std::uint8_t>, std::string> DecryptPacket(
        std::span<const std::uint8_t> packet,
        std::span<const std::uint8_t> aad = {}
    ) const;

    [[nodiscard]] bool IsSessionEstablished() const noexcept { return session_established_; }

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;

    std::array<std::uint8_t, kAes256KeySize> session_key_{};
    std::array<std::uint8_t, 4> iv_salt_{};
    std::atomic<std::uint64_t> tx_counter_{0};
    bool session_established_ = false;
};

} // namespace rdp::crypto
