#pragma once
// One decoded PGLua prototype (docs/behaviour/pglua-chunks.md), shared by the converter and the listing.
#include "eawr/core/result.hpp"

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace eawr::script::pglua {

struct StoredString {
    bool present{false};
    std::string bytes;
};

struct Local {
    StoredString name;
    std::int32_t start_pc{0};
    std::int32_t end_pc{0};
};

struct Constant {
    std::uint8_t tag{0};
    double number{0.0};
    StoredString string{};
};

struct Prototype {
    StoredString source;
    std::int32_t first_line{0};
    std::int32_t persistence_id{0};
    std::uint8_t upvalues{0};
    std::uint8_t parameters{0};
    std::uint8_t vararg{0};
    std::uint8_t max_stack{0};
    std::vector<std::int32_t> lines;
    std::vector<Local> locals;
    std::vector<StoredString> upvalue_names;
    std::vector<Constant> constants;
    std::vector<Prototype> nested;
    std::vector<std::uint32_t> code;
};

// The validated root prototype of a PGLua chunk.
[[nodiscard]] core::Result<Prototype> decode(std::span<const std::byte> input, std::string logical_source);

} // namespace eawr::script::pglua
