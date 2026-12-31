// Perceptual equations of the FoC tactical AI (#449, docs/behaviour/foc-tactical-ai.md
// "Perceptual equations"). Rule IDs PE-xx cite that note.

#include "ai_equations.hpp"

#include "eawr/core/ascii.hpp"
#include "eawr/core/gc_equation_profile.hpp"
#include "eawr/core/tick_profile.hpp"
#include "eawr/script/numeric/binary64.hpp"
#include "eawr/script/numeric/decimal.hpp"

#include <algorithm>
#include <array>
#include <limits>
#include <map>
#include <memory>
#include <mutex>

namespace eawr::script::foc::ai {
namespace {

namespace b64 = numeric::binary64;

core::Diagnostic parse_error(std::string message) {
    core::Diagnostic diagnostic;
    diagnostic.code = "EAWR-AI-0101";
    diagnostic.message = std::move(message);
    return diagnostic;
}

std::string upper(std::string_view text) {
    std::string out(text);
    for (char& character : out) {
        if (character >= 'a' && character <= 'z') character = static_cast<char>(character - ('a' - 'A'));
    }
    return out;
}

bool identifier_start(char character) {
    return core::ascii_alpha(static_cast<unsigned char>(character)) != 0 || character == '_';
}

bool identifier_part(char character) {
    return core::ascii_alnum(static_cast<unsigned char>(character)) != 0 || character == '_';
}

// Recursive descent over the PE-01 grammar; emits postfix nodes.
class Parser {
public:
    Parser(std::string_view text, Equation& out, const ConverterFunction& converters)
        : text_(text), out_(out), converters_(converters) {}

    core::Result<void> parse() {
        if (auto parsed = comparison(); !parsed) return parsed;
        skip();
        if (position_ != text_.size()) return fail("unexpected text");
        return core::Result<void>::success();
    }

private:
    core::Result<void> fail(std::string what) const {
        return core::Result<void>::failure(parse_error(
            out_.name + ": " + what + " at offset " + std::to_string(position_)));
    }

    void skip() {
        while (position_ < text_.size() && core::ascii_space(static_cast<unsigned char>(text_[position_])) != 0) ++position_;
    }

    bool accept(std::string_view token) {
        skip();
        if (text_.substr(position_, token.size()) != token) return false;
        position_ += token.size();
        return true;
    }

    void emit(Node::Kind kind) {
        Node node;
        node.kind = kind;
        out_.program.push_back(std::move(node));
    }

    // comparison := additive (op additive)*  (lowest precedence, left-associative)
    core::Result<void> comparison() {
        if (auto parsed = additive(); !parsed) return parsed;
        for (;;) {
            Node::Kind kind;
            if (accept("==")) kind = Node::Kind::equal;
            else if (accept("!=")) kind = Node::Kind::not_equal;
            else if (accept("<=")) kind = Node::Kind::less_equal;
            else if (accept(">=")) kind = Node::Kind::greater_equal;
            else if (accept("<")) kind = Node::Kind::less;
            else if (accept(">")) kind = Node::Kind::greater;
            else return core::Result<void>::success();
            if (auto parsed = additive(); !parsed) return parsed;
            emit(kind);
        }
    }

    core::Result<void> additive() {
        if (auto parsed = multiplicative(); !parsed) return parsed;
        for (;;) {
            Node::Kind kind;
            if (accept("+")) kind = Node::Kind::add;
            else if (accept("-")) kind = Node::Kind::subtract;
            else return core::Result<void>::success();
            if (auto parsed = multiplicative(); !parsed) return parsed;
            emit(kind);
        }
    }

    // * / and the random operator # share one level (PE-01).
    core::Result<void> multiplicative() {
        if (auto parsed = unary(); !parsed) return parsed;
        for (;;) {
            Node::Kind kind;
            if (accept("*")) kind = Node::Kind::multiply;
            else if (accept("/")) kind = Node::Kind::divide;
            else if (accept("#")) kind = Node::Kind::random;
            else return core::Result<void>::success();
            if (auto parsed = unary(); !parsed) return parsed;
            emit(kind);
        }
    }

    core::Result<void> unary() {
        if (accept("-")) {
            if (auto parsed = unary(); !parsed) return parsed;
            emit(Node::Kind::negate);
            return core::Result<void>::success();
        }
        return primary();
    }

    core::Result<void> primary() {
        skip();
        if (position_ >= text_.size()) return fail("expression expected");
        const char next = text_[position_];
        if (next == '(') {
            ++position_;
            if (auto parsed = comparison(); !parsed) return parsed;
            if (!accept(")")) return fail("')' expected");
            return core::Result<void>::success();
        }
        if (next == '"') {
            const std::size_t end = text_.find('"', position_ + 1);
            if (end == std::string_view::npos) return fail("unterminated string");
            Node node;
            node.kind = Node::Kind::text;
            node.text = upper(text_.substr(position_ + 1, end - position_ - 1));
            out_.program.push_back(std::move(node));
            position_ = end + 1;
            return core::Result<void>::success();
        }
        if (core::ascii_digit(static_cast<unsigned char>(next)) != 0 || next == '.') {
            const auto parsed = numeric::decimal::parse_prefix(text_.substr(position_));
            if (parsed.consumed == 0) return fail("number expected");
            Node node;
            node.kind = Node::Kind::constant;
            node.value = Real::from_repr(parsed.value);
            out_.program.push_back(std::move(node));
            position_ += parsed.consumed;
            return core::Result<void>::success();
        }
        if (!identifier_start(next)) return fail("unexpected character");
        std::vector<std::string> chain;
        chain.push_back(identifier());
        while (accept(".")) {
            skip();
            if (position_ >= text_.size() || !identifier_start(text_[position_])) return fail("token expected after '.'");
            chain.push_back(identifier());
        }
        if (chain.size() == 1) {
            skip();
            // clamp(value, low, high)
            if (position_ < text_.size() && text_[position_] == '(') {
                if (upper(chain.front()) != "CLAMP") return fail("unknown function " + chain.front());
                ++position_;
                for (int argument = 0; argument < 3; ++argument) {
                    if (argument > 0 && !accept(",")) return fail("',' expected");
                    if (auto parsed = comparison(); !parsed) return parsed;
                }
                if (!accept(")")) return fail("')' expected");
                emit(Node::Kind::clamp);
                return core::Result<void>::success();
            }
            // Converter[Value | Value]
            if (position_ < text_.size() && text_[position_] == '[') {
                const std::size_t end = text_.find(']', position_);
                if (end == std::string_view::npos) return fail("']' expected");
                const std::string_view value = text_.substr(position_ + 1, end - position_ - 1);
                auto converted = converters_ ? converters_(chain.front(), value) : std::nullopt;
                // PE-38: a hardpoint type name the converter lacks reads 0 with a load warning. A mod's data fault never
                // refuses the file (the release game's behaviour is unverified).
                if (!converted && converters_ && upper(chain.front()) == "HARDPOINTTYPE") {
                    const auto first = value.find_first_not_of(" \t\r\n");
                    const auto last = value.find_last_not_of(" \t\r\n");
                    out_.unknown_hard_point_types.emplace_back(
                        first == std::string_view::npos ? std::string_view{} : value.substr(first, last - first + 1));
                    converted = Real{};
                }
                if (!converted) return fail("converter " + chain.front() + " does not know [" + std::string(value) + "]");
                Node node;
                node.kind = Node::Kind::constant;
                node.value = *converted;
                out_.program.push_back(std::move(node));
                position_ = end + 1;
                return core::Result<void>::success();
            }
        }
        Lookup lookup;
        for (const auto& token : chain) lookup.tokens.push_back(upper(token));
        // {Parameter_X = expression, ...}: the values are computed first and bound in order.
        if (accept("{")) {
            for (bool first = true;; first = false) {
                if (accept("}")) break;
                if (!first && !accept(",")) return fail("',' or '}' expected");
                skip();
                if (position_ >= text_.size() || !identifier_start(text_[position_])) return fail("parameter expected");
                lookup.parameters.push_back(upper(identifier()));
                if (!accept("=")) return fail("'=' expected");
                if (auto parsed = comparison(); !parsed) return parsed;
            }
        }
        Node node;
        node.kind = Node::Kind::lookup;
        node.lookup = out_.lookups.size();
        out_.lookups.push_back(std::move(lookup));
        out_.program.push_back(std::move(node));
        return core::Result<void>::success();
    }

    std::string identifier() {
        const std::size_t begin = position_;
        while (position_ < text_.size() && identifier_part(text_[position_])) ++position_;
        return std::string(text_.substr(begin, position_ - begin));
    }

    std::string_view text_;
    Equation& out_;
    const ConverterFunction& converters_;
    std::size_t position_{};
};

bool pop(std::vector<Real>& stack, Real& out) {
    if (stack.empty()) return false;
    out = stack.back();
    stack.pop_back();
    return true;
}

} // namespace

Real to_single(Real value) noexcept { return numeric::round_to_single(value); }

Real real(std::int64_t value) noexcept { return Real(value); }

std::uint32_t binary32_bits(Real value) noexcept {
    const std::uint64_t bits = to_single(value).repr;
    const auto sign = static_cast<std::uint32_t>(bits >> 63U) << 31U;
    const std::int32_t field = b64::exponent_of(bits);
    const std::uint64_t fraction = b64::fraction_of(bits);
    if (field == 0) return sign; // to_single leaves no binary64 subnormal, only zero
    if (field == 0x7ff) {
        auto payload = static_cast<std::uint32_t>(fraction >> 29U);
        if (fraction != 0 && payload == 0) payload = 1U; // a NaN stays a NaN
        return sign | (0xffU << 23U) | payload;
    }
    const std::int32_t exponent = field - 1023;
    if (exponent >= -126) return sign | (static_cast<std::uint32_t>(exponent + 127) << 23U) | static_cast<std::uint32_t>(fraction >> 29U);
    // A binary32 subnormal: the significand with its hidden bit, shifted to 2^-149 units.
    const auto shift = static_cast<std::uint32_t>(29 + (-126 - exponent));
    return sign | static_cast<std::uint32_t>((fraction | b64::hidden_bit) >> shift);
}

Real binary32_value(std::uint32_t bits) noexcept {
    const std::uint64_t sign = std::uint64_t{bits >> 31U} << 63U;
    const std::uint32_t field = (bits >> 23U) & 0xffU;
    const std::uint32_t fraction = bits & 0x7fffffU;
    if (field == 0xffU) return Real::from_repr(sign | (std::uint64_t{0x7ff} << 52U) | (std::uint64_t{fraction} << 29U));
    if (field != 0) {
        return Real::from_repr(sign | (static_cast<std::uint64_t>(field - 127 + 1023) << 52U) | (std::uint64_t{fraction} << 29U));
    }
    if (fraction == 0) return Real::from_repr(sign);
    // A subnormal: fraction x 2^-149, normalised around its highest set bit.
    std::uint32_t top = 22;
    while ((fraction >> top) == 0) --top;
    const std::uint64_t significand = (std::uint64_t{fraction} << (52U - top)) & (b64::hidden_bit - 1U);
    return Real::from_repr(sign | (static_cast<std::uint64_t>(static_cast<std::int32_t>(top) - 149 + 1023) << 52U) | significand);
}

std::optional<Real> parse_real(std::string_view text) noexcept {
    const auto parsed = numeric::decimal::parse_lua_number(text);
    if (!parsed) return std::nullopt;
    return Real::from_repr(*parsed);
}

Real square_root(Real value) noexcept { return Real::from_repr(b64::square_root(value.repr)); }

std::int64_t truncate(Real value) noexcept { return b64::to_int64_truncate(value.repr); }

std::uint32_t crc32(std::string_view text) noexcept {
    std::uint32_t crc = 0xffffffffU;
    for (const unsigned char byte : text) {
        crc ^= byte;
        for (unsigned bit = 0; bit < 8; ++bit) crc = (crc >> 1U) ^ ((crc & 1U) != 0 ? 0xedb88320U : 0U);
    }
    return ~crc;
}

std::uint32_t AiRandom::next() noexcept {
    seed_ = seed_ * 0x41c64e6dU + 0xbdfU;
    return (seed_ >> 10U) & 0x7fffU;
}

std::int32_t AiRandom::range(std::int32_t low, std::int32_t high) noexcept {
    if (high < low) std::swap(low, high);
    if (low == high) return low;
    std::uint32_t span = static_cast<std::uint32_t>(high - low);
    if (span == 0) span = 0x7ffe;
    std::uint32_t bit = 0x4000;
    while ((span & bit) == 0 && bit != 0) bit >>= 1U;
    std::uint32_t value = 0;
    do {
        value = next() & (bit * 2U - 1U);
    } while (static_cast<std::int32_t>(span) < static_cast<std::int32_t>(value));
    return static_cast<std::int32_t>(value) + low;
}

Real AiRandom::uniform(Real low, Real high) noexcept {
    if (high < low) std::swap(low, high);
    const Real fraction = to_single(real(next()) / real(32767));
    return to_single(low + to_single(fraction * to_single(high - low)));
}

namespace {
// The original's hash tables (PL-01, and GS-02 for goal function sets): 8 buckets, eight times as many (twice from 512)
// before the entries would outnumber them; an entry whose bucket is empty goes to the end of the list, any other joins
// its bucket, which stays in ascending key order. Entries come in insertion order; the result is the walk order.
template <class Hash, class Less>
std::vector<std::size_t> hash_table_order(const std::vector<std::size_t>& inserted, Hash hash, Less less) {
    std::vector<std::size_t> walk;
    std::uint64_t buckets = 8;
    const auto place = [&](std::vector<std::size_t>& list, std::size_t entry) {
        const auto bucket = hash(entry) & (buckets - 1);
        const auto in_bucket = [&](std::size_t other) { return (hash(other) & (buckets - 1)) == bucket; };
        auto at = std::find_if(list.begin(), list.end(), in_bucket);
        while (at != list.end() && in_bucket(*at) && less(*at, entry)) ++at;
        list.insert(at, entry);
    };
    for (const auto entry : inserted) {
        if (walk.size() + 1 > buckets) {
            buckets = buckets < 512 ? buckets * 8 : buckets * 2;
            std::vector<std::size_t> regrouped;
            for (const auto kept : walk) place(regrouped, kept);
            walk = std::move(regrouped);
        }
        place(walk, entry);
    }
    return walk;
}
// A string key's place: FNV-1a (64-bit) of it, then one Park-Miller step over the low 31 bits (GS-02).
std::uint64_t string_key_hash(std::string_view key) noexcept {
    std::uint64_t hashed = 0xcbf29ce484222325ULL;
    for (const char character : key) hashed = (hashed ^ static_cast<unsigned char>(character)) * 0x100000001b3ULL;
    const auto value = static_cast<std::int64_t>(hashed & 0x7fffffffULL);
    auto mixed = 16807 * (value % 127773) - 2836 * (value / 127773);
    if (mixed < 0) mixed += 0x7fffffff;
    return static_cast<std::uint64_t>(mixed);
}
} // namespace

// PL-01: the definitions are kept by upper-case name in the definition manager's table (inserted in load order); the
// planning system inserts each, in that table's order, into its usable-plan table keyed by the name's CRC-32 (place:
// the CRC xor 0xDEADBEEF; ascending CRC within a bucket), and the draw walks that table.
std::vector<std::size_t> plan_walk_order(const std::vector<std::string>& names) {
    std::vector<std::size_t> loaded(names.size());
    for (std::size_t index = 0; index < loaded.size(); ++index) loaded[index] = index;
    std::vector<std::uint64_t> by_name(names.size());
    std::vector<std::uint32_t> crcs(names.size());
    for (std::size_t index = 0; index < names.size(); ++index) {
        by_name[index] = string_key_hash(names[index]);
        crcs[index] = crc32(names[index]);
    }
    const auto managed = hash_table_order(loaded, [&](std::size_t entry) { return by_name[entry]; },
        [&](std::size_t a, std::size_t b) { return names[a] < names[b]; });
    return hash_table_order(managed, [&](std::size_t entry) { return static_cast<std::uint64_t>(crcs[entry] ^ 0xdeadbeefU); },
        [&](std::size_t a, std::size_t b) { return crcs[a] < crcs[b]; });
}

std::vector<std::size_t> loaded_plan_walk(const std::vector<std::string>& registered, const std::vector<std::string>& loaded) {
    std::map<std::string_view, std::size_t> indices;
    for (std::size_t i = 0; i < loaded.size(); ++i) indices.emplace(loaded[i], i);
    std::vector<std::size_t> walk;
    walk.reserve(loaded.size());
    for (const auto index : plan_walk_order(registered)) {
        const auto found = indices.find(registered[index]);
        if (found != indices.end()) walk.push_back(found->second);
    }
    return walk;
}

// PL-01: the first entry whose running total reaches the draw (a draw of zero picks the first; none: the last).
std::size_t weighted_choice(const std::vector<Real>& cumulative, Real draw) noexcept {
    for (std::size_t index = 0; index < cumulative.size(); ++index) if (!(cumulative[index] < draw)) return index;
    return cumulative.empty() ? 0 : cumulative.size() - 1;
}

core::Result<Equation> parse_equation(std::string name, std::string_view body, const ConverterFunction& converters) {
    Equation equation;
    equation.name = std::move(name);
    Parser parser(body, equation, converters);
    if (auto parsed = parser.parse(); !parsed) return core::Result<Equation>::failure(parsed.error());
    for (auto& lookup : equation.lookups) lookup.compiled = compile_perception_token(lookup.tokens);
    return core::Result<Equation>::success(std::move(equation));
}

std::shared_ptr<const PerceptionToken> compile_perception_token(const std::vector<std::string>& tokens) {
    static std::mutex mutex;
    static std::map<std::vector<std::string>, std::weak_ptr<const PerceptionToken>> compiled;
    static std::uint64_t next{};
    static std::uint64_t last_pruned{};
    const std::scoped_lock lock(mutex);
    // Expired load/reconstruction definitions are derived metadata. Bound
    // their residue across repeated campaign loads and refused archives.
    if (next - last_pruned >= 256) {
        std::erase_if(compiled, [](const auto& entry) { return entry.second.expired(); });
        last_pruned = next;
    }
    auto& entry = compiled[tokens];
    if (auto value = entry.lock()) return value;
    if (next == std::numeric_limits<std::uint64_t>::max()) std::terminate();
    auto value = std::make_shared<PerceptionToken>();
    value->id = ++next; value->tokens = tokens;
    if (!tokens.empty()) {
        const auto& root = tokens.front();
        if (root == "GAME") value->root = PerceptionToken::Root::game;
        else if (root == "VARIABLE_SELF") value->root = PerceptionToken::Root::self;
        else if (root == "VARIABLE_ENEMY") value->root = PerceptionToken::Root::enemy;
        else if (root == "VARIABLE_HUMAN") value->root = PerceptionToken::Root::human;
        else if (root == "VARIABLE_TARGET") value->root = PerceptionToken::Root::target;
    }
    for (std::size_t i = 1; i < tokens.size(); ++i) {
        if (i != 1) value->chain += '.';
        value->chain += tokens[i];
    }
    entry = value;
    return value;
}

core::Result<EquationSet> EquationSet::parse(
    const std::vector<std::pair<std::string, std::string>>& files, const ConverterFunction& converters,
    std::vector<std::string>* rejected) {
    return parse_new(files, converters, nullptr, rejected);
}

core::Result<void> EquationSet::append(
    const std::vector<std::pair<std::string, std::string>>& files, const ConverterFunction& converters,
    std::vector<std::string>* rejected) {
    std::vector<std::string> lines;
    auto added = parse_new(files, converters, this, rejected ? &lines : nullptr);
    if (!added) return core::Result<void>::failure(added.error());
    if (rejected) rejected->insert(rejected->end(), lines.begin(), lines.end());
    equations_.merge(added.value().equations_);
    warnings_.insert(warnings_.end(), added.value().warnings_.begin(), added.value().warnings_.end());
    return core::Result<void>::success();
}

core::Result<EquationSet> EquationSet::parse_new(
    const std::vector<std::pair<std::string, std::string>>& files, const ConverterFunction& converters, const EquationSet* prior,
    std::vector<std::string>* rejected) {
    EquationSet set;
    for (const auto& [path, raw] : files) {
        // Comments and the declaration go; each child element of the root is one equation.
        std::string text;
        text.reserve(raw.size());
        for (std::size_t index = 0; index < raw.size();) {
            if (raw.compare(index, 4, "<!--") == 0) {
                const std::size_t end = raw.find("-->", index + 4);
                index = end == std::string::npos ? raw.size() : end + 3;
                continue;
            }
            if (raw.compare(index, 2, "<?") == 0) {
                const std::size_t end = raw.find("?>", index + 2);
                index = end == std::string::npos ? raw.size() : end + 2;
                continue;
            }
            text.push_back(raw[index++]);
        }
        std::size_t cursor = text.find('<');
        if (cursor == std::string::npos) continue;
        const std::size_t root_end = text.find('>', cursor);
        if (root_end == std::string::npos) return core::Result<EquationSet>::failure(parse_error(path + ": no root element"));
        cursor = root_end + 1;
        for (;;) {
            const std::size_t open = text.find('<', cursor);
            if (open == std::string::npos || (open + 1 < text.size() && text[open + 1] == '/')) break;
            const std::size_t close = text.find('>', open);
            if (close == std::string::npos) break;
            const std::string key = text.substr(open + 1, close - open - 1);
            const std::string end_tag = "</" + key + ">";
            const std::size_t end = text.find(end_tag, close + 1);
            if (end == std::string::npos) return core::Result<EquationSet>::failure(parse_error(path + ": " + key + " is not closed"));
            const std::string upper_key = upper(key);
            if (!set.equations_.contains(upper_key) && (!prior || !prior->equations_.contains(upper_key))) {
                auto equation = parse_equation(key, std::string_view(text).substr(close + 1, end - close - 1), converters);
                if (!equation) {
                    if (!rejected) return core::Result<EquationSet>::failure(equation.error());
                    // RGC-46: it is not registered, so a later file may still define the name.
                    rejected->push_back(path + ": equation " + equation.error().message);
                    cursor = end + end_tag.size();
                    continue;
                }
                for (const auto& name : equation.value().unknown_hard_point_types) {
                    std::string warning = path + ": unknown HardPointType[" + name + "] reads 0";
                    if (std::find(set.warnings_.begin(), set.warnings_.end(), warning) == set.warnings_.end())
                        set.warnings_.push_back(std::move(warning));
                }
                set.equations_.emplace(upper_key, std::move(equation).value());
            }
            cursor = end + end_tag.size();
        }
    }
    return core::Result<EquationSet>::success(std::move(set));
}

const Equation* EquationSet::find(std::string_view name) const {
    const auto found = equations_.find(upper(name));
    return found == equations_.end() ? nullptr : &found->second;
}
bool EquationSet::uses_lookup(const std::vector<std::string>& tokens) const {
    for (const auto& [name, equation] : equations_) {
        static_cast<void>(name);
        for (const auto& lookup : equation.lookups) if (lookup.tokens == tokens) return true;
    }
    return false;
}

namespace {

struct EvaluationScratch final {
    std::vector<Real> stack;
    std::vector<std::string> texts;
    std::size_t text_count{};
    std::vector<bool> is_text;
    std::vector<Binding> bindings;
    std::vector<Binding> spare_bindings;

    void reset() {
        stack.clear();
        text_count = 0;
        is_text.clear();
    }

    std::vector<Binding>& binding_buffer(const std::size_t count) {
        // Keep removed slots' owned strings when another lookup has fewer parameters.
        // Total live slots follow the largest parameter count, not the number of lookups.
        while (bindings.size() > count) {
            spare_bindings.push_back(std::move(bindings.back()));
            bindings.pop_back();
        }
        while (bindings.size() < count) {
            if (spare_bindings.empty()) bindings.emplace_back();
            else {
                bindings.push_back(std::move(spare_bindings.back()));
                spare_bindings.pop_back();
            }
        }
        return bindings;
    }
};

struct EvaluationScratchPool final {
    std::vector<std::unique_ptr<EvaluationScratch>> frames;
    std::size_t depth{};
};

// Resolver callbacks may recursively evaluate another equation. Each active call owns a
// stable frame; retained capacity is local to this thread and never caches lookup results.
// Literal values are copied at their original push point, including across resolver callbacks.
class EvaluationScratchLease final {
public:
    EvaluationScratchLease() : pool_(pool()), scratch_(acquire(pool_)) {}
    EvaluationScratchLease(const EvaluationScratchLease&) = delete;
    EvaluationScratchLease& operator=(const EvaluationScratchLease&) = delete;
    ~EvaluationScratchLease() {
        --pool_.depth;
    }
    [[nodiscard]] EvaluationScratch& get() noexcept { return scratch_; }

private:
    static EvaluationScratchPool& pool() {
        static thread_local EvaluationScratchPool value;
        return value;
    }
    static EvaluationScratch& acquire(EvaluationScratchPool& value) {
        if (value.frames.size() == value.depth)
            value.frames.push_back(std::make_unique<EvaluationScratch>());
        return *value.frames[value.depth++];
    }
    EvaluationScratchPool& pool_;
    EvaluationScratch& scratch_;
};

} // namespace

std::optional<Real> run(const Equation& equation, LookupResolver& resolver, AiRandom& random) {
    const gc_profile::EquationScope equation_profile(equation.name); // #8542, trace only
    EvaluationScratchLease lease;
    auto& scratch = lease.get();
    scratch.reset();
    auto& stack = scratch.stack;
    auto& texts = scratch.texts;
    // Parameter values may be strings; they ride on the stack as indices into `texts`.
    auto& is_text = scratch.is_text;
    const auto push = [&](Real value, bool text) {
        stack.push_back(value);
        is_text.push_back(text);
    };
    const auto pop_value = [&](Real& out) {
        if (!pop(stack, out)) return false;
        is_text.pop_back();
        return true;
    };
    for (const Node& node : equation.program) {
        using Kind = Node::Kind;
        switch (node.kind) {
        case Kind::constant: push(node.value, false); break;
        case Kind::text: {
            const auto index = scratch.text_count++;
            if (index == texts.size()) texts.push_back(node.text);
            else texts[index] = node.text;
            push(real(static_cast<std::int64_t>(index)), true);
            break;
        }
        case Kind::lookup: {
            const Lookup& lookup = equation.lookups[node.lookup];
            if (stack.size() < lookup.parameters.size()) return std::nullopt;
            auto& bindings = scratch.binding_buffer(lookup.parameters.size());
            for (std::size_t index = lookup.parameters.size(); index-- > 0;) {
                const bool text = is_text.back();
                Real value{};
                pop_value(value);
                bindings[index].parameter = lookup.parameters[index];
                if (text) bindings[index].value = texts[static_cast<std::size_t>(truncate(value))];
                else bindings[index].value = value;
            }
            // #8542: a lookup that runs another equation is that equation's own scope, not a query kind.
            std::optional<gc_profile::QueryScope> query_profile;
            if (gc_profile::enabled.load(std::memory_order_relaxed)
                && !(!lookup.tokens.empty() && lookup.tokens.front().starts_with("FUNCTION_"))) query_profile.emplace(lookup.tokens);
            const auto resolved = resolver.resolve(lookup, bindings);
            query_profile.reset();
            if (!resolved) return std::nullopt;
            push(*resolved, false);
            break;
        }
        case Kind::negate: {
            Real value{};
            if (!pop_value(value)) return std::nullopt;
            push(-value, false);
            break;
        }
        case Kind::clamp: {
            // PE-04: clamp(v, lo, hi) fails when hi < lo.
            Real high{}, low{}, value{};
            if (stack.size() < 3) return std::nullopt;
            pop_value(high);
            pop_value(low);
            if (high < low) return std::nullopt;
            pop_value(value);
            push(value < low ? low : (high < value ? high : value), false);
            break;
        }
        default: {
            Real right{}, left{};
            if (stack.size() < 2) return std::nullopt;
            pop_value(right);
            pop_value(left);
            Real result{};
            switch (node.kind) {
            case Kind::add: result = left + right; break;
            case Kind::subtract: result = left - right; break;
            case Kind::multiply: result = left * right; break;
            case Kind::divide:
                // PE-03: 0 / x is 0; x / 0 is 0 and fails the equation.
                if (left == real(0)) {
                    result = real(0);
                } else if (right == real(0)) {
                    return std::nullopt;
                } else {
                    result = left / right;
                }
                break;
            case Kind::random: {
                core::tick_profile::Scope scope("serial.goal.local-rng");
                result = random.uniform(to_single(left), to_single(right)); break;
            }
            case Kind::equal: result = real(left == right ? 1 : 0); break;
            case Kind::not_equal: result = real(left == right ? 0 : 1); break;
            case Kind::less: result = real(left < right ? 1 : 0); break;
            case Kind::less_equal: result = real(left <= right ? 1 : 0); break;
            case Kind::greater: result = real(right < left ? 1 : 0); break;
            case Kind::greater_equal: result = real(right <= left ? 1 : 0); break;
            default: return std::nullopt;
            }
            push(result, false);
            break;
        }
        }
    }
    if (stack.size() != 1) return std::nullopt;
    return stack.front();
}

} // namespace eawr::script::foc::ai
