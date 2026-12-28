#include "eawr/assets/effect_version.hpp"

#include "eawr/core/sha256.hpp"
#include "eawr/core/text.hpp"

#include <algorithm>
#include <array>
#include <map>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

namespace eawr::assets {
namespace {

// A change of this byte stream changes every fingerprint: then the domains, the tool and the table change with it.
constexpr std::string_view content_domain = "eawr-effect-version/2", filter_domain = "eawr-effect-filter/1",
    source_domain = "eawr-effect-source/1";
constexpr std::uint32_t expression_registers_tag = 0x49535250U; // PRSI
// Parameters no program reads: the engine asks the file for them by name, for example the layout of a skinned mesh's vertices.
constexpr std::string_view engine_notes = "_ALAMO_";
// A technique with one of these notes is not drawn on every computer.
constexpr std::array<std::string_view, 3> card_notes{"VENDOR_FILTER_0", "WaterLOD", "SWVP"};
constexpr std::size_t max_description = 4U * max_effect_file; // passes can name one program again and again
enum class Tag : std::uint32_t { null, number, reference, program, expression };

struct Unknown final {}; // something the fingerprint has no words for

void need(const bool condition) {
    if (!condition) throw Unknown{};
}

class Stream final {
public:
    explicit Stream(const std::string_view domain) { text(domain); }
    void word(const std::uint32_t value) {
        need(data_.size() <= max_description);
        for (unsigned shift = 0U; shift < 32U; shift += 8U) data_.push_back(static_cast<std::uint8_t>(value >> shift));
    }
    void count(const std::size_t value) { word(static_cast<std::uint32_t>(value)); }
    void tag(const Tag value) { word(static_cast<std::uint32_t>(value)); }
    void blob(const std::span<const std::byte> bytes) {
        count(bytes.size());
        need(bytes.size() <= max_description);
        for (const std::byte byte : bytes) data_.push_back(std::to_integer<std::uint8_t>(byte));
    }
    void text(const std::string_view value) { blob(std::as_bytes(std::span(value.data(), value.size()))); }
    void text_without_returns(const std::span<const std::byte> bytes) {
        constexpr std::byte carriage_return{'\r'};
        count(bytes.size() - static_cast<std::size_t>(std::count(bytes.begin(), bytes.end(), carriage_return)));
        for (const std::byte byte : bytes) if (byte != carriage_return) data_.push_back(std::to_integer<std::uint8_t>(byte));
    }
    [[nodiscard]] std::uint64_t digest() const {
        const auto full = core::sha256(data_);
        std::uint64_t result = 0U;
        for (std::size_t i = 0U; i < 8U; ++i) result = (result << 8U) | full[i];
        return result;
    }

private:
    std::vector<std::uint8_t> data_;
};

[[nodiscard]] bool is_filter(const std::uint32_t state) noexcept {
    return (state >= 169U && state <= 172U) || state == 174U; // mag, min and mip filter, level bias, anisotropy
}

class Describer final {
public:
    Describer(const EffectView& effect, const EffectTechnique& technique) : effect_(effect) {
        content_.text(technique.name);
        notes(technique.annotations);
        content_.count(technique.passes.size());
        for (std::size_t i = 0U; i < technique.passes.size(); ++i) {
            notes(technique.passes[i].annotations);
            states(technique.passes[i].states, i);
        }
        parameters();
        std::vector<std::size_t> engine;
        for (const EffectParameter& parameter : effect.parameters)
            if (core::iequals(std::string_view(type(value(parameter.value)).name).substr(0U, engine_notes.size()), engine_notes))
                engine.push_back(parameter.value);
        notes(engine);
    }
    [[nodiscard]] EffectVersion version() { return {content_.digest(), filter_.digest(), std::move(anisotropic_)}; }

private:
    [[nodiscard]] const EffectValue& value(const std::size_t index) const { return effect_.values.at(index); }
    [[nodiscard]] const EffectType& type(const EffectValue& item) const { return effect_.types.at(item.type); }

    static void shape(Stream& out, const EffectType& item) {
        out.word(static_cast<std::uint32_t>(item.kind));
        out.word(static_cast<std::uint32_t>(item.value_class));
        out.word(item.array_count);
        out.word(item.rows);
        out.word(item.columns);
    }
    [[nodiscard]] std::span<const std::byte> number(const EffectValue& item) const {
        need(type(item).value_class <= EffectValueCategory::row_matrix && !item.initializer);
        return item.bytes;
    }
    void notes(const std::vector<std::size_t>& annotations) {
        std::vector<std::size_t> sorted = annotations;
        std::stable_sort(sorted.begin(), sorted.end(),
            [this](const std::size_t a, const std::size_t b) { return type(value(a)).name < type(value(b)).name; });
        content_.count(sorted.size());
        for (const std::size_t index : sorted) {
            const EffectValue& note = value(index);
            const EffectType& kind = type(note);
            content_.text(kind.name);
            content_.word(static_cast<std::uint32_t>(kind.kind));
            if (kind.value_class <= EffectValueCategory::row_matrix) { content_.blob(number(note)); continue; }
            need(kind.kind == EffectValueKind::text && kind.array_count == 0U && note.object_slots.size() == 1U);
            content_.blob(effect_.objects.at(note.object_slots.front()).bytes);
        }
    }
    // One place's states: a pass, or one element of a sampler.
    void states(const std::vector<std::size_t>& indices, const std::size_t place) {
        // A sampler element has one texture. A pass can bind several, each at its own stage.
        std::map<std::uint32_t, std::string_view> textures;
        for (const bool filters : {false, true}) {
            std::vector<const EffectState*> kept;
            for (const std::size_t index : indices)
                if (is_filter(effect_.states.at(index).identifier) == filters) kept.push_back(&effect_.states[index]);
            const auto key = [](const EffectState* state) { return std::pair(state->identifier, state->selector); };
            std::sort(kept.begin(), kept.end(), [&key](const EffectState* a, const EffectState* b) { return key(a) < key(b); });
            need(std::adjacent_find(kept.begin(), kept.end(),
                [&key](const EffectState* a, const EffectState* b) { return key(a) == key(b); }) == kept.end());
            Stream& out = filters ? filter_ : content_;
            if (filters) out.count(place);
            out.count(kept.size());
            for (const EffectState* state : kept) {
                out.word(state->identifier);
                out.word(state->selector);
                assignment(*state, out);
                if (state->identifier == 164U) { // texture parameter, before the filter states
                    if (const auto& init = value(state->value).initializer)
                        if (const auto& parameter = effect_.initializers.at(*init).parameter)
                            textures[state->selector] = type(value(effect_.parameters.at(*parameter).value)).name;
                } else if (state->identifier == 170U) { // minification, as in MT-07 and MT-09
                    const auto& item = value(state->value);
                    constexpr std::array<std::byte, 4> anisotropic{std::byte{3}};
                    const auto texture = textures.find(state->selector);
                    if (!item.initializer && std::ranges::equal(item.bytes, anisotropic) && texture != textures.end()
                        && std::find(anisotropic_.begin(), anisotropic_.end(), texture->second) == anisotropic_.end())
                        anisotropic_.emplace_back(texture->second);
                }
            }
        }
    }
    void assignment(const EffectState& state, Stream& out) {
        if (state.shader) {
            if (state.shader->kind == EffectShaderAssignmentKind::null_shader) { out.tag(Tag::null); return; }
            need(state.shader->kind == EffectShaderAssignmentKind::program && state.shader->descriptor.has_value());
            out.tag(Tag::program);
            program(effect_.programs.at(*state.shader->descriptor));
            return;
        }
        const EffectValue& item = value(state.value);
        if (!item.initializer) {
            out.tag(Tag::number);
            shape(out, type(item));
            out.blob(number(item));
            return;
        }
        const EffectInitializer& initializer = effect_.initializers.at(*item.initializer);
        if (initializer.parameter) {
            out.tag(Tag::reference);
            out.text(read(*initializer.parameter));
            return;
        }
        need(initializer.expression.has_value() && &out == &content_);
        out.tag(Tag::expression);
        expression(effect_.expressions.at(*initializer.expression));
    }
    std::string_view read(const std::size_t parameter) {
        const std::string_view name = type(value(effect_.parameters.at(parameter).value)).name;
        if (read_.emplace(name, parameter).second) waiting_.push_back(parameter);
        return name;
    }
    void constants(const std::vector<EffectConstant>& rows, const std::vector<EffectConstantType>& types) {
        std::vector<const EffectConstant*> sorted;
        for (const EffectConstant& row : rows) sorted.push_back(&row);
        std::sort(sorted.begin(), sorted.end(), [](const EffectConstant* a, const EffectConstant* b) {
            return std::tie(a->register_set, a->register_index, a->register_count, a->name)
                < std::tie(b->register_set, b->register_index, b->register_count, b->name);
        });
        content_.count(sorted.size());
        for (const EffectConstant* row : sorted) {
            const EffectConstantType& kind = types.at(row->type);
            need(kind.members.empty() && kind.value_class != 5U);
            content_.word(static_cast<std::uint32_t>(row->register_set));
            content_.word(row->register_index);
            content_.word(row->register_count);
            for (const std::uint16_t part : {kind.value_class, kind.kind, kind.rows, kind.columns, kind.elements}) content_.word(part);
            content_.text(row->name);
            // A register no parameter fills keeps the value the compiler stored for it.
            if (row->parameter) { static_cast<void>(read(*row->parameter)); content_.blob({}); }
            else content_.blob(row->defaults);
        }
    }
    void expression(const EffectExpression& item) {
        std::array<std::span<const std::byte>, 3> parts; // literals, operations, output registers
        for (const EffectProgramComment& section : item.sections) {
            if (section.kind == EffectCommentKind::constant_table) continue;
            const std::size_t part = section.kind == EffectCommentKind::literal_table ? 0U
                : section.kind == EffectCommentKind::expression_code ? 1U : 2U;
            need((part != 2U || section.tag == expression_registers_tag) && parts[part].empty());
            parts[part] = section.bytes;
        }
        need(!parts[1].empty());
        content_.word(item.version);
        for (const auto& part : parts) content_.blob(part);
        constants(item.inputs, item.constant_types);
    }
    // The instructions with their literal constants; comments are left out. The reader has already checked the framing.
    void program(const EffectProgram& item) {
        constexpr std::uint32_t end = 0x0000ffffU, comment = 0xfffeU, define_float = 81U;
        const auto word = [&item](const std::size_t at) {
            std::uint32_t result = 0U;
            for (std::size_t i = 0U; i < 4U; ++i) result |= std::to_integer<std::uint32_t>(item.bytes[at * 4U + i]) << (8U * i);
            return result;
        };
        const std::size_t size = item.bytes.size() / 4U;
        std::vector<std::byte> kept(item.bytes.begin(), item.bytes.begin() + 4);
        std::size_t at = 1U;
        while (at < size && word(at) != end) {
            const std::uint32_t token = word(at), opcode = token & 0xffffU;
            if (opcode == comment) { at += 1U + ((token >> 16U) & 0x7fffU); continue; }
            std::size_t operands = 0U;
            if (opcode == define_float) operands = 5U;
            else if (item.major >= 2U) operands = (token >> 24U) & 15U;
            else while (at + 1U + operands < size && (word(at + 1U + operands) >> 31U) != 0U) ++operands;
            need(at + 1U + operands <= size);
            const auto words = item.bytes.subspan(at * 4U, (1U + operands) * 4U);
            kept.insert(kept.end(), words.begin(), words.end());
            at += 1U + operands;
        }
        need(at < size && item.preshaders.size() <= 1U);
        content_.blob(kept);
        constants(item.constants, item.constant_types);
        content_.count(item.preshaders.size());
        if (!item.preshaders.empty()) expression(item.preshaders.front());
    }
    // Every parameter the passes, the programs and the samplers read.
    void parameters() {
        for (std::size_t next = 0U; next < waiting_.size(); ++next) // grows meanwhile: a sampler names the texture it reads
            for (const EffectSamplerElement& element : value(effect_.parameters.at(waiting_[next]).value).sampler_elements)
                for (const std::size_t index : element.states)
                    if (const auto& initializer = value(effect_.states.at(index).value).initializer)
                        if (const auto& named = effect_.initializers.at(*initializer).parameter) static_cast<void>(read(*named));
        content_.count(read_.size());
        filter_.count(read_.size());
        for (const auto& [name, parameter] : read_) {
            const EffectValue& item = value(effect_.parameters[parameter].value);
            const EffectType& kind = type(item);
            content_.text(name);
            content_.text(kind.semantic);
            shape(content_, kind);
            if (kind.value_class <= EffectValueCategory::row_matrix) {
                content_.blob(number(item));
            } else if (kind.kind >= EffectValueKind::sampler && kind.kind <= EffectValueKind::sampler_cube) {
                filter_.text(name);
                content_.count(item.sampler_elements.size());
                for (std::size_t i = 0U; i < item.sampler_elements.size(); ++i) states(item.sampler_elements[i].states, i);
            } else {
                need(kind.value_class == EffectValueCategory::object && kind.kind >= EffectValueKind::texture
                    && kind.kind <= EffectValueKind::texture_cube && kind.array_count == 0U && item.object_slots.size() == 1U);
                const EffectObject& object = effect_.objects.at(item.object_slots.front());
                need(!object.program && !object.expression && object.resolved_object.value_or(item.object_slots.front()) == item.object_slots.front());
                const auto end = std::find(object.bytes.begin(), object.bytes.end(), std::byte{});
                content_.blob({object.bytes.begin(), end}); // the picture a material gets that names none
            }
        }
    }

    const EffectView& effect_;
    std::vector<std::string> anisotropic_;
    std::map<std::string_view, std::size_t> read_; // name -> parameter
    std::vector<std::size_t> waiting_;             // the same parameters in the order they were found
    Stream content_{content_domain}, filter_{filter_domain};
};

} // namespace

std::optional<EffectVersion> effect_version(const EffectView& effect) {
    const auto drawn = std::find_if(effect.techniques.begin(), effect.techniques.end(),
        [](const EffectTechnique& technique) { return technique.name != "max_viewport"; });
    if (drawn == effect.techniques.end()) return std::nullopt;
    const auto depends = [&effect](const std::size_t note) {
        return note >= effect.values.size() || effect.values[note].type >= effect.types.size()
            || std::find(card_notes.begin(), card_notes.end(), effect.types[effect.values[note].type].name) != card_notes.end();
    };
    if (std::any_of(drawn->annotations.begin(), drawn->annotations.end(), depends)) return std::nullopt;
    try {
        return Describer(effect, *drawn).version();
    } catch (const Unknown&) {
        return std::nullopt;
    }
}

std::optional<EffectVersion> effect_version(const std::span<const std::byte> file) {
    if (file.size() > max_effect_file) return std::nullopt;
    const auto effect = read_compiled_effect(file);
    return effect ? effect_version(effect.value()) : std::nullopt;
}

std::optional<EffectVersion> effect_source_version(const std::span<const std::byte> text) {
    if (text.size() > max_effect_file) return std::nullopt;
    Stream stream(source_domain);
    stream.text_without_returns(text);
    return EffectVersion{stream.digest(), 0U};
}

bool prepares_models(const EffectView& effect) noexcept {
    return std::any_of(effect.parameters.begin(), effect.parameters.end(), [&effect](const EffectParameter& parameter) {
        return parameter.value < effect.values.size() && effect.values[parameter.value].type < effect.types.size()
            && core::iequals(effect.types[effect.values[parameter.value].type].name, "_ALAMO_VERTEX_PROC");
    });
}

std::string to_hex(const std::uint64_t fingerprint) {
    constexpr std::string_view digits = "0123456789abcdef";
    std::string result(16U, '0');
    for (std::size_t i = 0U; i < result.size(); ++i) result[i] = digits[(fingerprint >> (60U - 4U * i)) & 15U];
    return result;
}

} // namespace eawr::assets
