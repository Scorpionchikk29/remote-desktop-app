#include "rmt/crypto/crypto_session.hpp"

#include <cstring>
#include <format>

#include <openssl/core_names.h>
#include <openssl/crypto.h>
#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/hmac.h>
#include <openssl/kdf.h>
#include <openssl/rand.h>

namespace rdp::crypto {

namespace {

std::string GetOpenSslError() {
    const unsigned long err = ERR_get_error();
    if (err == 0) {
        return "Неизвестная ошибка OpenSSL";
    }
    char buf[256]{};
    ERR_error_string_n(err, buf, sizeof(buf));
    return std::string(buf);
}

struct EvpPkeyDeleter {
    void operator()(EVP_PKEY* p) const noexcept { EVP_PKEY_free(p); }
};
using EvpPkeyPtr = std::unique_ptr<EVP_PKEY, EvpPkeyDeleter>;

struct EvpPkeyCtxDeleter {
    void operator()(EVP_PKEY_CTX* c) const noexcept { EVP_PKEY_CTX_free(c); }
};
using EvpPkeyCtxPtr = std::unique_ptr<EVP_PKEY_CTX, EvpPkeyCtxDeleter>;

struct EvpCipherCtxDeleter {
    void operator()(EVP_CIPHER_CTX* c) const noexcept { EVP_CIPHER_CTX_free(c); }
};
using EvpCipherCtxPtr = std::unique_ptr<EVP_CIPHER_CTX, EvpCipherCtxDeleter>;

struct EvpKdfDeleter {
    void operator()(EVP_KDF* k) const noexcept { EVP_KDF_free(k); }
};
using EvpKdfPtr = std::unique_ptr<EVP_KDF, EvpKdfDeleter>;

struct EvpKdfCtxDeleter {
    void operator()(EVP_KDF_CTX* c) const noexcept { EVP_KDF_CTX_free(c); }
};
using EvpKdfCtxPtr = std::unique_ptr<EVP_KDF_CTX, EvpKdfCtxDeleter>;

} // namespace

struct CryptoSession::Impl {
    EvpPkeyPtr local_keypair;
};

CryptoSession::CryptoSession() : impl_(std::make_unique<Impl>()) {}

CryptoSession::~CryptoSession() {
    OPENSSL_cleanse(session_key_.data(), session_key_.size());
    OPENSSL_cleanse(iv_salt_.data(), iv_salt_.size());
}

CryptoSession::CryptoSession(CryptoSession&& other) noexcept
    : impl_(std::move(other.impl_)),
      session_key_(other.session_key_),
      iv_salt_(other.iv_salt_),
      tx_counter_(other.tx_counter_.load(std::memory_order_relaxed)),
      session_established_(other.session_established_) {
    OPENSSL_cleanse(other.session_key_.data(), other.session_key_.size());
    other.session_established_ = false;
}

CryptoSession& CryptoSession::operator=(CryptoSession&& other) noexcept {
    if (this != &other) {
        OPENSSL_cleanse(session_key_.data(), session_key_.size());
        impl_ = std::move(other.impl_);
        session_key_ = other.session_key_;
        iv_salt_ = other.iv_salt_;
        tx_counter_.store(other.tx_counter_.load(std::memory_order_relaxed), std::memory_order_relaxed);
        session_established_ = other.session_established_;

        OPENSSL_cleanse(other.session_key_.data(), other.session_key_.size());
        other.session_established_ = false;
    }
    return *this;
}

std::expected<PublicKeyBytes, std::string> CryptoSession::GenerateKeyPair() {
    EvpPkeyCtxPtr pctx(EVP_PKEY_CTX_new_id(EVP_PKEY_X25519, nullptr));
    if (!pctx) {
        return std::unexpected(std::format("EVP_PKEY_CTX_new_id failed: {}", GetOpenSslError()));
    }

    if (EVP_PKEY_keygen_init(pctx.get()) <= 0) {
        return std::unexpected(std::format("EVP_PKEY_keygen_init failed: {}", GetOpenSslError()));
    }

    EVP_PKEY* raw_pkey = nullptr;
    if (EVP_PKEY_keygen(pctx.get(), &raw_pkey) <= 0) {
        return std::unexpected(std::format("EVP_PKEY_keygen failed: {}", GetOpenSslError()));
    }
    impl_->local_keypair.reset(raw_pkey);

    PublicKeyBytes pub_key{};
    std::size_t pub_len = pub_key.size();
    if (EVP_PKEY_get_raw_public_key(impl_->local_keypair.get(), pub_key.data(), &pub_len) <= 0 ||
        pub_len != kX25519KeySize) {
        return std::unexpected(std::format("EVP_PKEY_get_raw_public_key failed: {}", GetOpenSslError()));
    }

    return pub_key;
}

std::expected<void, std::string> CryptoSession::DeriveSharedSecret(
    std::span<const std::uint8_t, kX25519KeySize> peer_public_key,
    std::string_view context_info
) {
    if (!impl_->local_keypair) {
        return std::unexpected("Локальная пара ключей X25519 не сгенерирована.");
    }

    EvpPkeyPtr peer_pkey(EVP_PKEY_new_raw_public_key(
        EVP_PKEY_X25519,
        nullptr,
        peer_public_key.data(),
        peer_public_key.size()
    ));
    if (!peer_pkey) {
        return std::unexpected(std::format("Некорректный публичный ключ собеседника: {}", GetOpenSslError()));
    }

    EvpPkeyCtxPtr derive_ctx(EVP_PKEY_CTX_new(impl_->local_keypair.get(), nullptr));
    if (!derive_ctx || EVP_PKEY_derive_init(derive_ctx.get()) <= 0 ||
        EVP_PKEY_derive_set_peer(derive_ctx.get(), peer_pkey.get()) <= 0) {
        return std::unexpected(std::format("Ошибка инициализации ECDH: {}", GetOpenSslError()));
    }

    std::array<std::uint8_t, kX25519KeySize> shared_secret{};
    std::size_t secret_len = shared_secret.size();
    if (EVP_PKEY_derive(derive_ctx.get(), shared_secret.data(), &secret_len) <= 0 ||
        secret_len != kX25519KeySize) {
        return std::unexpected(std::format("Ошибка вычисления общего секрета: {}", GetOpenSslError()));
    }

    EvpKdfPtr kdf(EVP_KDF_fetch(nullptr, "HKDF", nullptr));
    if (!kdf) {
        OPENSSL_cleanse(shared_secret.data(), shared_secret.size());
        return std::unexpected(std::format("EVP_KDF_fetch(HKDF) failed: {}", GetOpenSslError()));
    }

    EvpKdfCtxPtr kctx(EVP_KDF_CTX_new(kdf.get()));
    if (!kctx) {
        OPENSSL_cleanse(shared_secret.data(), shared_secret.size());
        return std::unexpected(std::format("EVP_KDF_CTX_new failed: {}", GetOpenSslError()));
    }

    char digest_name[] = "SHA256";
    OSSL_PARAM params[] = {
        OSSL_PARAM_construct_utf8_string(OSSL_KDF_PARAM_DIGEST, digest_name, 0),
        OSSL_PARAM_construct_octet_string(OSSL_KDF_PARAM_KEY, shared_secret.data(), shared_secret.size()),
        OSSL_PARAM_construct_octet_string(
            OSSL_KDF_PARAM_INFO,
            const_cast<char*>(context_info.data()),
            context_info.size()
        ),
        OSSL_PARAM_construct_end()
    };

    std::array<std::uint8_t, kAes256KeySize + 4> derived_material{};
    const int kdf_ok = EVP_KDF_derive(kctx.get(), derived_material.data(), derived_material.size(), params);
    OPENSSL_cleanse(shared_secret.data(), shared_secret.size());

    if (kdf_ok <= 0) {
        return std::unexpected(std::format("HKDF derive failed: {}", GetOpenSslError()));
    }

    std::memcpy(session_key_.data(), derived_material.data(), kAes256KeySize);
    std::memcpy(iv_salt_.data(), derived_material.data() + kAes256KeySize, iv_salt_.size());
    OPENSSL_cleanse(derived_material.data(), derived_material.size());

    tx_counter_.store(1, std::memory_order_relaxed);
    session_established_ = true;

    impl_->local_keypair.reset();
    return {};
}

std::expected<ChallengeBytes, std::string> CryptoSession::GenerateChallenge() {
    ChallengeBytes challenge{};
    if (RAND_bytes(challenge.data(), static_cast<int>(challenge.size())) != 1) {
        return std::unexpected(std::format("RAND_bytes failed: {}", GetOpenSslError()));
    }
    return challenge;
}

std::expected<HmacDigest, std::string> CryptoSession::ComputePasswordHmac(
    std::string_view password,
    std::span<const std::uint8_t> challenge
) {
    HmacDigest digest{};
    unsigned int len = 0;

    const unsigned char* res = HMAC(
        EVP_sha256(),
        password.data(),
        static_cast<int>(password.size()),
        challenge.data(),
        challenge.size(),
        digest.data(),
        &len
    );

    if (res == nullptr || len != kHmacSha256Size) {
        return std::unexpected(std::format("HMAC-SHA256 failed: {}", GetOpenSslError()));
    }
    return digest;
}

bool CryptoSession::VerifyPasswordHmac(
    std::string_view password,
    std::span<const std::uint8_t> challenge,
    std::span<const std::uint8_t, kHmacSha256Size> received_hmac
) {
    auto expected_hmac = ComputePasswordHmac(password, challenge);
    if (!expected_hmac) {
        return false;
    }
    return CRYPTO_memcmp(expected_hmac->data(), received_hmac.data(), kHmacSha256Size) == 0;
}

std::expected<std::vector<std::uint8_t>, std::string> CryptoSession::EncryptPacket(
    std::span<const std::uint8_t> plaintext,
    std::span<const std::uint8_t> aad
) {
    if (!session_established_) {
        return std::unexpected("Криптографическая сессия не установлена.");
    }

    std::array<std::uint8_t, kGcmIvSize> iv{};
    std::memcpy(iv.data(), iv_salt_.data(), iv_salt_.size());
    const std::uint64_t seq = tx_counter_.fetch_add(1, std::memory_order_relaxed);
    for (std::size_t i = 0; i < 8; ++i) {
        iv[4 + i] = static_cast<std::uint8_t>((seq >> (56 - i * 8)) & 0xFF);
    }

    EvpCipherCtxPtr ctx(EVP_CIPHER_CTX_new());
    if (!ctx) {
        return std::unexpected(std::format("EVP_CIPHER_CTX_new failed: {}", GetOpenSslError()));
    }

    if (EVP_EncryptInit_ex(ctx.get(), EVP_aes_256_gcm(), nullptr, nullptr, nullptr) != 1 ||
        EVP_CIPHER_CTX_ctrl(ctx.get(), EVP_CTRL_GCM_SET_IVLEN, static_cast<int>(iv.size()), nullptr) != 1 ||
        EVP_EncryptInit_ex(ctx.get(), nullptr, nullptr, session_key_.data(), iv.data()) != 1) {
        return std::unexpected(std::format("AES-GCM init failed: {}", GetOpenSslError()));
    }

    int len = 0;
    if (!aad.empty()) {
        if (EVP_EncryptUpdate(ctx.get(), nullptr, &len, aad.data(), static_cast<int>(aad.size())) != 1) {
            return std::unexpected(std::format("AES-GCM AAD failed: {}", GetOpenSslError()));
        }
    }

    std::vector<std::uint8_t> output(kGcmIvSize + plaintext.size() + kGcmTagSize);
    std::memcpy(output.data(), iv.data(), kGcmIvSize);

    if (!plaintext.empty()) {
        if (EVP_EncryptUpdate(
                ctx.get(),
                output.data() + kGcmIvSize,
                &len,
                plaintext.data(),
                static_cast<int>(plaintext.size())
            ) != 1) {
            return std::unexpected(std::format("AES-GCM encrypt update failed: {}", GetOpenSslError()));
        }
    }

    int final_len = 0;
    if (EVP_EncryptFinal_ex(ctx.get(), output.data() + kGcmIvSize + len, &final_len) != 1) {
        return std::unexpected(std::format("AES-GCM encrypt final failed: {}", GetOpenSslError()));
    }

    if (EVP_CIPHER_CTX_ctrl(
            ctx.get(),
            EVP_CTRL_GCM_GET_TAG,
            static_cast<int>(kGcmTagSize),
            output.data() + kGcmIvSize + plaintext.size()
        ) != 1) {
        return std::unexpected(std::format("AES-GCM get tag failed: {}", GetOpenSslError()));
    }

    return output;
}

std::expected<std::vector<std::uint8_t>, std::string> CryptoSession::DecryptPacket(
    std::span<const std::uint8_t> packet,
    std::span<const std::uint8_t> aad
) const {
    if (!session_established_) {
        return std::unexpected("Криптографическая сессия не установлена.");
    }

    if (packet.size() < kGcmIvSize + kGcmTagSize) {
        return std::unexpected("Слишком короткий зашифрованный пакет.");
    }

    const std::size_t ciphertext_len = packet.size() - kGcmIvSize - kGcmTagSize;
    const std::uint8_t* iv_ptr = packet.data();
    const std::uint8_t* ciphertext_ptr = packet.data() + kGcmIvSize;
    const std::uint8_t* tag_ptr = packet.data() + kGcmIvSize + ciphertext_len;

    EvpCipherCtxPtr ctx(EVP_CIPHER_CTX_new());
    if (!ctx) {
        return std::unexpected(std::format("EVP_CIPHER_CTX_new failed: {}", GetOpenSslError()));
    }

    if (EVP_DecryptInit_ex(ctx.get(), EVP_aes_256_gcm(), nullptr, nullptr, nullptr) != 1 ||
        EVP_CIPHER_CTX_ctrl(ctx.get(), EVP_CTRL_GCM_SET_IVLEN, static_cast<int>(kGcmIvSize), nullptr) != 1 ||
        EVP_DecryptInit_ex(ctx.get(), nullptr, nullptr, session_key_.data(), iv_ptr) != 1) {
        return std::unexpected(std::format("AES-GCM decrypt init failed: {}", GetOpenSslError()));
    }

    int len = 0;
    if (!aad.empty()) {
        if (EVP_DecryptUpdate(ctx.get(), nullptr, &len, aad.data(), static_cast<int>(aad.size())) != 1) {
            return std::unexpected(std::format("AES-GCM decrypt AAD failed: {}", GetOpenSslError()));
        }
    }

    std::vector<std::uint8_t> plaintext(ciphertext_len);
    if (ciphertext_len > 0) {
        if (EVP_DecryptUpdate(
                ctx.get(),
                plaintext.data(),
                &len,
                ciphertext_ptr,
                static_cast<int>(ciphertext_len)
            ) != 1) {
            return std::unexpected(std::format("AES-GCM decrypt update failed: {}", GetOpenSslError()));
        }
    }

    if (EVP_CIPHER_CTX_ctrl(
            ctx.get(),
            EVP_CTRL_GCM_SET_TAG,
            static_cast<int>(kGcmTagSize),
            const_cast<std::uint8_t*>(tag_ptr)
        ) != 1) {
        return std::unexpected(std::format("AES-GCM set tag failed: {}", GetOpenSslError()));
    }

    int final_len = 0;
    if (EVP_DecryptFinal_ex(ctx.get(), plaintext.data() + len, &final_len) <= 0) {
        return std::unexpected("Ошибка проверки целостности пакета (GCM Tag mismatch).");
    }

    return plaintext;
}

} // namespace rdp::crypto
