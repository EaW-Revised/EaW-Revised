#pragma once
// A native file opened for reading that hands a large read to the OS as one request.
//
// std::ifstream does not: Microsoft's C++ library serves every read above 4095 bytes in 4095-byte fread calls, so a
// 1 MiB read reaches the OS as about 256 reads of 4 KiB each. A C stream passes a large fread straight through.
//
// Header only and standard library only: the mods service and the launcher use it without linking the VFS.
#include <cstddef>
#include <cstdint>
#include <cstdio>
#ifdef _WIN32
#include <share.h>
#endif

namespace eawr::vfs {

class BinaryFile {
public:
    // std::filesystem::path::value_type, so a caller passes path.c_str() and this header needs no <filesystem>.
#ifdef _WIN32
    using NativeChar = wchar_t;
#else
    using NativeChar = char;
#endif
    BinaryFile() = default;
    explicit BinaryFile(const NativeChar* file) noexcept { open(file); }
    ~BinaryFile() { close(); }
    BinaryFile(const BinaryFile&) = delete;
    BinaryFile& operator=(const BinaryFile&) = delete;

    bool open(const NativeChar* file) noexcept {
        close();
#ifdef _WIN32
        stream_ = ::_wfsopen(file, L"rb", _SH_DENYNO); // shares as std::ifstream does
#else
        stream_ = std::fopen(file, "rb");
#endif
        return stream_ != nullptr;
    }

    [[nodiscard]] explicit operator bool() const noexcept { return stream_ != nullptr; }

    // To an absolute byte position; past the end succeeds and the next read delivers nothing.
    [[nodiscard]] bool seek(const std::uint64_t offset) noexcept {
        if (!stream_ || offset > static_cast<std::uint64_t>(INT64_MAX)) return false;
        std::clearerr(stream_);
#ifdef _WIN32
        return ::_fseeki64(stream_, static_cast<long long>(offset), SEEK_SET) == 0;
#else
        return ::fseeko(stream_, static_cast<off_t>(offset), SEEK_SET) == 0;
#endif
    }

    // The bytes delivered: fewer than asked at the end of the file or on a failure (failed() tells them apart).
    [[nodiscard]] std::size_t read(void* target, const std::size_t size) noexcept {
        return stream_ && size != 0 ? std::fread(target, 1, size, stream_) : 0;
    }

    [[nodiscard]] bool read_exact(void* target, const std::size_t size) noexcept {
        return stream_ && read(target, size) == size;
    }

    [[nodiscard]] bool failed() const noexcept { return !stream_ || std::ferror(stream_) != 0; }

private:
    void close() noexcept {
        if (stream_) std::fclose(stream_);
        stream_ = nullptr;
    }
    std::FILE* stream_{};
};

} // namespace eawr::vfs
