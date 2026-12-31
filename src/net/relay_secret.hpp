#pragma once
#include <cstdint>
#include <span>
#include <string>
#include <utility>

namespace eawr::net::relay {
// Overwrites memory in a way the compiler does not remove.
void wipe(std::span<std::uint8_t> bytes);
inline void wipe(std::string& text) { wipe(std::span(reinterpret_cast<std::uint8_t*>(text.data()), text.size())); }

// The salt and hash of a private room's password, as the directory row and the room keep them. Every copy overwrites itself when
// it ends: with its row or room, after use, or when the relay stops.
struct PasswordRecord {
    std::string salt, hash;
    PasswordRecord() = default;
    PasswordRecord(std::string salt_text, std::string hash_text) : salt(std::move(salt_text)), hash(std::move(hash_text)) {}
    PasswordRecord(const PasswordRecord&) = default;
    PasswordRecord(PasswordRecord&&) = default;
    PasswordRecord& operator=(PasswordRecord other) noexcept { salt.swap(other.salt); hash.swap(other.hash); return *this; }
    ~PasswordRecord() { wipe(salt); wipe(hash); }
};
} // namespace eawr::net::relay
