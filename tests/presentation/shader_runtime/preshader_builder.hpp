#pragma once

#include "eawr/assets/effect.hpp"

#include <array>
#include <bit>
#include <cstdint>
#include <cstring>
#include <deque>
#include <initializer_list>
#include <vector>

// Builds the framed preshader envelope (CTAB, PRSI, CLIT, FXLC) from instruction words for the tests. The words are the
// ones a Windows effect compile emits for the invented sources named next to each test; retail data is not embedded.
namespace eawr::tests::preshader {
struct Operand { std::uint32_t bank, index; std::uint32_t relative{0U}; };
struct Instruction { std::uint32_t op; std::vector<Operand> operands; };

class Builder final {
public:
    std::vector<double> literals;
    std::vector<Instruction> code;
    std::uint32_t version{0x46580201U};
    bool terminator{true};
    std::size_t prsi_dwords{11U};
    bool prsi{true}; // effect-level expressions (state initializers) carry no PRSI block
    std::uint32_t first_tag{0x42415443U}; // CTAB

    assets::EffectExpression build() {
        bytes_.clear();
        assets::EffectExpression result; result.version = version; result.byte_offset = 444U;
        section(result, first_tag == 0x42415443U ? assets::EffectCommentKind::constant_table : assets::EffectCommentKind::unknown, first_tag, {});
        if (prsi) section(result, assets::EffectCommentKind::unknown, 0x49535250U, std::vector<std::uint32_t>(prsi_dwords, 0U));
        std::vector<std::uint32_t> clit{static_cast<std::uint32_t>(literals.size())};
        for (const auto value : literals) {
            std::uint64_t raw; std::memcpy(&raw, &value, sizeof raw);
            clit.push_back(static_cast<std::uint32_t>(raw)); clit.push_back(static_cast<std::uint32_t>(raw >> 32U));
        }
        section(result, assets::EffectCommentKind::literal_table, 0x54494c43U, clit);
        std::vector<std::uint32_t> fxlc{static_cast<std::uint32_t>(code.size())};
        for (const auto& instruction : code) {
            fxlc.push_back(instruction.op); fxlc.push_back(static_cast<std::uint32_t>(instruction.operands.size() - 1U));
            for (const auto& operand : instruction.operands) { fxlc.push_back(operand.relative); fxlc.push_back(operand.bank); fxlc.push_back(operand.index); }
        }
        if (terminator) { fxlc.push_back(0xf0f0f0f0U); fxlc.push_back(0x0f0f0f0fU); }
        section(result, assets::EffectCommentKind::expression_code, 0x434c5846U, fxlc);
        return result;
    }
private:
    void section(assets::EffectExpression& result, assets::EffectCommentKind kind, std::uint32_t tag, const std::vector<std::uint32_t>& body) {
        auto& storage = bytes_.emplace_back();
        const auto push = [&](std::uint32_t value) { for (unsigned i = 0U; i < 4U; ++i) storage.push_back(static_cast<std::byte>((value >> (8U * i)) & 255U)); };
        push(tag); for (const auto value : body) push(value);
        result.sections.push_back({kind, tag, 1000U + result.sections.size() * 100U, storage});
    }
    std::deque<std::vector<std::byte>> bytes_;
};
} // namespace eawr::tests::preshader
