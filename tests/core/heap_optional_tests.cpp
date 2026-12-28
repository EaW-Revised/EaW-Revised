// eawr::core::HeapOptional against the std::optional behaviour its callers rely on (#8772 review nits, #8813):
// copy and move semantics, self-assign, assign onto engaged and empty targets, value() on empty, reset, and the
// nothrow-move guarantee vector reallocation depends on.

#include "eawr/core/heap_optional.hpp"

#include <iostream>
#include <optional>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

namespace {

using eawr::core::HeapOptional;
using Opt = HeapOptional<std::string>;

static_assert(std::is_nothrow_move_constructible_v<Opt>, "vector reallocation moves, it must not copy");
static_assert(std::is_nothrow_move_assignable_v<Opt>);
static_assert(sizeof(Opt) == sizeof(void*), "an empty slot costs one pointer");

int failures = 0;

void expect(const bool condition, const std::string& message) {
    if (condition) return;
    ++failures;
    std::cerr << "FAIL: " << message << '\n';
}

} // namespace

int main() {
    {
        Opt empty;
        expect(!empty && !empty.has_value(), "default is empty");
        bool threw = false;
        try { (void)empty.value(); } catch (const std::bad_optional_access&) { threw = true; }
        expect(threw, "value() on empty throws bad_optional_access");
        const Opt& cempty = empty;
        threw = false;
        try { (void)cempty.value(); } catch (const std::bad_optional_access&) { threw = true; }
        expect(threw, "const value() on empty throws bad_optional_access");
    }
    {
        Opt a{std::string("one")};
        Opt& alias = a;
        a = static_cast<const Opt&>(alias); // self copy-assign keeps the value
        expect(a && *a == "one", "self copy-assign keeps the value");
        a = std::move(alias); // self move-assign must not crash; value is unspecified-but-valid
        a = std::string("again");
        expect(a && *a == "again", "usable after self move-assign");
    }
    {
        Opt source{std::string("src")};
        Opt engaged{std::string("dst")};
        const std::string* before = &*engaged;
        engaged = source;
        expect(engaged && *engaged == "src" && &*engaged == before, "copy-assign onto engaged assigns in place");
        expect(source && *source == "src" && &*source != &*engaged, "copy-assign leaves the source and does not share");
        Opt target;
        target = source;
        expect(target && *target == "src" && &*target != &*source, "copy-assign onto empty allocates its own block");
        Opt none;
        engaged = none;
        expect(!engaged, "copy-assign of an empty source empties an engaged target");
        Opt other_empty;
        other_empty = none;
        expect(!other_empty, "empty onto empty stays empty");
    }
    {
        Opt source{std::string("moved")};
        Opt target{std::string("old")};
        target = std::move(source);
        expect(target && *target == "moved", "move-assign takes the value");
        expect(!source, "a moved-from HeapOptional is empty");
        Opt constructed{std::move(target)};
        expect(constructed && *constructed == "moved" && !target, "move-construct takes the value and empties the source");
    }
    {
        Opt a{std::string("x")};
        a.reset();
        expect(!a, "reset empties");
        a = std::nullopt;
        expect(!a, "assigning nullopt on empty stays empty");
        a.emplace("built");
        expect(a && *a == "built", "emplace builds a value");
        a.emplace(*a + "!"); // argument aliases the old value: must be built before the old block is released
        expect(a && *a == "built!", "emplace with an argument aliasing the old value");
        a.emplace(3, 'z');
        expect(a && *a == "zzz", "emplace on an engaged slot replaces the value");
        a = std::nullopt;
        expect(!a, "assigning nullopt empties");
        a = std::string("v");
        expect(a && *a == "v", "assigning a value engages");
        const std::optional<std::string> from_opt{"opt"};
        Opt b{from_opt};
        expect(b && *b == "opt", "constructing from an engaged optional");
        Opt c{std::optional<std::string>{}};
        expect(!c, "constructing from an empty optional stays empty");
    }
    {
        std::vector<Opt> values;
        for (int i = 0; i < 64; ++i) values.push_back(i % 2 == 0 ? Opt{std::to_string(i)} : Opt{});
        for (int i = 0; i < 64; ++i) {
            const bool ok = (i % 2 == 0) ? (values[static_cast<std::size_t>(i)] && *values[static_cast<std::size_t>(i)] == std::to_string(i))
                                         : !values[static_cast<std::size_t>(i)];
            expect(ok, "value survives vector reallocation: " + std::to_string(i));
        }
    }
    return failures == 0 ? 0 : 1;
}
