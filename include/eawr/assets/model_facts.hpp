#pragma once

// The facts of a model that the unit-table loader keeps, as a record body: every bone including visibility, and for each collidable mesh its
// name, bone, bounds and collision geometry (and, optionally, the file's SHA-256: the field exists, slice 1 leaves it empty). Positions and bounds are stored as the raw IEEE
// bits the decoder produced, so a record rebuilds the same simulation projection a full decode gives. The float handling
// lives here (the units layer carries no floating point); the loader reads the rebuilt model unchanged. Noncollidable
// named COLLISIONBOX meshes retain their bounds and bone placement, without render geometry.

#include "eawr/assets/assets.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace eawr::assets {

// The part of a decoded model the unit-table loader reads: all bones (name, parent, visibility, transform), collidable
// mesh geometry, and the bounds/placement of every other mesh (the named COLLISIONBOX, an attached model's box). A
// noncollidable mesh named "shield" also keeps its geometry: a land base shield's dome (LBS-05).
[[nodiscard]] Model simulation_projection(const Model& full);
// Whether a mesh's triangles are part of the projection.
[[nodiscard]] bool keeps_geometry(const Mesh& mesh) noexcept;

// Record body. The facts of `model` (a full decode or a projection): bones, then collision meshes/box metadata. Nothing when a count
// or a name exceeds the format's range (the model is then simply not recorded). `sha256_hex` is empty or 64 hex digits.
[[nodiscard]] std::optional<std::vector<std::uint8_t>> encode_model_facts(const Model& model, std::string_view sha256_hex);

struct DecodedModelFacts final {
    Model model; // the simulation projection, with `source` as given
    std::string sha256_hex; // empty when the record carries no hash
};
// nullopt for any body that is not a well-formed record (the caller then decodes the file as if there were no record).
[[nodiscard]] std::optional<DecodedModelFacts> decode_model_facts(std::span<const std::uint8_t> body, Source source);

inline constexpr std::uint8_t model_facts_kind = 1;
// Kind 3: the SHA-256 of one file's bytes (the model receipt hash), keyed like a model record. Body: the 32 raw digest bytes.
inline constexpr std::uint8_t file_hash_kind = 3;
inline constexpr std::size_t file_hash_body_bytes = 32;
// A kind 3 record also carries a content check of the bytes it was recorded for (8 bytes, little endian after the digest): the
// stamp is metadata only, and a same-size replacement that keeps the modification time must not be served the old digest.
inline constexpr std::size_t file_hash_check_bytes = 8;
inline constexpr std::size_t file_hash_record_bytes = file_hash_body_bytes + file_hash_check_bytes;
// A cheap (not cryptographic) check of file bytes: the size, the first and the last 64 KiB and 16 evenly spaced 4 KiB samples in
// between (a file under 132 KiB is covered whole). It reads memory the decode already holds and costs a small fraction of the SHA-256.
[[nodiscard]] std::uint64_t file_content_check(std::span<const std::byte> bytes) noexcept;
// The store-wide facts format (the segment header carries it): bump it when a record layout changes, or when its meaning
// changes outside the directories hashed by cmake/EawrFactsCodeId.cmake. Older formats are refused rather than decoded.
// 3: adds the file hash record (kind 3).
// 4: every mesh is recorded, a noncollidable one with its bounds and bone only: an attached model's box takes all its meshes in (DG-41).
// 5: a noncollidable mesh named "shield" keeps its geometry (LBS-05).
inline constexpr std::uint32_t model_facts_format = 5;

} // namespace eawr::assets
