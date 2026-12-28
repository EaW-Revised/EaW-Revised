#pragma once

// A small compiled effect file, invented here, in the public container format: one technique with one pass, a vertex and a pixel
// program, one colour parameter, one texture and its sampler. Every field below can be changed on its own.
// tests/shaders/test_effect_version.py builds the same effect, so both readers of the fingerprint are held to one value.

#include <bit>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace eawr::testing {

struct CompiledEffect final {
    float literal = 0.5F;                          // a constant written inside the pixel program
    float tint = 0.25F;                            // the default of the parameter the program reads
    std::string compiler = "invented compiler 1";  // named in both programs
    std::string comment{};                         // a free comment in the pixel program
    std::uint32_t address = 1U;                    // the sampler's address mode: wrap
    std::uint32_t filter = 2U;                     // its magnification filter: linear
    std::uint32_t filter_state = 169U;             // 170 for minification instead
    std::uint32_t blend = 1U;                      // a state of the pass
    bool editor_technique = false;                 // a second technique in front, for the editor only
    std::string unread{};                          // the name of a parameter nobody reads; none when empty
    std::string engine_note{}, engine_text{};      // a text parameter the engine asks the file for, and what it says
    std::string picture{};                         // the texture's default
    std::string technique_note{};                  // the name of a number annotated to the technique

    [[nodiscard]] std::vector<std::byte> bytes() const {
        constexpr std::uint32_t absent = 0xffffffffU;
        Words pool{0U};
        const auto add = [&pool](const Words& words) {
            const std::uint32_t at = size(pool);
            pool.insert(pool.end(), words.begin(), words.end());
            return at;
        };
        const auto string = [&add](const std::string_view text) {
            Words record{static_cast<std::uint32_t>(text.size() + 1U)};
            append(record, packed(text));
            return add(record);
        };
        const auto type = [&](const std::uint32_t kind, const std::uint32_t category, const std::string_view name,
                              const std::string_view semantic = {}, const Words& shape = {}) {
            Words record{kind, category, name.empty() ? 0U : string(name), semantic.empty() ? 0U : string(semantic), 0U};
            append(record, shape);
            return add(record);
        };
        const Words one{1U, 1U}, four{4U, 1U}; // columns, rows
        const std::uint32_t number = type(2U, 0U, "", "", one);
        const std::uint32_t tint_type = type(3U, 1U, "Tint", "COLOR", four), tint_at = add({word(tint), 0U, 0U, word(1.0F)});
        const std::uint32_t texture_type = type(5U, 4U, "Base"), texture_at = add({1U});
        const std::uint32_t reference_type = type(5U, 4U, ""), reference_at = add({2U});
        const std::uint32_t address_at = add({address}), filter_at = add({filter}), blend_at = add({blend});
        const std::uint32_t sampler_type = type(12U, 4U, "BaseSampler");
        const std::uint32_t sampler_at = add({3U, 164U, 0U, reference_type, reference_at, 165U, 0U, number, address_at,
                                              filter_state, 0U, number, filter_at});
        const std::uint32_t vertex_type = type(16U, 4U, ""), vertex_at = add({3U});
        const std::uint32_t pixel_type = type(15U, 4U, ""), pixel_at = add({4U});
        const std::uint32_t technique = string("t0"), pass = string("p0");
        const std::uint32_t parameters = 3U + (unread.empty() ? 0U : 1U) + (engine_note.empty() ? 0U : 1U);
        Words body{parameters, editor_technique ? 2U : 1U, 0U, engine_note.empty() ? 5U : 6U,
                   tint_type, tint_at, 0U, 0U, texture_type, texture_at, 0U, 0U, sampler_type, sampler_at, 0U, 0U};
        if (!unread.empty()) {
            const std::uint32_t unread_type = type(3U, 0U, unread, "", one);
            append(body, {unread_type, add({0U}), 0U, 0U});
        }
        if (!engine_note.empty()) {
            const std::uint32_t note_type = type(4U, 4U, engine_note);
            append(body, {note_type, add({5U}), 0U, 0U});
        }
        if (editor_technique) append(body, {string("max_viewport"), 0U, 1U, pass, 0U, 0U});
        append(body, {technique, technique_note.empty() ? 0U : 1U, 1U});
        if (!technique_note.empty()) append(body, {type(2U, 0U, technique_note, "", one), blend_at});
        append(body, {pass, 0U, 3U, 27U, 0U, number, blend_at, 146U, 0U, vertex_type, vertex_at,
                      147U, 0U, pixel_type, pixel_at});
        const auto payload = [&body](const Words& words) { body.push_back(size(words)); append(body, words); };
        const auto stored = [&body](const std::uint32_t slot, const std::string_view text) {
            append(body, {slot, text.empty() ? 0U : static_cast<std::uint32_t>(text.size() + 1U)});
            if (!text.empty()) append(body, packed(text));
        };
        append(body, {engine_note.empty() ? 2U : 3U, 2U}); // stored objects, stored values
        stored(1U, picture);
        if (!engine_note.empty()) stored(5U, engine_text);
        body.push_back(3U);
        payload(vertex_program());
        append(body, {absent, 2U, 0U, 0U, 1U, 5U}); // the third parameter, the sampler, reads the texture: "Base" and its end
        append(body, packed("Base"));
        append(body, {editor_technique ? 1U : 0U, 0U, absent, 2U, 0U});
        payload(pixel_program());
        Words whole{0xfeff0901U, size(pool)};
        append(whole, pool);
        append(whole, body);
        std::vector<std::byte> result;
        for (const std::uint32_t value : whole)
            for (unsigned shift = 0U; shift < 32U; shift += 8U) result.push_back(static_cast<std::byte>((value >> shift) & 255U));
        return result;
    }

private:
    using Words = std::vector<std::uint32_t>;
    [[nodiscard]] static std::uint32_t word(const float value) { return std::bit_cast<std::uint32_t>(value); }
    [[nodiscard]] static std::uint32_t size(const Words& words) { return static_cast<std::uint32_t>(words.size() * 4U); }
    static void append(Words& to, const Words& from) { to.insert(to.end(), from.begin(), from.end()); }
    // The text and its end, filled up to whole words.
    [[nodiscard]] static Words packed(const std::string_view text) {
        Words result(text.size() / 4U + 1U, 0U);
        for (std::size_t i = 0U; i < text.size(); ++i)
            result[i / 4U] |= static_cast<std::uint32_t>(static_cast<unsigned char>(text[i])) << (8U * (i % 4U));
        return result;
    }
    static void add_comment(Words& program, const Words& body) {
        program.push_back((static_cast<std::uint32_t>(body.size()) << 16U) | 0xfffeU);
        append(program, body);
    }
    // A program's constant table: Tint in the first float register and the sampler, or nothing.
    [[nodiscard]] Words table(const std::uint32_t version, const std::string_view target, const bool constants) const {
        Words result{28U, 0U, version, constants ? 2U : 0U, 28U, 0U, 0U};
        if (constants) {
            result.resize(17U);
            const std::uint32_t vector = size(result);
            append(result, {0x00030001U, 0x00040001U, 1U, 0U});
            const std::uint32_t sampler = size(result);
            append(result, {0x000c0004U, 0x00010001U, 1U, 0U});
            const Words tint_row{size(result), 2U, 1U, vector, 0U};
            append(result, packed("Tint"));
            const Words sampler_row{size(result), 3U, 1U, sampler, 0U};
            append(result, packed("BaseSampler"));
            for (std::size_t i = 0U; i < 5U; ++i) { result[7U + i] = tint_row[i]; result[12U + i] = sampler_row[i]; }
        }
        result[1] = size(result);
        append(result, packed(compiler));
        result[6] = size(result);
        append(result, packed(target));
        result.insert(result.begin(), 0x42415443U); // CTAB
        return result;
    }
    [[nodiscard]] Words vertex_program() const {
        Words result{0xfffe0101U};
        add_comment(result, table(0xfffe0101U, "vs_1_1", false));
        append(result, {31U, 0x80000000U, 0x900f0000U, 1U, 0xc00f0000U, 0x90e40000U, 0x0000ffffU});
        return result;
    }
    [[nodiscard]] Words pixel_program() const {
        Words result{0xffff0200U};
        add_comment(result, table(0xffff0200U, "ps_2_0", true));
        if (!comment.empty()) add_comment(result, packed(comment));
        append(result, {0x05000051U, 0xa00f0001U, word(literal), 0U, 0U, word(1.0F), // the literal
                        0x0200001fU, 0x80000000U, 0xb0030000U, 0x0200001fU, 0x90000000U, 0xa00f0800U,
                        0x03000042U, 0x800f0000U, 0xb0e40000U, 0xa0e40800U, // read the texture
                        0x03000005U, 0x800f0000U, 0x80e40000U, 0xa0e40000U, 0x03000005U, 0x800f0000U, 0x80e40000U, 0xa0e40001U,
                        0x02000001U, 0x800f0800U, 0x80e40000U, 0x0000ffffU});
        return result;
    }
};

} // namespace eawr::testing
