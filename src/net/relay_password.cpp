#include "relay_directory.hpp"
#include "relay_secret.hpp"
#include <cstdint>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <bcrypt.h>
#elif defined(EAWR_RELAY_TLS_MBEDTLS) && EAWR_RELAY_TLS_MBEDTLS
#include <mbedtls/pkcs5.h>
#include <mbedtls/platform_util.h>
#else
#include <openssl/crypto.h>
#include <openssl/evp.h>
#endif

namespace eawr::net::relay {
void wipe(std::span<std::uint8_t> bytes) {
#ifdef _WIN32
    SecureZeroMemory(bytes.data(), bytes.size());
#elif defined(EAWR_RELAY_TLS_MBEDTLS) && EAWR_RELAY_TLS_MBEDTLS
    mbedtls_platform_zeroize(bytes.data(), bytes.size());
#else
    OPENSSL_cleanse(bytes.data(), bytes.size());
#endif
}
core::Result<std::string> password_hash(std::string_view password, std::string_view salt) {
    if (password.empty() || password.size() > 128 || salt.size() != 32)
        return core::Result<std::string>::failure(error(1540, "Invalid password hash input"));
    std::array<unsigned char, 32> result{};
    bool success{};
#ifdef _WIN32
    BCRYPT_ALG_HANDLE algorithm{};
    if (BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, BCRYPT_ALG_HANDLE_HMAC_FLAG) == 0) {
        success = BCryptDeriveKeyPBKDF2(algorithm,
            reinterpret_cast<PUCHAR>(const_cast<char*>(password.data())), static_cast<ULONG>(password.size()),
            reinterpret_cast<PUCHAR>(const_cast<char*>(salt.data())), static_cast<ULONG>(salt.size()),
            120000, result.data(), static_cast<ULONG>(result.size()), 0) == 0;
        BCryptCloseAlgorithmProvider(algorithm, 0);
    }
#elif defined(EAWR_RELAY_TLS_MBEDTLS) && EAWR_RELAY_TLS_MBEDTLS
    success = mbedtls_pkcs5_pbkdf2_hmac_ext(MBEDTLS_MD_SHA256,
        reinterpret_cast<const unsigned char*>(password.data()), password.size(),
        reinterpret_cast<const unsigned char*>(salt.data()), salt.size(),
        120000, static_cast<std::uint32_t>(result.size()), result.data()) == 0;
#else
    success = PKCS5_PBKDF2_HMAC(password.data(), static_cast<int>(password.size()),
        reinterpret_cast<const unsigned char*>(salt.data()), static_cast<int>(salt.size()),
        120000, EVP_sha256(), static_cast<int>(result.size()), result.data()) == 1;
#endif
    if (!success) return core::Result<std::string>::failure(error(1550, "Password hash failed"));
    constexpr char hex[] = "0123456789abcdef";
    std::string encoded; encoded.reserve(64);
    for (const auto byte : result) { encoded += hex[byte >> 4]; encoded += hex[byte & 15]; }
    return core::Result<std::string>::success(std::move(encoded));
}
} // namespace eawr::net::relay
