#include "particle_merge.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <span>
#include <vector>

namespace {
using namespace eawr::presentation::godot_backend::detail;

void check(const bool condition, const char* message) {
    if (!condition) { std::cerr << message << '\n'; std::exit(EXIT_FAILURE); }
}

void streams_are_laid_end_to_end() {
    const std::array<std::uint32_t, 6> quad{0, 1, 2, 2, 1, 3};
    const std::array<std::uint32_t, 12> two_quads{0, 1, 2, 2, 1, 3, 4, 5, 6, 6, 5, 7};
    std::vector<std::uint32_t> topology;
    std::uint32_t offset = 0;
    append_rebased_indices(quad, offset, topology);
    offset += 4;
    append_rebased_indices(two_quads, offset, topology);
    offset += 8;
    append_rebased_indices(quad, offset, topology);
    check(topology.size() == 24, "every index is kept");
    check(topology[0] == 0 && topology[5] == 3, "the first stream keeps its indices");
    check(topology[6] == 4 && topology[11] == 7 && topology[17] == 11, "the second stream starts after four vertices");
    check(topology[18] == 12 && topology[23] == 15, "the third stream starts after twelve vertices");
    std::vector<std::uint32_t> empty;
    append_rebased_indices({}, 9, empty);
    check(empty.empty(), "an empty stream adds nothing");
}

void index_bytes_pad_with_degenerate_slots() {
    const std::array<std::uint32_t, 3> topology{1, 2, 70000};
    std::array<std::uint8_t, 16> wide{};
    wide.fill(0xff);
    write_index_bytes(topology, 4, 4, wide.data());
    std::uint32_t last{};
    std::memcpy(&last, wide.data() + 8, sizeof(last));
    check(last == 70000, "32-bit indices are stored whole");
    for (std::size_t byte = 12; byte < 16; ++byte) check(wide[byte] == 0, "the unused slot is zeroed");
    std::array<std::uint8_t, 10> narrow{};
    narrow.fill(0xff);
    write_index_bytes(std::span<const std::uint32_t>(topology).first(2), 2, 5, narrow.data());
    std::uint16_t second{};
    std::memcpy(&second, narrow.data() + 2, sizeof(second));
    check(second == 2, "16-bit indices are stored narrow");
    for (std::size_t byte = 4; byte < 10; ++byte) check(narrow[byte] == 0, "a shrunk stream leaves no stale index");
    std::array<std::uint8_t, 4> clipped{};
    write_index_bytes(topology, 2, 2, clipped.data());
    check(clipped[0] == 1 && clipped[2] == 2, "indices past the capacity are not written");
}

void packed_bytes_compare_exactly() {
    const std::array<std::uint8_t, 4> previous{1, 2, 3, 4};
    std::array<std::uint8_t, 4> current = previous;
    check(same_bytes(previous.data(), 4, current.data(), 4), "identical bytes are unchanged");
    current[3] = 5;
    check(!same_bytes(previous.data(), 4, current.data(), 4), "one differing byte is a change");
    check(!same_bytes(previous.data(), 4, previous.data(), 3), "a different size is a change");
    check(same_bytes(nullptr, 0, nullptr, 0), "two empty buffers are the same");
    check(!same_bytes(nullptr, 4, current.data(), 4), "a missing buffer is never the same");
}

void merged_planes_compare_against_the_last_commit() {
    MergedEmitterBytes bytes;
    const std::array<std::uint8_t, 8> payload{1, 2, 3, 4, 5, 6, 7, 8};
    const auto pack = [&](const std::size_t vertex_size, const std::size_t attribute_size) {
        bytes.prepare(vertex_size, attribute_size);
        std::memcpy(bytes.vertices(), payload.data(), vertex_size);
        std::memcpy(bytes.attributes(), payload.data() + vertex_size, attribute_size);
    };
    pack(4, 4);
    auto* const first = bytes.vertices();
    check(!bytes.unchanged() && bytes.attributes() == first + 4, "the initial two planes are contiguous and dirty");
    bytes.commit();
    pack(4, 4);
    auto* const second = bytes.vertices();
    check(second != first && bytes.unchanged(), "a fresh pack compares both planes to the last commit");
    bytes.vertices()[1] ^= 1;
    check(!bytes.unchanged(), "a changed vertex dirties the group");
    bytes.vertices()[1] ^= 1;
    bytes.attributes()[3] ^= 1;
    check(!bytes.unchanged(), "the final attribute byte participates in the comparison");
    pack(4, 4);
    check(bytes.vertices() == second && !bytes.unchanged(), "a repeated pack stays dirty even when it restores the bytes");
    bytes.commit();
    pack(4, 4);
    check(bytes.vertices() == first && bytes.unchanged(), "a committed repack becomes the baseline and storage is reused");
    bytes.commit();
    pack(3, 5);
    check(!bytes.unchanged(), "equal bytes with a different plane split are a changed layout");
    bytes.commit();
    pack(3, 4);
    check(!bytes.unchanged(), "a shorter attribute plane changes the stream even with an identical prefix");
    bytes.commit();
    pack(3, 4);
    check(bytes.unchanged(), "a smaller stable stream ignores any retained capacity");
}

// #8484: when a merged emitter's pack and commit make its group upload again. The model packs `value` in every byte.
void a_group_is_dirty_only_when_what_it_draws_changed() {
    const std::array<std::uint32_t, 6> quad{0, 1, 2, 2, 1, 3}, flipped{0, 2, 1, 1, 2, 3};
    const std::array<std::uint32_t, 3> triangle{0, 1, 2};
    MergedEmitterStream stream;
    const auto pack = [&](const std::uint8_t value, const std::size_t vertices, const std::span<const std::uint32_t> indices) {
        stream.begin_pack(vertices, 4, 2);
        std::memset(stream.vertices(), value, vertices * 4);
        std::memset(stream.attributes(), value, vertices * 2);
        stream.end_pack(indices);
    };
    const auto draws = [&](const std::uint8_t value, const std::size_t vertices, const std::span<const std::uint32_t> indices) {
        if (stream.live_vertices() != vertices || !std::equal(stream.indices().begin(), stream.indices().end(), indices.begin(), indices.end()))
            return false;
        for (std::size_t byte = 0; byte < vertices * 4; ++byte) if (stream.vertices()[byte] != value) return false;
        for (std::size_t byte = 0; byte < vertices * 2; ++byte) if (stream.attributes()[byte] != value) return false;
        return true;
    };
    check(!stream.leave() && !stream.can_rejoin(), "an emitter that never packed is in no group and cannot rejoin");
    pack(1, 4, quad);
    check(!stream.in_group() && stream.commit() && stream.in_group(), "the first commit joins and dirties the group");
    pack(1, 4, quad);
    check(!stream.commit() && draws(1, 4, quad), "the same stream again leaves the group clean");
    pack(2, 4, quad);
    check(stream.commit() && draws(2, 4, quad), "other bytes dirty the group");
    pack(2, 4, flipped);
    check(stream.commit() && draws(2, 4, flipped), "other indices over the same bytes dirty the group");
    pack(2, 4, flipped);
    check(!stream.commit(), "and are the new baseline");
    pack(2, 3, triangle);
    check(stream.commit() && draws(2, 3, triangle), "a shorter stream dirties the group");

    // A pack that no commit followed (its frame was abandoned) is not what the group holds.
    pack(3, 3, triangle);
    pack(3, 3, triangle);
    check(stream.commit(), "packing twice before a commit dirties the group although the two packs agree");
    pack(4, 4, quad);
    pack(3, 3, triangle);
    check(stream.commit() && draws(3, 3, triangle), "so does an abandoned pack of another shape");
    pack(3, 3, triangle);
    check(!stream.commit(), "the frame after is clean again");

    check(stream.leave() && !stream.in_group() && !stream.leave(), "leaving dirties the group once");
    check(stream.can_rejoin() && stream.rejoin() && !stream.rejoin() && draws(3, 3, triangle), "a rejoin draws the kept stream and dirties the group once");
    check(stream.leave(), "hidden again");
    pack(3, 3, triangle);
    check(stream.commit() && stream.in_group(), "a commit while hidden joins and dirties the group with an unchanged stream");

    stream.pack_empty();
    stream.commit_empty();
    check(stream.leave() && !stream.can_rejoin() && !stream.rejoin(), "an empty stream leaves and has nothing to rejoin with");
    pack(3, 3, triangle);
    check(stream.commit() && draws(3, 3, triangle), "the old stream after an empty one dirties the group");
}

void the_flag_turns_the_merge_off_only_with_off() {
    check(!merge_additive_from_argument("off"), "off turns the merge off");
    check(merge_additive_from_argument("on"), "on keeps the merge on");
    check(merge_additive_from_argument(""), "a bare flag keeps the merge on");
    check(merge_additive_from_argument("--eawr-perf-no-render-timing"), "the next option is not a value");
    check(merge_additive_from_argument("OFF"), "only the exact value off counts");
}
} // namespace

int main() {
    streams_are_laid_end_to_end();
    index_bytes_pad_with_degenerate_slots();
    packed_bytes_compare_exactly();
    merged_planes_compare_against_the_last_commit();
    a_group_is_dirty_only_when_what_it_draws_changed();
    the_flag_turns_the_merge_off_only_with_off();
    return EXIT_SUCCESS;
}
