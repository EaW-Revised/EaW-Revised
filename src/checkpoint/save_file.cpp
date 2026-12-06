#include "eawr/checkpoint/save_file.hpp"
#include "encoding_internal.hpp"

#define Z_PREFIX
#include "../../third_party/zlib/zlib.h"

#include <algorithm>
#include <limits>
#include <utility>

namespace eawr::checkpoint {
namespace {
using Bytes = std::vector<std::uint8_t>;
using Result = core::Result<Bytes>;

Result fail(std::string_view code, std::string message, std::string_view path) {
    return Result::failure(detail::diagnostic(code, std::move(message), path));
}

constexpr std::array<std::uint8_t, 8> save_magic{'E', 'A', 'W', 'R', 'D', 'F', 'L', '1'};
constexpr std::size_t save_header_size = save_magic.size() + 4;
static_assert(max_bytes <= std::numeric_limits<std::uint32_t>::max());
}

bool compressed_save_file(std::span<const std::uint8_t> bytes) noexcept {
    return bytes.size() >= save_magic.size() && std::equal(save_magic.begin(), save_magic.end(), bytes.begin());
}

Result write_save_file(const Checkpoint& snapshot) {
    auto raw = write_checkpoint(snapshot);
    if (!raw) return raw;
    const auto size = raw.value().size();
    Bytes file(size);
    auto capacity = size - save_header_size;
    const auto status = compress2_z(file.data() + save_header_size, &capacity, raw.value().data(), size, Z_BEST_SPEED);
    if (status == Z_BUF_ERROR || (status == Z_OK && save_header_size + capacity >= size)) return raw;
    if (status != Z_OK) return fail(diagnostic_codes::malformed, "Cannot compress checkpoint for publication.", {});
    std::copy(save_magic.begin(), save_magic.end(), file.begin());
    for (unsigned i = 0; i < 4; ++i) file[save_magic.size() + i] = static_cast<std::uint8_t>(size >> (8 * i));
    file.resize(save_header_size + capacity);
    return Result::success(std::move(file));
}

Result expand_save_file(std::span<const std::uint8_t> file, std::string_view path) {
    if (!compressed_save_file(file) || file.size() <= save_header_size || file.size() > max_bytes)
        return fail(diagnostic_codes::malformed, "Invalid compressed checkpoint header.", path);
    std::uint32_t size{};
    for (unsigned i = 0; i < 4; ++i) size |= static_cast<std::uint32_t>(file[save_magic.size() + i]) << (8 * i);
    if (size < header_size || size > max_bytes)
        return fail(diagnostic_codes::resource_limit, "Expanded checkpoint size is outside its limits.", path);
    // Grow only as the stream produces output: an unverified length is not an allocation request.
    z_stream stream{};
    stream.next_in = const_cast<Bytef*>(file.data() + save_header_size);
    stream.avail_in = static_cast<uInt>(file.size() - save_header_size);
    if (inflateInit(&stream) != Z_OK)
        return fail(diagnostic_codes::resource_limit, "Cannot initialize checkpoint decompression.", path);
    struct EndInflate {
        z_stream& stream;
        ~EndInflate() { inflateEnd(&stream); }
    } end{stream};
    Bytes raw;
    int status = Z_OK;
    while (status == Z_OK && raw.size() < size) {
        const auto written = raw.size();
        raw.resize(std::min<std::size_t>(size, std::max<std::size_t>(65536, written * 2)));
        stream.next_out = raw.data() + written;
        stream.avail_out = static_cast<uInt>(raw.size() - written);
        status = inflate(&stream, Z_NO_FLUSH);
        if (stream.avail_out != 0) break;
    }
    if (status == Z_OK && stream.total_out == size) {
        Bytef extra{};
        stream.next_out = &extra;
        stream.avail_out = 1;
        status = inflate(&stream, Z_FINISH);
    }
    if (status != Z_STREAM_END || stream.total_out != size || stream.avail_in != 0
        || !std::equal(magic.begin(), magic.end(), raw.begin()))
        return fail(diagnostic_codes::malformed, "Invalid compressed checkpoint payload.", path);
    return Result::success(std::move(raw));
}

} // namespace eawr::checkpoint
