#include "eawr/core/from_chars.hpp"
#include "eawr/presentation/audio/sfx.hpp"

#include <algorithm>
#include <bit>
#include <array>
#include <cctype>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>

namespace eawr::presentation::audio {
namespace {

[[nodiscard]] std::string_view trim(std::string_view text) {
    while (!text.empty() && std::isspace(static_cast<unsigned char>(text.front())) != 0) text.remove_prefix(1);
    while (!text.empty() && std::isspace(static_cast<unsigned char>(text.back())) != 0) text.remove_suffix(1);
    return text;
}

[[nodiscard]] bool equals(std::string_view a, std::string_view b) {
    return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](const char x, const char y) {
        return std::toupper(static_cast<unsigned char>(x)) == std::toupper(static_cast<unsigned char>(y));
    });
}

[[nodiscard]] std::optional<bool> boolean(std::string_view text) {
    text = trim(text);
    if (equals(text, "yes") || equals(text, "true") || text == "1") return true;
    if (equals(text, "no") || equals(text, "false") || text == "0") return false;
    return std::nullopt;
}

[[nodiscard]] std::optional<double> number(std::string_view text) {
    text = trim(text);
    // Leading number only, as the integer fields (std::from_chars stops at the first non-digit).
    double value{};
    const auto [end, error] = eawr::core::from_chars(text.data(), text.data() + text.size(), value);
    if (error != std::errc{} || end == text.data()) return std::nullopt;
    return value;
}

[[nodiscard]] double squared(const Vec3& a, const Vec3& b) {
    const double x = a[0] - b[0];
    const double y = a[1] - b[1];
    const double z = a[2] - b[2];
    return x * x + y * y + z * z;
}

// Applies one child of an <SFXEvent> (BA-02). False for a tag the event does not use.
bool apply(SfxEvent& event, const std::string& tag, const std::string_view value, std::vector<std::string>& problems) {
    const auto integer = [&](int& field, const int low, const int high) {
        if (const auto parsed = leading_integer(value)) {
            field = std::clamp(*parsed, low, high);
        } else {
            problems.push_back(event.name + ": " + tag + " '" + std::string(value) + "' is not an integer");
        }
    };
    const auto flag = [&](bool& field) {
        if (const auto parsed = boolean(value)) {
            field = *parsed;
        } else {
            problems.push_back(event.name + ": " + tag + " '" + std::string(value) + "' is not Yes or No");
        }
    };
    const auto real = [&](double& field) {
        if (const auto parsed = number(value)) {
            field = *parsed;
        } else {
            problems.push_back(event.name + ": " + tag + " '" + std::string(value) + "' is not a number");
        }
    };
    const std::string key = upper(tag);
    if (key == "IS_PRESET") flag(event.preset);
    else if (key == "IS_3D") flag(event.is_3d);
    else if (key == "IS_2D") {
        bool two{};
        flag(two);
        event.is_3d = !two;
    } else if (key == "IS_GUI") flag(event.gui);
    else if (key == "IS_HUD_VO") flag(event.hud_vo);
    else if (key == "IS_UNIT_RESPONSE_VO") flag(event.unit_response_vo);
    else if (key == "IS_AMBIENT_VO") flag(event.ambient_vo);
    else if (key == "LOCALIZE") flag(event.localized);
    else if (key == "PLAY_SEQUENTIALLY") flag(event.play_sequentially);
    else if (key == "SAMPLES") event.samples = split_list(value);
    else if (key == "PRE_SAMPLES") event.pre_samples = split_list(value);
    else if (key == "POST_SAMPLES") event.post_samples = split_list(value);
    else if (key == "PRIORITY") integer(event.priority, 1, 5);
    else if (key == "PROBABILITY") integer(event.probability, 0, 100);
    else if (key == "PLAY_COUNT") integer(event.play_count, -1, std::numeric_limits<int>::max());
    else if (key == "MAX_INSTANCES") integer(event.max_instances, 0, std::numeric_limits<int>::max());
    else if (key == "MIN_VOLUME") integer(event.min_volume, 0, 100);
    else if (key == "MAX_VOLUME") integer(event.max_volume, 0, 100);
    else if (key == "MIN_PITCH") integer(event.min_pitch, 50, 200);
    else if (key == "MAX_PITCH") integer(event.max_pitch, 50, 200);
    else if (key == "MIN_PAN2D") integer(event.min_pan, 0, 100);
    else if (key == "MAX_PAN2D") integer(event.max_pan, 0, 100);
    else if (key == "MIN_PREDELAY") integer(event.min_predelay_ms, 0, std::numeric_limits<int>::max());
    else if (key == "MAX_PREDELAY") integer(event.max_predelay_ms, 0, std::numeric_limits<int>::max());
    else if (key == "MIN_POSTDELAY") integer(event.min_postdelay_ms, 0, std::numeric_limits<int>::max());
    else if (key == "MAX_POSTDELAY") integer(event.max_postdelay_ms, 0, std::numeric_limits<int>::max());
    else if (key == "VOLUME_SATURATION_DISTANCE") real(event.saturation_distance);
    else if (key == "LOOP_FADE_IN_SECONDS") real(event.loop_fade_in_seconds);
    else if (key == "LOOP_FADE_OUT_SECONDS") real(event.loop_fade_out_seconds);
    else if (key == "KILLS_PREVIOUS_OBJECT_SFX") flag(event.kills_previous_object_sfx);
    else if (key == "OVERLAP_TEST") event.overlap_test = upper(trim(value));
    else if (key == "CHAINED_SFXEVENT") event.chained = std::string(trim(value));
    else if (key == "TEXT_ID") {
        // Subtitle text; not audio.
    } else {
        return false;
    }
    return true;
}

} // namespace

std::string upper(const std::string_view text) {
    std::string result(text);
    for (char& c : result) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    return result;
}

std::optional<int> leading_integer(std::string_view text) {
    text = trim(text);
    int value{};
    const auto [end, error] = eawr::core::from_chars(text.data(), text.data() + text.size(), value);
    if (error != std::errc{} || end == text.data()) return std::nullopt;
    return value;
}

std::vector<std::string> split_list(const std::string_view text) {
    std::vector<std::string> items;
    std::string current;
    for (const char c : text) {
        if (c == ',' || std::isspace(static_cast<unsigned char>(c)) != 0) {
            if (!current.empty()) items.push_back(std::move(current));
            current.clear();
        } else {
            current.push_back(c);
        }
    }
    if (!current.empty()) items.push_back(std::move(current));
    return items;
}

void SfxRegistry::add(const std::string_view name, const std::span<const Field> fields,
                      std::vector<std::string>& problems) {
    SfxEvent event;
    event.name = std::string(name);
    for (const auto& [tag, raw] : fields) {
        const std::string_view value = trim(raw);
        // BA-02: empty and TBD values are skipped.
        if (value.empty() || value == "TBD") continue;
        if (equals(tag, "Use_Preset")) {
            const SfxEvent* preset = find(value);
            if (preset == nullptr) {
                problems.push_back(event.name + ": Use_Preset '" + std::string(value) + "' is not a known preset");
                continue;
            }
            // The preset's every field, keeping the event's own name; the copy is no preset.
            const std::string own = event.name;
            event = *preset;
            event.name = own;
            event.preset = false;
            continue;
        }
        if (!apply(event, tag, value, problems)) {
            // Unknown tags are reported by the loader's schema pass, not here.
        }
    }
    if (event.max_volume < event.min_volume) event.max_volume = event.min_volume;
    if (event.max_pitch < event.min_pitch) event.max_pitch = event.min_pitch;
    if (event.max_predelay_ms < event.min_predelay_ms) event.max_predelay_ms = event.min_predelay_ms;
    events_.insert_or_assign(upper(name), std::move(event));
}

const SfxEvent* SfxRegistry::find(const std::string_view name) const {
    const auto found = events_.find(upper(trim(name)));
    return found == events_.end() ? nullptr : &found->second;
}

namespace {

constexpr std::array<std::int16_t, 89> ima_steps{
    7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45, 50, 55, 60, 66, 73, 80, 88, 97, 107,
    118, 130, 143, 157, 173, 190, 209, 230, 253, 279, 307, 337, 371, 408, 449, 494, 544, 598, 658, 724, 796, 876, 963,
    1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066, 2272, 2499, 2749, 3024, 3327, 3660, 4026, 4428, 4871, 5358, 5894,
    6484, 7132, 7845, 8630, 9493, 10442, 11487, 12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794,
    32767};
constexpr std::array<int, 8> ima_index_moves{-1, -1, -1, -1, 2, 4, 6, 8};

void put_s16(std::vector<std::byte>& out, const int value) {
    const auto unsigned_value = static_cast<std::uint16_t>(static_cast<std::int16_t>(value));
    out.push_back(static_cast<std::byte>(unsigned_value & 0xffU));
    out.push_back(static_cast<std::byte>(unsigned_value >> 8U));
}

struct ImaState final {
    int predictor{};
    int index{};
};

[[nodiscard]] int ima_sample(ImaState& state, const unsigned nibble) {
    const int step = ima_steps[static_cast<std::size_t>(state.index)];
    int delta = step >> 3;
    if ((nibble & 1U) != 0U) delta += step >> 2;
    if ((nibble & 2U) != 0U) delta += step >> 1;
    if ((nibble & 4U) != 0U) delta += step;
    state.predictor = std::clamp(state.predictor + ((nibble & 8U) != 0U ? -delta : delta), -32768, 32767);
    state.index = std::clamp(state.index + ima_index_moves[nibble & 7U], 0, 88);
    return state.predictor;
}

// The IMA ADPCM block layout of a WAVE file: per block a 4-byte header per channel (the first
// sample as 16 bits, the step index, one reserved byte), then groups of 4 data bytes per channel in
// channel order, each byte two 4-bit codes, low nibble first, so a group is 8 samples of a channel.
[[nodiscard]] bool decode_ima_adpcm(const std::span<const std::byte> data, const std::uint16_t channels,
                                    const std::size_t block_align, const std::size_t samples_per_block,
                                    std::vector<std::byte>& out, std::string& error) {
    const std::size_t header = 4U * channels;
    if (block_align <= header || block_align % header != 0U) {
        error = "IMA ADPCM block size " + std::to_string(block_align) + " does not fit " + std::to_string(channels) + " channel(s)";
        return false;
    }
    for (std::size_t block = 0; block < data.size(); block += block_align) {
        const std::size_t length = std::min(block_align, data.size() - block);
        if (length < header) break;
        const auto byte_at = [&](const std::size_t at) { return std::to_integer<unsigned>(data[block + at]); };
        std::array<ImaState, 2> state{};
        const std::size_t groups = (length - header) / header;
        std::size_t frames = groups * 8U + 1U;
        if (samples_per_block != 0U) frames = std::min(frames, samples_per_block);
        std::vector<std::int16_t> pcm(frames * channels);
        for (std::uint16_t channel = 0; channel < channels; ++channel) {
            const std::size_t at = 4U * channel;
            const int predictor = static_cast<std::int16_t>(byte_at(at) | (byte_at(at + 1U) << 8U));
            const int index = static_cast<int>(byte_at(at + 2U));
            if (index > 88) {
                error = "IMA ADPCM step index " + std::to_string(index) + " out of range";
                return false;
            }
            state[channel] = ImaState{predictor, index};
            pcm[channel] = static_cast<std::int16_t>(predictor);
        }
        for (std::size_t group = 0; group < groups; ++group) {
            for (std::uint16_t channel = 0; channel < channels; ++channel) {
                const std::size_t at = header + group * header + 4U * channel;
                for (std::size_t offset = 0; offset < 4U; ++offset) {
                    const unsigned packed = byte_at(at + offset);
                    for (std::size_t half = 0; half < 2U; ++half) {
                        const std::size_t frame = 1U + group * 8U + offset * 2U + half;
                        if (frame >= frames) continue;
                        pcm[frame * channels + channel] = static_cast<std::int16_t>(
                            ima_sample(state[channel], half == 0U ? packed & 0xfU : packed >> 4U));
                    }
                }
            }
        }
        for (const std::int16_t value : pcm) put_s16(out, value);
    }
    return true;
}

} // namespace

std::optional<WavPcm> parse_wav(const std::span<const std::byte> bytes, std::string& error) {
    const auto u32 = [&](const std::size_t at) {
        std::uint32_t value{};
        for (std::size_t i = 0; i < 4; ++i) value |= std::to_integer<std::uint32_t>(bytes[at + i]) << (8U * i);
        return value;
    };
    const auto u16 = [&](const std::size_t at) {
        return static_cast<std::uint16_t>(std::to_integer<std::uint32_t>(bytes[at])
                                          | (std::to_integer<std::uint32_t>(bytes[at + 1]) << 8U));
    };
    const auto tag = [&](const std::size_t at, const char* name) {
        return std::memcmp(bytes.data() + at, name, 4) == 0;
    };
    if (bytes.size() < 12 || !tag(0, "RIFF") || !tag(8, "WAVE")) {
        error = "not a RIFF WAVE file";
        return std::nullopt;
    }
    std::optional<WavPcm> result;
    bool format_seen = false;
    std::uint16_t format = 0, bits = 0;
    std::size_t block_align = 0, samples_per_block = 0;
    std::optional<std::uint32_t> fact_frames;
    std::size_t at = 12;
    while (at + 8 <= bytes.size()) {
        const std::uint32_t size = u32(at + 4);
        const std::size_t body = at + 8;
        if (size > bytes.size() - body) {
            error = "a chunk runs past the end of the file";
            return std::nullopt;
        }
        if (tag(at, "fmt ")) {
            if (size < 16) {
                error = "fmt chunk too short";
                return std::nullopt;
            }
            format = u16(body);
            bits = u16(body + 14);
            block_align = u16(body + 12);
            // WAVE_FORMAT_EXTENSIBLE names the real format in the first two bytes of its sub-format.
            if (format == 0xFFFEU) {
                if (size < 40) {
                    error = "WAVE_FORMAT_EXTENSIBLE fmt chunk too short";
                    return std::nullopt;
                }
                format = u16(body + 24);
            }
            if (format == 0x0011U && size >= 20) samples_per_block = u16(body + 18);
            const bool pcm = format == 1U && (bits == 8U || bits == 16U);
            const bool ima = format == 0x0011U && bits == 4U;
            if (!pcm && !ima) {
                error = format == 1U ? std::to_string(bits) + "-bit PCM"
                    : format == 0x0011U ? std::to_string(bits) + "-bit IMA ADPCM"
                    : "format " + std::to_string(format) + " with " + std::to_string(bits) + " bits";
                error += " (8/16-bit PCM or 4-bit IMA ADPCM expected)";
                return std::nullopt;
            }
            result.emplace(u32(body + 4), u16(body + 2));
            format_seen = true;
            if (result->channels == 0 || result->channels > 2 || result->sample_rate == 0) {
                error = "unsupported channel count or rate";
                return std::nullopt;
            }
        } else if (tag(at, "fact") && size >= 4) {
            fact_frames = u32(body);
        } else if (tag(at, "data")) {
            if (!format_seen) {
                error = "data before fmt";
                return std::nullopt;
            }
            const auto payload = bytes.subspan(body, size);
            if (format == 1U && bits == 16U) {
                const std::size_t frame = 2U * result->channels;
                result->data = payload.first(size - size % frame);
            } else if (format == 1U) {
                // 8-bit PCM is unsigned; centre it on zero and widen to 16 bits.
                result->converted.reserve(payload.size() * 2U);
                for (const std::byte sample : payload) put_s16(result->converted, (std::to_integer<int>(sample) - 128) * 256);
                result->converted.resize(result->converted.size() - result->converted.size() % (2U * result->channels));
                result->data = result->converted;
            } else {
                if (!decode_ima_adpcm(payload, result->channels, block_align, samples_per_block, result->converted, error)) {
                    return std::nullopt;
                }
                // A `fact` chunk names the real frame count; the last block is padded to its size.
                const std::size_t frame = 2U * result->channels;
                if (fact_frames && static_cast<std::size_t>(*fact_frames) * frame < result->converted.size()) {
                    result->converted.resize(static_cast<std::size_t>(*fact_frames) * frame);
                }
                result->data = result->converted;
            }
            return result;
        }
        at = body + size + (size & 1U);
    }
    error = format_seen ? "no data chunk" : "no fmt chunk";
    return std::nullopt;
}

std::vector<std::string> sfx_sample_candidates(const std::string_view name) {
    std::string path(trim(name));
    std::replace(path.begin(), path.end(), '\\', '/');
    std::transform(path.begin(), path.end(), path.begin(), [](const char c) {
        return static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    });
    if (path.starts_with("./")) path.erase(0, 2);
    if (path.empty()) return {};
    if (path.starts_with("data/")) return {std::move(path)};
    return {"data/audio/sfx/" + path, path};
}

core::Result<std::vector<std::byte>> open_sfx_sample(const vfs::Vfs& filesystem, const std::string_view name) {
    auto candidates = sfx_sample_candidates(name);
    if (candidates.empty()) {
        core::Diagnostic diagnostic;
        diagnostic.code = std::string(vfs::diagnostic_codes::invalid_path);
        diagnostic.message = "empty sample name";
        return core::Result<std::vector<std::byte>>::failure(std::move(diagnostic));
    }
    // Mount prefixes are a VFS convenience, not part of the archive's name.
    // ML-04/05/10: bare names skip loose SFX-directory files; rooted reads may
    // search archives, but only an entry bearing that whole path qualifies.
    const bool rooted = candidates.front().starts_with("data/") && candidates.size() == 1;
    const auto requested = vfs::canonicalize(rooted ? candidates.front() : candidates.back());
    if (!requested) return core::Result<std::vector<std::byte>>::failure(requested.error());
    // A conventional SFX archive may itself contain a full-path entry. Its
    // logical index has the mount prefix too; still compare the original name.
    if (rooted) candidates.push_back("data/audio/sfx/" + requested.value());
    for (const auto& path : candidates) {
        const auto records = filesystem.candidates(path);
        if (!records) continue;
        for (const auto& record : records.value()) {
            if (record.origin == vfs::AssetOrigin::loose) {
                if (record.canonical_path != requested.value()) continue;
            }
            auto bytes = filesystem.open(record, requested.value());
            if (bytes) return bytes;
            if (bytes.error().code != vfs::diagnostic_codes::not_found) return bytes;
        }
    }
    core::Diagnostic diagnostic;
    diagnostic.code = std::string(vfs::diagnostic_codes::not_found);
    diagnostic.logical_path = requested.value();
    diagnostic.message = "sample is not present under its authored file or archive name";
    return core::Result<std::vector<std::byte>>::failure(std::move(diagnostic));
}

std::optional<vfs::ReadLocation> sfx_sample_location(const vfs::Vfs& filesystem, const std::string_view name) {
    auto candidates = sfx_sample_candidates(name);
    if (candidates.empty()) return std::nullopt;
    const bool rooted = candidates.front().starts_with("data/") && candidates.size() == 1;
    const auto requested = vfs::canonicalize(rooted ? candidates.front() : candidates.back());
    if (!requested) return std::nullopt;
    if (rooted) candidates.push_back("data/audio/sfx/" + requested.value());
    for (const auto& path : candidates) {
        const auto records = filesystem.candidates(path);
        if (!records) continue;
        for (const auto& record : records.value()) {
            if (record.origin == vfs::AssetOrigin::loose && record.canonical_path != requested.value()) continue;
            if (auto location = filesystem.read_location(record)) return location;
        }
    }
    return std::nullopt;
}

std::string music_sample_path(const std::string_view file) {
    std::string path = "data/audio/music/";
    for (const char c : trim(file)) path.push_back(c == '\\' ? '/' : static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
    return path;
}

std::string speech_sample_path(const std::string_view language_directory, const std::string_view file) {
    std::string path = "data/audio/speech/";
    for (const char c : trim(language_directory)) path.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
    path.push_back('/');
    for (const char c : trim(file)) path.push_back(c == '\\' ? '/' : static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
    return path;
}

static std::optional<Space3D> tactical_3d(const std::span<const Field> fields, std::vector<std::string>& problems,
                                          const bool land) {
    Space3D result;
    bool valid = true;
    for (const auto& [tag, destination] : std::array{
        std::pair{land ? "Audio_Land_3D_Saturation_Distance_Mod" : "Audio_Space_3D_Saturation_Distance_Mod", &result.saturation_factor},
        std::pair{land ? "Audio_Land_3D_Rolloff_Distance_Mod" : "Audio_Space_3D_Rolloff_Distance_Mod", &result.rolloff_factor},
        std::pair{land ? "Audio_Land_3D_Listener_Z_Pullback_Dist" : "Audio_Space_3D_Listener_Z_Pullback_Dist", &result.listener_z}}) {
        std::optional<double> value;
        for (const auto& [name, text] : fields) if (upper(name) == upper(tag)) {
            const auto raw = trim(text);
            double parsed{};
            const auto [end, error] = eawr::core::from_chars(raw.data(), raw.data() + raw.size(), parsed);
            value = error == std::errc{} && end == raw.data() + raw.size() && !raw.empty()
                ? std::optional<double>(parsed) : std::nullopt;
        }
        if (!value || !std::isfinite(*value) || *value < 0.0) {
            problems.push_back("EAWR-AUDIO-0301: " + std::string(tag) + ": missing/invalid; spatial playback uses 2D");
            valid = false;
        } else *destination = *value;
    }
    return valid ? std::optional<Space3D>(result) : std::nullopt;
}

std::optional<Space3D> space_3d(const std::span<const Field> fields, std::vector<std::string>& problems) {
    return tactical_3d(fields, problems, false);
}

std::optional<Space3D> land_3d(const std::span<const Field> fields, std::vector<std::string>& problems) {
    return tactical_3d(fields, problems, true);
}

std::optional<std::array<int, 2>> ambient_moving_delays(const std::string_view minimum,
    const std::string_view maximum, const std::string_view context, std::vector<std::string>& problems) {
    const auto delay = [](const std::string_view text, const int fallback) {
        if (trim(text).empty()) return fallback;
        return leading_integer(text).value_or(0);
    };
    const int low = delay(minimum, 5);
    const int high = delay(maximum, 10);
    if (low <= 0 || high < low || high > std::numeric_limits<int>::max() / 30) {
        problems.push_back("EAWR-AUDIO-0302: " + std::string(context) + ": invalid ambient moving delay range");
        return std::nullopt;
    }
    return std::array{low * 30, high * 30};
}

double falloff_gain(const double distance, const double saturation_distance, const Space3D& space) {
    const double minimum = std::max(1.0, saturation_distance * space.saturation_factor);
    if (distance <= minimum) return 1.0;
    if (distance > space.max_distance) return 0.0;
    return minimum / (minimum + space.rolloff_factor * (distance - minimum));
}

double falloff_gain(const double distance, const double saturation_distance, const Space3D& space, const double floor) {
    return std::max(falloff_gain(distance, saturation_distance, space), std::max(floor, 0.0));
}

double ProjectAudioRules::floor_for(const std::string_view event_name) const {
    for (const auto& name : floor_events) if (upper(name) == upper(event_name)) return distance_gain_floor;
    return 0.0;
}

ProjectAudioRules project_audio_rules(const std::span<const Field> fields, std::vector<std::string>& problems) {
    ProjectAudioRules rules;
    for (const auto& [name, text] : fields) {
        if (upper(name) == "DISTANCE_GAIN_FLOOR_EVENT") {
            if (!trim(text).empty()) rules.floor_events.emplace_back(trim(text));
        } else if (upper(name) == "DISTANCE_GAIN_FLOOR_DB") {
            const auto raw = trim(text);
            double decibels{};
            const auto [end, error] = eawr::core::from_chars(raw.data(), raw.data() + raw.size(), decibels);
            if (error != std::errc{} || end != raw.data() + raw.size() || !std::isfinite(decibels) || decibels > 0.0) {
                problems.push_back("EAWR-AUDIO-0303: Distance_Gain_Floor_Db: not a number of at most 0 dB; no floor");
                rules.distance_gain_floor = 0.0;
            } else rules.distance_gain_floor = std::pow(10.0, decibels / 20.0);
        }
    }
    if (rules.distance_gain_floor <= 0.0) rules.floor_events.clear();
    return rules;
}

Listener listener_for_camera(const Vec3& camera, const Vec3& forward, const Space3D& space) {
    Listener listener;
    const double height = std::abs(camera[2] - space.listener_z);
    const double length = std::sqrt(forward[0] * forward[0] + forward[1] * forward[1] + forward[2] * forward[2]);
    const Vec3 unit = length > 0.0 ? Vec3{forward[0] / length, forward[1] / length, forward[2] / length} : Vec3{0.0, 0.0, -1.0};
    // BA-12: the view line's point at z = listener_z (a level view keeps the
    // camera's x and y there, then the pull-back below places it).
    Vec3 point{camera[0], camera[1], space.listener_z};
    if (std::abs(unit[2]) > 1.0e-9) {
        const double t = (space.listener_z - camera[2]) / unit[2];
        point = {camera[0] + unit[0] * t, camera[1] + unit[1] * t, space.listener_z};
    }
    if (std::sqrt(squared(point, camera)) > height) {
        point = {camera[0] + unit[0] * height, camera[1] + unit[1] * height, camera[2] + unit[2] * height};
    }
    listener.position = point;
    const double flat = std::sqrt(unit[0] * unit[0] + unit[1] * unit[1]);
    if (flat > 1.0e-9) listener.ahead = {unit[0] / flat, unit[1] / flat, 0.0};
    return listener;
}

int Random::between(const int low, const int high) {
    if (high <= low) return low;
    state_ ^= state_ << 13U;
    state_ ^= state_ >> 7U;
    state_ ^= state_ << 17U;
    const auto span = static_cast<std::uint64_t>(static_cast<std::int64_t>(high) - low + 1);
    return low + static_cast<int>(state_ % span);
}

std::string_view to_string(const Start::Result result) noexcept {
    switch (result) {
    case Start::Result::playing: return "playing";
    case Start::Result::preset: return "preset";
    case Start::Result::no_instances: return "no_instances";
    case Start::Result::instance_limit: return "instance_limit";
    case Start::Result::overlap: return "overlap";
    case Start::Result::probability: return "probability";
    case Start::Result::hidden: return "hidden";
    case Start::Result::no_samples: return "no_samples";
    case Start::Result::no_voice: return "no_voice";
    case Start::Result::category_disabled: return "category_disabled";
    case Start::Result::cinematic_feedback: return "cinematic_feedback";
    case Start::Result::hud_speech: return "hud_speech";
    case Start::Result::tutorial_hud: return "tutorial_hud";
    case Start::Result::demo_dialog: return "demo_dialog";
    case Start::Result::delete_pending: return "delete_pending";
    case Start::Result::zero_gain: return "zero_gain";
    case Start::Result::attached_loop: return "attached_loop";
    }
    return "playing";
}

double category_gain(const SfxEvent& event, const MixLevels& levels) noexcept {
    return std::clamp(levels.master, 0.0, 1.0)
        * std::clamp(event.localized ? levels.speech : levels.sfx, 0.0, 1.0);
}

double movie_gain(const MixLevels& levels) noexcept {
    return std::clamp(levels.master, 0.0, 1.0);
}

bool pauses_with_game(const SfxEvent& event, const bool spatial) noexcept {
    return spatial || event.play_count == -1;
}

Start Voices::start(const Request& request, const Vec3& listener, Random& random, const Admission& admission) {
    Start start;
    const SfxEvent* event = request.event;
    const auto refuse = [&start](const Start::Result result) {
        start.result = result;
        return start;
    };
    if (event == nullptr || event->preset || event->play_count == 0) return refuse(Start::Result::preset);
    // SND-16/17: forcing bypasses ordinary admission, never disabled categories.
    if (event == admission.negative_feedback && admission.cinematic) return refuse(Start::Result::cinematic_feedback);
    if ((!admission.localized && event->localized) || (!admission.unit_response && event->unit_response_vo)
        || (!admission.hud && event->hud_vo) || (!admission.ambient && event->ambient_vo)) {
        return refuse(Start::Result::category_disabled);
    }
    if (!request.forced) {
        if (admission.demo_dialog && (!event->gui || event == admission.negative_feedback)) return refuse(Start::Result::demo_dialog);
        if (event->hud_vo && admission.tutorial_tactical) return refuse(Start::Result::tutorial_hud);
        if (event->hud_vo && admission.speech_stream) return refuse(Start::Result::hud_speech);
    }
    // BA-04: Max_Instances 0 never plays; a 2D event at its limit is refused, a 3D one goes on to
    // the distance cull below.
    if (!request.forced && event->max_instances == 0) return refuse(Start::Result::no_instances);
    const bool three_d = event->is_3d && request.position.has_value();
    std::size_t instances = 0;
    for (const Voice& voice : voices_) {
        if (voice.event == event && !voice.fading) ++instances;
    }
    if (!request.forced && !three_d && instances >= static_cast<std::size_t>(event->max_instances)) {
        return refuse(Start::Result::instance_limit);
    }
    // BA-05: one event with the same Overlap_Test playing keeps this one silent.
    if (!request.forced && !event->overlap_test.empty()) {
        for (const Voice& voice : voices_) {
            if (voice.event != nullptr && !voice.fading && voice.event->overlap_test == event->overlap_test) {
                return refuse(Start::Result::overlap);
            }
        }
    }
    // BA-06: a Probability under 100 is a roll of 1..100.
    if (!request.forced && event->probability < 100 && random.between(1, 100) > event->probability) return refuse(Start::Result::probability);
    // BA-07: the sound of a unit the local player does not see does not play.
    if (request.delete_pending) return refuse(Start::Result::delete_pending);
    if (request.hidden && !admission.story_cinematic) return refuse(Start::Result::hidden);
    start.admitted = true;
    if (event->samples.empty()) return refuse(Start::Result::no_samples);
    // BA-08: volume and pitch drawn from their ranges; the sample in turn or at random.
    start.volume = random.between(event->min_volume, event->max_volume) / 100.0;
    start.pitch = random.between(event->min_pitch, event->max_pitch) / 100.0;
    std::size_t pick = 0;
    if (event->play_sequentially) {
        std::size_t& next = sequential_[event];
        pick = next % event->samples.size();
        next = (pick + 1) % event->samples.size();
    } else {
        pick = static_cast<std::size_t>(random.between(0, static_cast<int>(event->samples.size()) - 1));
    }
    start.sample = event->samples[pick];
    if (!three_d && start.volume <= 0.0) return refuse(Start::Result::zero_gain);
    return allocate(request, listener, std::move(start));
}

Start Voices::allocate(const Request& request, const Vec3& listener, Start start) {
    const auto* event = request.event;
    const bool three_d = event->is_3d && request.position.has_value();
    const auto refuse = [&start](const Start::Result result) {
        start.result = result;
        return start;
    };
    if (!three_d && start.volume <= 0.0) return refuse(Start::Result::zero_gain);
    std::size_t instances = 0;
    std::optional<std::size_t> farthest;
    double farthest_distance = -1.0;
    const auto instance = [&](const std::size_t index) {
        return index < voices_.size() && voices_[index].event == event && !voices_[index].fading;
    };
    // BA-05: the first of the farthest instances in the active list's order.
    const auto consider = [&](const std::size_t index) {
        if (!instance(index) || !in_3d_pool(index)) return;
        const double distance = squared(voices_[index].position, listener);
        if (!farthest || farthest_distance < distance) {
            farthest = index;
            farthest_distance = distance;
        }
    };
    for (const std::size_t index : request.active_order) consider(index);
    for (std::size_t index = 0; index < voices_.size(); ++index) {
        if (instance(index)) ++instances;
        consider(index);
    }
    const double started_at = request.started_at.value_or(static_cast<double>(starts_++));
    if (!three_d) {
        for (std::size_t index = pool_3d_; index < voices_.size(); ++index) {
            if (voices_[index].event == nullptr) {
                voices_[index] = {event, {}, started_at};
                start.voice = index;
                return start;
            }
        }
        // SND-07: least important, then oldest; equal clocks retain the first slot.
        std::size_t candidate = pool_3d_;
        for (std::size_t index = pool_3d_ + 1; index < voices_.size(); ++index) {
            const Voice& current = voices_[candidate];
            const Voice& next = voices_[index];
            if (next.event->priority > current.event->priority
                || (next.event->priority == current.event->priority && next.started_at < current.started_at)) {
                candidate = index;
            }
        }
        if (voices_[candidate].event->priority < event->priority) return refuse(Start::Result::no_voice);
        voices_[candidate] = {event, {}, started_at};
        start.voice = candidate;
        start.stopped = candidate;
        return start;
    }
    const Vec3 position = *request.position;
    const double distance = squared(position, listener);
    // BA-05 (3D): at Max_Instances the new instance plays only when it is not farther than the
    // farthest playing one, which it stops.
    if (!request.forced && instances >= static_cast<std::size_t>(event->max_instances) * instance_scale_) {
        if (!farthest || distance > farthest_distance) return refuse(Start::Result::instance_limit);
        voices_[*farthest] = {};
        start.stopped = farthest;
    }
    for (std::size_t index = 0; index < pool_3d_; ++index) {
        if (voices_[index].event == nullptr) {
            voices_[index] = {event, position};
            start.voice = index;
            return start;
        }
    }
    // BA-09: every 3D voice busy. The candidate is the least important playing sound, the farthest
    // among equals; like FoC, a switch to a less important candidate keeps the distance of the one
    // it replaced. It is stopped when it is no more important than the new sound and farther.
    std::optional<std::size_t> candidate;
    double candidate_distance = 0.0;
    for (std::size_t index = 0; index < pool_3d_; ++index) {
        const double voice_distance = squared(voices_[index].position, listener);
        if (!candidate) {
            candidate = index;
            candidate_distance = voice_distance;
        } else if (voices_[*candidate].event->priority < voices_[index].event->priority) {
            candidate = index;
        } else if (voices_[index].event->priority == voices_[*candidate].event->priority
                   && candidate_distance < voice_distance) {
            candidate = index;
            candidate_distance = voice_distance;
        }
    }
    if (!candidate || voices_[*candidate].event->priority < event->priority || candidate_distance <= distance) {
        return refuse(Start::Result::no_voice);
    }
    voices_[*candidate] = {event, position};
    start.voice = *candidate;
    start.stopped = candidate;
    return start;
}

void Voices::finished(const std::size_t voice) {
    if (voice < voices_.size()) voices_[voice] = {};
}

void Voices::set_position(const std::size_t voice, const Vec3& position) {
    if (in_3d_pool(voice) && voices_[voice].event != nullptr) voices_[voice].position = position;
}

void Voices::set_fading(const std::size_t voice) {
    if (voice < voices_.size()) voices_[voice].fading = true;
}

double attached_gain(const bool silent, const bool model_hidden, const bool fogged, const bool story_cinematic) noexcept {
    return silent || model_hidden || (fogged && !story_cinematic) ? 0.0 : 1.0;
}

EventQueue::Entry* EventQueue::find(const Handle handle) {
    const auto found = handles_.find(handle);
    return found == handles_.end() ? nullptr : found->second;
}

std::size_t EventQueue::instances(const SfxEvent* event) const {
    return static_cast<std::size_t>(std::count_if(entries_.begin(), entries_.end(), [event](const Entry& entry) {
        return entry.request.voice.event == event && !entry.fading && entry.stage != Stage::done;
    }));
}

EventQueue::Accepted EventQueue::admit(const Request& request, Random& random, const Admission& admission) {
    const auto* event = request.voice.event;
    const auto refuse = [](const Start::Result result) { return Accepted{result, std::nullopt}; };
    if (!event || event->preset || event->play_count == 0) return refuse(Start::Result::preset);
    if (event == admission.negative_feedback && admission.cinematic) return refuse(Start::Result::cinematic_feedback);
    if ((!admission.localized && event->localized) || (!admission.unit_response && event->unit_response_vo)
        || (!admission.hud && event->hud_vo) || (!admission.ambient && event->ambient_vo)) {
        return refuse(Start::Result::category_disabled);
    }
    if (!request.voice.forced) {
        if (admission.demo_dialog && (!event->gui || event == admission.negative_feedback)) return refuse(Start::Result::demo_dialog);
        if (event->hud_vo && admission.tutorial_tactical) return refuse(Start::Result::tutorial_hud);
        if (event->hud_vo && admission.speech_stream) return refuse(Start::Result::hud_speech);
        if (event->max_instances == 0) return refuse(Start::Result::no_instances);
        if (request.attachment != 0 && (event->play_count == -1 || request.continuous_main)) {
            for (const auto& entry : entries_) {
                if (entry.fading || entry.stage == Stage::done) continue;
                if (entry.request.voice.event == event && entry.request.attachment == request.attachment) {
                    return refuse(Start::Result::attached_loop);
                }
            }
        }
        if (!(event->is_3d && request.voice.position) && instances(event) >= static_cast<std::size_t>(event->max_instances)) {
            return refuse(Start::Result::instance_limit);
        }
        if (!event->overlap_test.empty()) {
            for (const auto& entry : entries_) {
                if (!entry.fading && entry.stage != Stage::done
                    && entry.request.voice.event->overlap_test == event->overlap_test) return refuse(Start::Result::overlap);
            }
        }
        if (event->probability < 100 && random.between(1, 100) > event->probability) return refuse(Start::Result::probability);
    }
    if (request.voice.delete_pending) return refuse(Start::Result::delete_pending);
    if (request.voice.hidden && !admission.story_cinematic) return refuse(Start::Result::hidden);
    // SND-05: synchronization occurs on admission; stage selection advances independent cursors later.
    if (event->play_sequentially) {
        auto& cursor = cursors_[event];
        if (event->pre_samples.size() == event->samples.size()) cursor.pre = cursor.main;
        if (event->post_samples.size() == event->samples.size()) cursor.post = cursor.main;
    }
    Entry entry;
    entry.handle = next_++;
    entry.request = request;
    const Handle handle = entry.handle;
    if (event->is_3d && request.voice.position) {
        entries_.push_back(std::move(entry));
        handles_[handle] = &entries_.back();
    } else {
        entries_.push_front(std::move(entry));
        handles_[handle] = &entries_.front();
    }
    return {Start::Result::playing, handle};
}

namespace {

// BA-05: the original orders its active sounds with an unstable sort whose comparison never calls two 3D sounds equal.
// Which of several equally far sounds comes first therefore changes from service to service, and the instance limit
// stops that one. The steps below reproduce that order exactly, so a library sort cannot replace them.
struct Ranked final {
    double distance{};
    bool spatial{};
    std::size_t entry{};
};

// Positive when `a` belongs behind `b`: 2D before 3D and level with each other, 3D by distance, never level.
int compare_active(const Ranked& a, const Ranked& b) noexcept {
    if (!a.spatial || !b.spatial) return static_cast<int>(a.spatial) - static_cast<int>(b.spatial);
    return b.distance < a.distance ? 1 : -1;
}

void sort_ranked(std::vector<Ranked>& items) {
    constexpr std::size_t short_run = 8;
    const auto behind = [&items](const std::size_t a, const std::size_t b) { return compare_active(items[a], items[b]) > 0; };
    std::vector<std::pair<std::size_t, std::size_t>> runs; // half-open ranges still to order
    runs.emplace_back(std::size_t{0}, items.size());
    while (!runs.empty()) {
        const auto [first, end] = runs.back();
        runs.pop_back();
        if (end - first <= short_run) {
            // Short run: move the last-ranked item to the back, then shorten the run.
            for (std::size_t back = end; back > first + 1; --back) {
                std::size_t last_ranked = first;
                for (std::size_t index = first + 1; index < back; ++index) {
                    if (behind(index, last_ranked)) last_ranked = index;
                }
                std::swap(items[last_ranked], items[back - 1]);
            }
            continue;
        }
        // Long run: split around the middle one of the first, central and last items.
        const std::size_t last = end - 1;
        std::size_t pivot = first + (end - first) / 2;
        if (behind(first, pivot)) std::swap(items[first], items[pivot]);
        if (behind(first, last)) std::swap(items[first], items[last]);
        if (behind(pivot, last)) std::swap(items[pivot], items[last]);
        std::size_t low = first;
        std::size_t high = last;
        while (true) {
            do ++low; while (low < end && (low == pivot || !behind(low, pivot)));
            do --high; while (high > pivot && behind(high, pivot));
            if (high < low) break;
            std::swap(items[low], items[high]);
            if (pivot == high) pivot = low; // the pivot moved with the exchange
        }
        // Items level with the pivot next to the split need no further ordering.
        while (high > first && (high == pivot || compare_active(items[high], items[pivot]) == 0)) --high;
        if (first < high) runs.emplace_back(first, high + 1);
        if (low < last) runs.emplace_back(low, end);
    }
}

} // namespace

void EventQueue::sort_active(const Vec3& listener) {
    if (entries_.size() < 2) return;
    std::vector<Ranked> ranked;
    std::vector<std::list<Entry>::iterator> entries;
    ranked.reserve(entries_.size());
    entries.reserve(entries_.size());
    for (auto entry = entries_.begin(); entry != entries_.end(); ++entry) {
        const auto& voice = entry->request.voice;
        const bool spatial = voice.event->is_3d && voice.position;
        ranked.push_back({spatial ? squared(*voice.position, listener) : 0.0, spatial, entries.size()});
        entries.push_back(entry);
    }
    sort_ranked(ranked);
    for (const auto& item : ranked) entries_.splice(entries_.end(), entries_, entries[item.entry]);
}

std::vector<EventQueue::Chain> EventQueue::service(const double elapsed_ms, const bool paused,
    const Vec3& listener, Random& random, const SfxRegistry& registry, const Backend& backend) {
    sort_active(listener);
    std::vector<Chain> chains;
    bool active_order_dirty = true;
    for (auto& entry : entries_) {
        const auto* event = entry.request.voice.event;
        const bool spatial = event->is_3d && entry.request.voice.position;
        if (entry.stage == Stage::done || (paused && pauses_with_game(*event, spatial))) continue;
        const double delta = std::max(0.0, elapsed_ms);
        if (entry.fading) {
            entry.fade_remaining_ms = std::max(0.0, entry.fade_remaining_ms - delta);
            if (entry.fade_remaining_ms == 0.0 || (entry.voice && !backend.playing(*entry.voice))) {
                if (entry.voice) {
                    backend.stop(*entry.voice);
                    active_order_dirty = true;
                }
                entry.voice.reset();
                entry.stage = Stage::done;
            }
            continue;
        }
        if (entry.voice) {
            if (backend.playing(*entry.voice)) continue;
            backend.stop(*entry.voice);
            entry.voice.reset();
            active_order_dirty = true;
            entry.stage = entry.stage == Stage::pre ? Stage::main
                : entry.stage == Stage::main ? Stage::post : Stage::postdelay;
            if (entry.stage == Stage::postdelay) entry.delay_ms = entry.postdelay_ms;
            continue;
        }
        switch (entry.stage) {
        case Stage::initialize:
            entry.values.volume = random.between(event->min_volume, event->max_volume) / 100.0;
            entry.values.pan = random.between(event->min_pan, event->max_pan) / 100.0;
            entry.values.pitch = random.between(event->min_pitch, event->max_pitch) / 100.0;
            entry.delay_ms = random.between(event->min_predelay_ms, event->max_predelay_ms);
            entry.postdelay_ms = random.between(event->min_postdelay_ms, event->max_postdelay_ms);
            // SND-08: no authored pre sample means the next service starts main directly.
            entry.stage = entry.delay_ms > 0.0 ? Stage::predelay
                : event->pre_samples.empty() ? Stage::main : Stage::pre;
            break;
        case Stage::predelay:
            entry.delay_ms = std::max(0.0, entry.delay_ms - delta);
            if (entry.delay_ms == 0.0) entry.stage = event->pre_samples.empty() ? Stage::main : Stage::pre;
            break;
        case Stage::pre:
        case Stage::main:
        case Stage::post: {
            const auto& samples = entry.stage == Stage::pre ? event->pre_samples
                : entry.stage == Stage::main ? event->samples : event->post_samples;
            if (samples.empty()) {
                entry.stage = entry.stage == Stage::pre ? Stage::main
                    : entry.stage == Stage::main ? Stage::post : Stage::postdelay;
                if (entry.stage == Stage::postdelay) entry.delay_ms = entry.postdelay_ms;
                break;
            }
            if (!entry.sample_pending) {
                auto& cursors = cursors_[event];
                auto& cursor = entry.stage == Stage::pre ? cursors.pre : entry.stage == Stage::main ? cursors.main : cursors.post;
                const auto pick = event->play_sequentially ? cursor % samples.size()
                    : static_cast<std::size_t>(random.between(0, static_cast<int>(samples.size()) - 1));
                if (event->play_sequentially) cursor = (pick + 1) % samples.size();
                entry.values.sample = samples[pick];
                entry.values.admitted = true;
                entry.sample_pending = true;
            }
            const bool continuous = entry.stage == Stage::main && (event->play_count == -1 || entry.request.continuous_main);
            Sample selected{entry.handle, entry.request, entry.values, entry.stage, continuous};
            if (backend.ready && !backend.ready(selected)) break;
            entry.sample_pending = false;
            if (active_order_dirty) {
                active_order_.clear();
                for (const auto& active : entries_) {
                    if (active.voice) active_order_.push_back(*active.voice);
                }
                active_order_dirty = false;
            }
            selected.request.voice.active_order = active_order_;
            const auto start = backend.start(selected);
            if (start.stopped) {
                active_order_dirty = true;
                // SND-08/18: release the stolen slot, then complete its former event loop.
                for (auto& previous : entries_) {
                    if (previous.handle != entry.handle && previous.voice == start.stopped) {
                        previous.voice.reset();
                        previous.stage = previous.fading ? Stage::done : Stage::complete;
                    }
                }
            }
            if (start.result == Start::Result::playing) {
                entry.voice = start.voice;
                active_order_dirty = true;
            } else {
                // SND-08/09/18: admitted allocation failures retain completion and chain precedence.
                entry.stage = Stage::complete;
            }
            break;
        }
        case Stage::postdelay:
            entry.delay_ms = std::max(0.0, entry.delay_ms - delta);
            if (entry.delay_ms == 0.0) entry.stage = Stage::complete;
            break;
        case Stage::complete:
            ++entry.completed;
            ++completed_loops_;
            if (event->play_count == -1 || entry.completed < event->play_count) entry.stage = Stage::initialize;
            else {
                const auto* authored = registry.find(event->chained);
                const auto* chained = entry.chained && !entry.chained->is_3d ? entry.chained : authored;
                if (!event->is_3d && chained && !chained->is_3d) {
                    chains.push_back({chained, entry.request.attachment, chained == entry.chained, entry.attack});
                }
                entry.stage = Stage::done;
            }
            break;
        case Stage::done: break;
        }
    }
    std::erase_if(entries_, [this](const Entry& entry) {
        if (entry.stage != Stage::done) return false;
        handles_.erase(entry.handle);
        return true;
    });
    return chains;
}

void EventQueue::stop(const Handle handle, const Backend& backend, const double fade_seconds) {
    auto* entry = find(handle);
    if (!entry || entry->stage == Stage::done || entry->fading) return;
    entry->chained = nullptr;
    if (entry->voice && fade_seconds > 0.0) {
        entry->fading = true;
        entry->fade_ms = fade_seconds * 1000.0;
        entry->fade_remaining_ms = entry->fade_ms;
        if (backend.fading) backend.fading(*entry->voice);
    } else {
        if (entry->voice) backend.stop(*entry->voice);
        entry->voice.reset();
        entry->stage = Stage::done;
    }
}

void EventQueue::detach(const std::uint64_t source, const Backend& backend) {
    if (source == 0) return;
    for (auto& entry : entries_) {
        if (entry.chain_source == source) entry.chained = nullptr;
        if (entry.request.attachment != source) continue;
        if (entry.voice) backend.stop(*entry.voice);
        entry.voice.reset();
        entry.chained = nullptr;
        entry.stage = Stage::done;
    }
}

void EventQueue::set_position(const Handle handle, const Vec3& position) {
    if (auto* entry = find(handle)) entry->request.voice.position = position;
}

void EventQueue::chain(const Handle handle, const SfxEvent* event, const bool attack, const std::uint64_t source) {
    if (auto* entry = find(handle); entry && !entry->fading && entry->stage != Stage::done) {
        entry->chained = event;
        entry->attack = attack;
        entry->chain_source = source;
    }
}

void EventQueue::cancel_missing_chains(const std::function<bool(std::uint64_t)>& alive) {
    for (auto& entry : entries_) {
        if (entry.chained && entry.chain_source != 0 && !alive(entry.chain_source)) entry.chained = nullptr;
    }
}

bool EventQueue::active(const Handle handle) const {
    const auto found = handles_.find(handle);
    return found != handles_.end() && found->second->stage != Stage::done;
}

double EventQueue::fade(const Handle handle) const {
    const auto found = handles_.find(handle);
    if (found == handles_.end()) return 0.0;
    const auto& entry = *found->second;
    return entry.fading ? entry.fade_remaining_ms / entry.fade_ms : 1.0;
}

const SfxEvent* Voices::playing(const std::size_t voice) const {
    return voice < voices_.size() ? voices_[voice].event : nullptr;
}

std::size_t Voices::playing_count() const {
    return static_cast<std::size_t>(
        std::count_if(voices_.begin(), voices_.end(), [](const Voice& voice) { return voice.event != nullptr; }));
}

std::optional<std::size_t> speaker(const std::span<const RankedUnit> units, const std::span<const std::string> rankings) {
    std::optional<std::size_t> best;
    int best_category = -1;
    int best_ranking = -1;
    for (const RankedUnit& unit : units) {
        int category = -1;
        for (std::size_t index = 0; index < rankings.size() && category < 0; ++index) {
            for (const std::string& name : unit.categories) {
                if (equals(name, rankings[index])) {
                    category = static_cast<int>(index);
                    break;
                }
            }
        }
        if (category < 0) continue;
        const int ranking = unit.ranking.value_or(25);
        // BA-20: a better category wins; otherwise a lower
        // Ranking_In_Category wins whatever its category (FoC's rule as written).
        if (best_category == -1 || category < best_category) {
            best_category = category;
            best_ranking = ranking;
            best = unit.index;
        } else if (best_ranking == -1 || ranking < best_ranking) {
            best_ranking = ranking;
            best = unit.index;
        }
    }
    return best;
}

MusicEvent parse_music_event(const std::string_view name, const std::span<const Field> fields) {
    MusicEvent event;
    // Only absent tags use the event defaults. An unreadable fade keeps the last
    // authored value for that tag, or zero if none has parsed yet.
    double fade_in = 0.0;
    double fade_out_previous = 0.0;
    event.name = std::string(name);
    for (const auto& [tag, raw] : fields) {
        const std::string_view value = trim(raw);
        const std::string key = upper(tag);
        if (key == "FILES") event.files = split_list(value);
        else if (key == "VOLUME_PERCENT") {
            if (const auto parsed = leading_integer(value)) event.volume = std::clamp(*parsed, 0, 100) / 100.0;
        } else if (key == "FADE_IN_SECONDS") {
            if (const auto parsed = number(value)) fade_in = std::max(0.0, *parsed);
            event.fade_in_seconds = fade_in;
        } else if (key == "FADE_OUT_PREVIOUS_SECONDS") {
            if (const auto parsed = number(value)) fade_out_previous = std::max(0.0, *parsed);
            event.fade_out_previous_seconds = fade_out_previous;
        } else if (key == "LOOP") {
            event.loop = boolean(value).value_or(false);
        } else if (key == "MSS_INTERNAL_LOOP") {
            event.internal_loop = boolean(value).value_or(false);
        }
    }
    return event;
}

LandMusicLists land_music_lists(const std::span<const Field> fields, const std::string_view environment) {
    std::vector<LandMusicLists> lists;
    for (const auto& [key, raw] : fields) {
        const bool ambient = equals(key, "Music_Event_List_Ambient");
        if (!ambient && !equals(key, "Music_Event_List_Battle")) continue;
        const auto row = split_list(raw);
        if (row.size() != 2 || equals(row[0], "Space") || equals(row[0], "Galactic")) continue;
        auto found = std::find_if(lists.begin(), lists.end(), [&](const auto& list) { return equals(list.environment, row[0]); });
        if (found == lists.end()) {
            lists.emplace_back().environment = row[0];
            found = lists.end() - 1;
        }
        (ambient ? found->ambient : found->battle).push_back(row[1]);
    }
    if (lists.empty()) return {};
    for (const auto& list : lists) if (equals(list.environment, trim(environment))) return list;
    for (const auto& list : lists) if (equals(list.environment, "Land")) return list;
    // The viewer does not decode a separate terrain enum. Keep a coherent
    // authored pair in source order instead of mixing unrelated environments.
    auto chosen = std::find_if(lists.begin(), lists.end(), [](const auto& list) {
        return !list.ambient.empty() && !list.battle.empty();
    });
    if (chosen == lists.end()) chosen = lists.begin();
    chosen->fallback = true;
    return *chosen;
}

std::string tactical_music_event(const std::span<const Field> fields, const bool won,
                                 const std::string_view opposing_faction) {
    const std::string_view key = won ? "Music_Event_Tactical_Win" : "Music_Event_Tactical_Lose";
    const std::string override_key = std::string(key) + "_Vs_Faction";
    std::string fallback;
    for (const auto& [name, value] : fields) {
        if (equals(name, key)) fallback = trim(value);
        if (!equals(name, override_key)) continue;
        const auto comma = value.find(',');
        if (comma != std::string::npos && equals(trim(std::string_view(value).substr(0, comma)), opposing_faction)) {
            return std::string(trim(std::string_view(value).substr(comma + 1)));
        }
    }
    return fallback;
}

void MusicFade::begin(const double seconds) {
    ending = false;
    level = seconds > 0.0 ? 0.0 : 1.0;
    slope = seconds > 0.0 ? 1.0 / seconds : 0.0;
}

void MusicFade::retire(const double seconds) {
    ending = true;
    slope = seconds > 0.0 ? -level / seconds : 0.0;
    if (seconds <= 0.0) level = 0.0; // finite immediate policy; SND-U02 acoustic edge unverified
}

void MusicFade::advance(const double seconds) {
    level = std::clamp(level + slope * std::max(0.0, seconds), 0.0, 1.0);
    if (level == (ending ? 0.0 : 1.0)) slope = 0.0;
}

MusicDirector::MusicDirector(std::vector<const MusicEvent*> ambient, std::vector<const MusicEvent*> battle,
                             const std::uint64_t peace_ticks)
    : ambient_(std::move(ambient)), battle_(std::move(battle)), peace_ticks_(peace_ticks) {}

std::optional<MusicDirector::Cue> MusicDirector::start(const Mode mode, Random& random) {
    const std::vector<const MusicEvent*>& list = mode == Mode::battle ? battle_ : ambient_;
    mode_ = mode;
    if (list.empty()) {
        current_ = nullptr;
        return std::nullopt;
    }
    const MusicEvent* chosen = list[static_cast<std::size_t>(random.between(0, static_cast<int>(list.size()) - 1))];
    // BA-40: the same event already playing goes on.
    if (chosen == current_) return std::nullopt;
    current_ = chosen;
    if (chosen->files.empty()) return std::nullopt;
    std::size_t& next = next_file_[chosen];
    const std::size_t index = next % chosen->files.size();
    next = (index + 1) % chosen->files.size();
    return Cue{chosen, chosen->files[index], mode};
}

std::string MusicDirector::next_file(const MusicEvent& event) const {
    if (event.files.empty()) return {};
    const auto next = next_file_.find(&event);
    return event.files[next == next_file_.end() ? 0U : next->second % event.files.size()];
}

std::optional<MusicDirector::Cue> MusicDirector::begin(Random& random) {
    quiet_ = 0;
    return start(Mode::ambient, random);
}

std::optional<MusicDirector::Cue> MusicDirector::tick(const bool attack, Random& random) {
    std::optional<Cue> cue;
    // BA-43: the quiet count grows each frame; in battle it ends the battle
    // music once it reaches the peace time.
    ++quiet_;
    // BA-46, OPC-21: the super weapon's music and a script's music hold against the quiet count and the shots.
    if (mode_ == Mode::superweapon || mode_ == Mode::script) return cue;
    if (mode_ == Mode::battle && quiet_ >= peace_ticks_) cue = start(Mode::ambient, random);
    // BA-42: battle music unless it plays; the quiet count restarts.
    if (attack) {
        if (mode_ != Mode::battle) cue = start(Mode::battle, random);
        quiet_ = 0;
    }
    return cue;
}

std::optional<MusicDirector::Cue> MusicDirector::track_ended(Random& random) {
    if (mode_ == Mode::superweapon && (current_ == nullptr || !current_->loop)) {
        // BA-46: the activation track is over: the faction's super weapon battle music takes over; when that track
        // ends in turn (it does not loop), the music goes on the way battle music does, from the battle playlist,
        // and never ends in silence. The mode stays, so the quiet count and the shots still do not pick the music.
        const MusicEvent* event = nullptr;
        if (superweapon_activation_) {
            superweapon_activation_ = false;
            event = superweapon_battle_;
        }
        if ((event == nullptr || event->files.empty()) && !battle_.empty()) {
            event = battle_[static_cast<std::size_t>(random.between(0, static_cast<int>(battle_.size()) - 1))];
        }
        if (event == nullptr || event->files.empty()) event = superweapon_battle_; // no playlist: repeat the battle track
        if (event == nullptr || event->files.empty()) {
            current_ = nullptr;
            return std::nullopt;
        }
        current_ = event;
        auto& next = next_file_[event];
        const auto index = next % event->files.size();
        next = (index + 1) % event->files.size();
        return Cue{event, event->files[index], mode_};
    }
    if (current_ == nullptr || !current_->loop || current_->files.empty()) {
        current_ = nullptr;
        if (mode_ == Mode::script) mode_ = Mode::none;
        return std::nullopt;
    }
    std::size_t& next = next_file_[current_];
    const std::size_t index = next % current_->files.size();
    next = (index + 1) % current_->files.size();
    return Cue{current_, current_->files[index], mode_};
}

std::optional<MusicDirector::Cue> MusicDirector::script(const MusicEvent* event) {
    if (event == nullptr || event->files.empty()) return std::nullopt;
    mode_ = Mode::script;
    superweapon_activation_ = false;
    superweapon_battle_ = nullptr;
    current_ = event;
    auto& next = next_file_[event];
    const auto index = next % event->files.size();
    next = (index + 1) % event->files.size();
    return Cue{event, event->files[index], Mode::script};
}

void MusicDirector::stop() noexcept {
    mode_ = Mode::none;
    current_ = nullptr;
    superweapon_activation_ = false;
    superweapon_battle_ = nullptr;
}

std::optional<MusicDirector::Cue> MusicDirector::resume(Random& random) {
    superweapon_activation_ = false;
    superweapon_battle_ = nullptr;
    quiet_ = 0;
    return start(Mode::ambient, random);
}

std::optional<MusicDirector::Cue> MusicDirector::result(const bool exact_local_winner, const MusicEvent* event) {
    const Mode mode = exact_local_winner ? Mode::victory : Mode::defeat;
    if (mode_ == mode || event == nullptr || event->files.empty()) return std::nullopt;
    mode_ = mode;
    if (current_ == event) return std::nullopt;
    current_ = event;
    auto& next = next_file_[event];
    const auto index = next % event->files.size();
    next = (index + 1) % event->files.size();
    return Cue{event, event->files[index], mode};
}

std::optional<MusicDirector::Cue> MusicDirector::superweapon(const MusicEvent* activation, const MusicEvent* battle_event) {
    if (mode_ == Mode::superweapon || mode_ == Mode::victory || mode_ == Mode::defeat) return std::nullopt;
    if (activation == nullptr || activation->files.empty()) return std::nullopt;
    mode_ = Mode::superweapon;
    superweapon_activation_ = true;
    superweapon_battle_ = battle_event;
    quiet_ = 0;
    current_ = activation;
    auto& next = next_file_[activation];
    const auto index = next % activation->files.size();
    next = (index + 1) % activation->files.size();
    return Cue{activation, activation->files[index], Mode::superweapon};
}

std::optional<ScriptAudioCall> parse_script_audio_call(const std::string_view name, const std::span<const std::string> words) {
    using Kind = ScriptAudioCall::Kind;
    const auto number = [](const std::string& text, std::uint64_t& value) {
        const auto result = std::from_chars(text.data(), text.data() + text.size(), value);
        return result.ec == std::errc{} && result.ptr == text.data() + text.size();
    };
    ScriptAudioCall call;
    const auto bare = [&](const Kind kind) -> std::optional<ScriptAudioCall> {
        if (!words.empty()) return std::nullopt;
        call.kind = kind;
        return call;
    };
    const auto flag = [&](const Kind kind) -> std::optional<ScriptAudioCall> {
        if (words.size() != 1 || (words[0] != "0" && words[0] != "1")) return std::nullopt;
        call.kind = kind;
        call.flag = words[0] == "1";
        return call;
    };
    if (name == "Stop_SFX_Event") {
        // Words: the event, the object ID, and the fade-out as the bits of its number when given.
        if (words.size() < 2 || words.size() > 3 || !number(words[1], call.object)) return std::nullopt;
        if (words.size() == 3) {
            std::uint64_t bits{};
            if (!number(words[2], bits)) return std::nullopt;
            const double seconds = std::bit_cast<double>(bits);
            if (!std::isfinite(seconds)) return std::nullopt;
            call.fade_seconds = std::max(0.0, seconds);
        }
        call.kind = Kind::stop_sfx;
        call.event = words[0];
        return call;
    }
    if (name == "Play_Music") {
        if (words.size() != 1) return std::nullopt;
        call.kind = Kind::play_music;
        call.event = words[0];
        return call;
    }
    if (name == "Stop_All_Music") return bare(Kind::stop_all_music);
    if (name == "Resume_Mode_Based_Music") return bare(Kind::resume_music);
    if (name == "Stop_All_Speech") return bare(Kind::stop_all_speech);
    if (name == "Master_Volume_Restore") return bare(Kind::master_volume_restore);
    if (name == "Weather_Audio_Pause") return flag(Kind::weather_audio_pause);
    if (name == "Allow_Localized_SFX" || name == "SFXManager.Allow_Localized_SFXEvents") return flag(Kind::allow_localized);
    if (name == "SFXManager.Allow_Unit_Reponse_VO") return flag(Kind::allow_unit_response);
    if (name == "SFXManager.Allow_HUD_VO") return flag(Kind::allow_hud);
    if (name == "SFXManager.Allow_Ambient_VO") return flag(Kind::allow_ambient);
    if (name == "SFXManager.Allow_Enemy_Sighted_VO") return flag(Kind::allow_enemy_sighted);
    return std::nullopt;
}

bool ScriptSoundSwitches::apply(const ScriptAudioCall& call) noexcept {
    using Kind = ScriptAudioCall::Kind;
    switch (call.kind) {
    case Kind::allow_localized: localized = call.flag; return true;
    case Kind::allow_unit_response: unit_response = call.flag; return true;
    case Kind::allow_hud: hud = call.flag; return true;
    case Kind::allow_ambient: ambient = call.flag; return true;
    default: return false;
    }
}

bool ScriptSoundSwitches::allows(const SfxEvent& event) const noexcept {
    return (localized || !event.localized) && (unit_response || !event.unit_response_vo) && (hud || !event.hud_vo)
        && (ambient || !event.ambient_vo);
}

} // namespace eawr::presentation::audio
