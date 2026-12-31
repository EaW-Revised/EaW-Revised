// Render profile selection (#184, apps/viewer/src/render_profile.hpp).

#include "../../support/self_test.hpp"
#include "../../support/check.hpp"
#include "battle_memory.hpp"
#include "render_profile.hpp"
#include "resize_settle.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdlib>
#include <iostream>
#include <string_view>

namespace {

using eawr::presentation::godot_backend::AaOverride;
using eawr::presentation::godot_backend::default_render_profile;
using eawr::presentation::godot_backend::effective_render_settings;
using eawr::presentation::godot_backend::EvidenceRun;
using eawr::presentation::godot_backend::galactic_layer_takes_render_profile;
using eawr::presentation::godot_backend::is_evidence_run;
using eawr::presentation::godot_backend::parse_aa_override;
using eawr::presentation::godot_backend::RenderScene;
using eawr::presentation::godot_backend::parse_render_profile;
using eawr::presentation::godot_backend::render_profile_name;
using eawr::presentation::godot_backend::render_settings;
using eawr::presentation::godot_backend::startup_render_profile;
using eawr::presentation::godot_backend::RenderProfile;
using eawr::presentation::godot_backend::RenderProfileRun;
using eawr::presentation::godot_backend::RenderSettings;
using eawr::presentation::godot_backend::attract_held;
using eawr::presentation::godot_backend::LayerResizeStagger;
using eawr::presentation::godot_backend::ResizeSettle;
using eawr::presentation::godot_backend::text_hold_step;
using eawr::presentation::godot_backend::TextHoldStep;

eawr::testing::Checker local_checker;
int& failures = local_checker.failures;

void check(const bool condition, const std::string_view message) {
    if (condition) return;
    local_checker.check_before_print(condition, message, std::cerr, "FAIL: ");
}

void aa_levels_switch_and_budget() {
    using namespace eawr::presentation::godot_backend;
    constexpr auto raw_aa = effective_render_settings(RenderProfile::medium, RenderScene::general,
        *parse_aa_switch("msaa=8,ss=2,smaa=1"));
    check(raw_aa == RenderSettings{8, true, 16, 2.0F}, "raw switch still permits 8x MSAA with SS2 and SMAA");
    constexpr std::array expected{RenderSettings{0, false, 0, 1.0F}, RenderSettings{2, false, 16, 1.0F},
        RenderSettings{4, true, 16, 1.0F}, RenderSettings{8, true, 16, 1.0F}};
    check(aa_slider_profiles.size() == 4, "slider has exactly four steps");
    check(parse_render_profile("max") == RenderProfile::high, "removed Max resolves to High");
    check(profile_text_supersampling("max") == 2.0F, "removed Max keeps 2x supersampling");
    check(!profile_text_supersampling("high"), "other profile names leave supersampling to the saved choice");
    for (std::size_t i = 0; i < aa_slider_profiles.size(); ++i) {
        const auto profile = aa_slider_profiles[i];
        check(render_settings(profile) == expected[i], "four level settings match the owner table");
        check(render_settings(profile, RenderScene::space_battle) == expected[i], "explicit levels hold in space");
        check(aa_slider_index(profile) == static_cast<int>(i), "slider index round trip");
        check(parse_render_profile(render_profile_name(profile)) == profile, "level name round trip");
    }
    for (const auto profile : aa_slider_profiles) {
        for (const float ss : {1.0F, 1.5F, 2.0F}) {
            const auto settings = effective_render_settings(profile, RenderScene::general, {}, ss);
            check(settings.supersampling == ss, "supersampling applies independently of AA including Off");
            check(settings.msaa_samples == render_settings(profile).msaa_samples
                && settings.smaa == render_settings(profile).smaa, "supersampling does not change AA");
            const auto forced = effective_render_settings(profile, RenderScene::space_battle,
                *parse_aa_switch("ss=1.5"), ss);
            check(forced.supersampling == 1.5F, "raw SS override wins over saved supersampling");
        }
    }
    check(player_default_render_profile == RenderProfile::medium, "fresh player default is Medium");
    check(parse_aa_switch("msaa=8,ss=2,smaa=1") == AaOverride{8U, true, 2.0F}, "complete switch");
    check(parse_aa_switch("smaa=0,msaa=0,ss=1.5") == AaOverride{0U, false, 1.5F}, "order and zero values");
    check(parse_aa_switch("ss=2") == AaOverride{std::nullopt, std::nullopt, 2.0F}, "SS subset");
    check(parse_aa_switch("msaa=2") == AaOverride{2U, std::nullopt}, "MSAA subset");
    check(parse_aa_switch("smaa=0") == AaOverride{std::nullopt, false}, "SMAA subset");
    for (const std::string_view bad : {"", "msaa=", "msaa=3", "msaa=16", "ss=0", "ss=nan", "ss=inf",
        "ss=1.25", "ss=3", "smaa=on", "smaa=2", "x=1", "ss=2,", ",ss=2", "ss=2,,smaa=1",
        "msaa=2,msaa=4", "smaa=0,smaa=1", "ss=1,ss=2", "ss=2=1", " ss=2"})
        check(!parse_aa_switch(bad), "malformed combined switch rejected");
    check(effective_render_settings(RenderProfile::retail, RenderScene::general, *parse_aa_switch("ss=2"))
        == RenderSettings{0, false, 16, 2.0F}, "SS override enables aniso even over Off");
    check(effective_render_settings(RenderProfile::medium, RenderScene::space_battle, *parse_aa_switch("msaa=2"))
        == RenderSettings{2, true, 16, 1.0F}, "subset preserves other settings over a later level change");
    check(effective_render_settings(RenderProfile::medium, RenderScene::general, *parse_aa_switch("msaa=0,smaa=0"))
        == RenderSettings{0, false, 0, 1.0F}, "all-AA-off override also disables anisotropy");
    constexpr std::uint64_t gib = 1024ULL * 1024 * 1024;
    struct Case final { std::uint64_t memory_gib; std::uint32_t width, height; float ss; std::uint64_t bytes; };
    constexpr std::array cases{
        Case{4, 1920, 1080, 2.0F, 1210982400}, Case{4, 2560, 1440, 1.5F, 1223884800},
        Case{4, 3440, 1440, 1.0F, 752947200}, Case{4, 3840, 2160, 1.0F, 1260748800},
        Case{8, 1920, 1080, 2.0F, 1210982400}, Case{8, 2560, 1440, 2.0F, 2152857600},
        Case{8, 3440, 1440, 2.0F, 2892902400}, Case{8, 3840, 2160, 1.5F, 2753740800},
        Case{24, 1920, 1080, 2.0F, 1210982400}, Case{24, 2560, 1440, 2.0F, 2152857600},
        Case{24, 3440, 1440, 2.0F, 2892902400}, Case{24, 3840, 2160, 2.0F, 4843929600}};
    for (const auto& item : cases) {
        const auto decision = budgeted_render_settings(raw_aa, item.width, item.height,
            item.memory_gib * gib);
        check(decision.settings.supersampling == item.ss && decision.settings.msaa_samples == 8,
              "4/8/24 GiB matrix steps SS down before MSAA");
        check(decision.estimated_bytes == item.bytes, "matrix target bytes include HDR, depth, resolve and SMAA");
        check(decision.fits && decision.estimated_bytes <= decision.limit_bytes, "matrix fits <=35% of device memory");
        check(decision.limit_bytes == item.memory_gib * gib * 35 / 100, "allowance is 35% without integer overflow");
    }
    const auto shared = budgeted_render_settings(raw_aa, 3840, 2160, 4 * gib, 2);
    check(shared.settings.supersampling == 1.0F && shared.settings.msaa_samples == 2,
          "root and full-size subviewport share the allowance; MSAA falls after SS reaches native");
    check(shared.estimated_bytes == 663552000 && shared.estimated_bytes * 2 <= 4 * gib * 35 / 100,
          "registered targets do not each spend 35% independently");
    const auto pressure = budgeted_render_settings(raw_aa, 2560, 1440,
        24 * gib, 1, 4 * gib);
    check(pressure.settings.supersampling == 1.5F, "smaller reported process budget wins over heap capacity");
    const auto previous = aa_target_bytes(raw_aa, 1920, 1080);
    const auto transition = budgeted_render_settings(raw_aa, 2560, 1440,
        24 * gib, 1, 8 * gib, previous);
    check(transition.settings.supersampling == 1.5F && transition.fits
        && transition.transient_bytes == previous + transition.estimated_bytes
        && transition.transient_bytes <= transition.limit_bytes,
        "live resize counts old plus new targets against the current process budget before allocating");
    const auto unknown = budgeted_render_settings(raw_aa, 2560, 1440, 0);
    check(unknown.settings.supersampling == 1.0F && unknown.limit_bytes == 0 && unknown.clamped,
          "unknown VRAM disables supersampling above 1080p");
    check(budgeted_render_settings(raw_aa, 1920, 1080, 0).settings.supersampling == 2.0F,
          "unknown VRAM fallback threshold includes 1080p");
    check(budgeted_render_settings(raw_aa, 0, 0, 4 * gib).settings.supersampling == 1.0F,
          "unallocated viewport does not request supersampling");
    check(!budgeted_render_settings(raw_aa, 16384, 16384, 4 * gib).fits,
          "unavoidable native target over-budget condition is reported, not disguised as safe");
    check(aa_target_bytes(raw_aa, 0xffffffffU, 0xffffffffU)
              == std::numeric_limits<std::uint64_t>::max(), "estimate saturates instead of wrapping");
    const auto off = budgeted_render_settings(render_settings(RenderProfile::retail), 2560, 1440, 4 * gib);
    check(off.settings == render_settings(RenderProfile::retail), "Off stays off under the budget model");
    check(clamped_supersampling(2.0F, 6000, 100) == 1.0F, "dimension guard remains independent of VRAM");
}

// Uses the same stateful allocation apply function as the Godot viewport wrapper, with a known sample.
void resize_recovers_the_steady_level() {
    using namespace eawr::presentation::godot_backend;
    constexpr std::uint64_t gib = 1024ULL * 1024 * 1024;
    const auto requested = effective_render_settings(RenderProfile::medium, RenderScene::general,
        *parse_aa_switch("msaa=8,ss=2,smaa=1"));
    AaViewportState state{};
    auto current = apply_render_state(state, requested, {}, 1920, 1080, 8 * gib, 0, 1, 8 * gib).settings;
    check(current == requested && !state.recover, "8 GiB initial 1080p raw AA uses SS2");
    const auto old_bytes = state.decision.estimated_bytes;
    const auto bridge = apply_render_state(state, requested, current, 2560, 1440, 8 * gib, 1, 1, 8 * gib);
    check(state.steady.settings == requested && state.steady.previous_bytes == 0,
        "a resize retains the steady SS2 goal independently of the transient decision");
    check(state.recover && bridge.settings.supersampling == 1.0F && bridge.fits
        && bridge.previous_bytes == old_bytes && bridge.transient_bytes == old_bytes + bridge.estimated_bytes,
        "a safe bridge fits beside the old targets before replacement");
    check(bridge.estimated_bytes + state.steady.estimated_bytes <= bridge.limit_bytes,
        "the bridge also reserves room for the following steady replacement");
    current = bridge.settings;
    auto repartitioned = state;
    const auto smaller_share = apply_render_state(repartitioned, requested, current, 2560, 1440,
        8 * gib, 1, 2, 8 * gib);
    check(smaller_share.viewport_count == 2 && smaller_share.limit_bytes == bridge.limit_bytes / 2,
        "a same-frame registration change recomputes the allowance instead of retaining an obsolete bridge");
    const auto same_frame = apply_render_state(state, requested, current, 2560, 1440, 8 * gib, 1, 1, 8 * gib);
    check(same_frame.settings == current && state.recover, "repeated applies cannot retire a bridge before it renders");
    const auto recovered = apply_render_state(state, requested, current, 2560, 1440, 8 * gib, 2, 1, 8 * gib);
    check(recovered.settings == requested && recovered.fits && !state.recover,
        "the next frame recovers 1440p raw AA to SS2 without another allocation spike");
    check(recovered.previous_bytes == bridge.estimated_bytes
        && recovered.transient_bytes == bridge.estimated_bytes + recovered.estimated_bytes
        && recovered.transient_bytes <= recovered.limit_bytes, "recovery counts bridge plus steady targets");
    const auto stable = apply_render_state(state, requested, recovered.settings, 2560, 1440, 8 * gib, 3, 1, 8 * gib);
    check(stable.settings == requested && stable.previous_bytes == 0 && !state.recover,
        "settled applies stay at the recovered steady level");

    // Another viewport goes and leaves a larger share. High would fit now, but not beside the old targets, not even
    // through a bridge: the level that is there stays.
    const auto high = effective_render_settings(RenderProfile::high, RenderScene::general);
    const auto low = effective_render_settings(RenderProfile::low, RenderScene::general);
    AaViewportState shared{};
    const auto loading = apply_render_state(shared, high, {}, 3840, 2160, 8 * gib, 0, 3, 8 * gib);
    check(loading.settings.msaa_samples == 4 && loading.fits, "a third of 8 GiB's allowance holds 4x at 4K");
    const auto alone = apply_render_state(shared, high, loading.settings, 3840, 2160, 8 * gib, 1, 2, 8 * gib);
    check(shared.steady.settings == high && alone.settings == loading.settings && !shared.recover && alone.fits,
        "without a way up nothing is taken away");
    const auto lowered = apply_render_state(shared, low, alone.settings, 3840, 2160, 8 * gib, 2, 2, 8 * gib);
    check(lowered.settings == low, "a lower choice still lowers");
    // Low with SS1.5 costs less than High without it, but the player has just turned supersampling off.
    const auto low_ss = effective_render_settings(RenderProfile::low, RenderScene::general, {}, 1.5F);
    AaViewportState swapped{};
    const auto before = apply_render_state(swapped, low_ss, {}, 3840, 2160, 8 * gib, 0, 2, 8 * gib);
    const auto after = apply_render_state(swapped, high, before.settings, 3840, 2160, 8 * gib, 1, 2, 8 * gib);
    check(before.settings == low_ss && before.estimated_bytes < swapped.steady.estimated_bytes
            && after.settings.supersampling == 1.0F && after.fits,
        "a cheaper level is not kept when the player has lowered a part of it");
}

void settings_follow_the_owner_decision() {
    check(render_settings(RenderProfile::retail) == RenderSettings{0, false, 0},
          "retail has no MSAA, no screen-space AA and no anisotropic filtering");
    check(render_settings(RenderProfile::enhanced) == RenderSettings{4, true, 16},
          "enhanced is 4x MSAA, SMAA and 16x anisotropic filtering");
}

// #6972 (owner decision): a space battle keeps the profile's own SMAA, like every other scene.
void space_battle_keeps_the_profile_smaa() {
    check(render_settings(RenderProfile::enhanced, RenderScene::space_battle) == RenderSettings{4, true, 16},
          "enhanced in a space battle keeps 4x MSAA, SMAA and 16x anisotropy");
    check(render_settings(RenderProfile::retail, RenderScene::space_battle) == RenderSettings{0, false, 0},
          "retail has no SMAA anywhere");
    for (const auto profile : {RenderProfile::retail, RenderProfile::enhanced}) {
        check(render_settings(profile, RenderScene::general) == render_settings(profile),
              "the general scene (menu, attract, land, galactic) is the profile");
        check(render_settings(profile, RenderScene::space_battle) == render_settings(profile),
              "the space battle scene is the profile");
    }
    // The options screen and options mode re-apply through the same function: whatever profile they pick,
    // the space battle result is that profile's own settings.
    for (const auto profile : {RenderProfile::retail, RenderProfile::enhanced}) {
        check(effective_render_settings(profile, RenderScene::space_battle) == render_settings(profile),
              "a re-apply in a space battle gives the profile's settings");
        check(effective_render_settings(profile, RenderScene::general) == render_settings(profile),
              "without an override the effective settings are the profile's");
    }
}

void evidence_override_wins_over_the_profile() {
    check(parse_aa_override("", "") == AaOverride{}, "no flag leaves the profile alone");
    check(parse_aa_override("4", "") == AaOverride{4U, std::nullopt}, "--eawr-msaa 4");
    check(parse_aa_override("", "on") == AaOverride{std::nullopt, true}, "--eawr-smaa on");
    check(parse_aa_override("0", "off") == AaOverride{0U, false}, "--eawr-msaa 0 --eawr-smaa off");
    for (const std::string_view bad : {"1", "16", "x", "04"}) check(!parse_aa_override(bad, ""), "msaa outside 0|2|4|8");
    for (const std::string_view bad : {"ON", "1", "true"}) check(!parse_aa_override("", bad), "smaa outside on|off");
    check(effective_render_settings(RenderProfile::retail, RenderScene::space_battle, AaOverride{std::nullopt, true})
              == RenderSettings{0, true, 16},
          "--eawr-smaa on enables SMAA and enabled-AA anisotropy in a space battle");
    check(effective_render_settings(RenderProfile::enhanced, RenderScene::space_battle, AaOverride{std::nullopt, false})
              == RenderSettings{4, false, 16},
          "--eawr-smaa off replaces the profile's SMAA in a space battle (the evidence pair)");
    check(effective_render_settings(RenderProfile::enhanced, RenderScene::general, AaOverride{2U, false})
              == RenderSettings{2, false, 16},
          "an override replaces only the field it names");
}

void names_round_trip() {
    for (const RenderProfile profile : {RenderProfile::retail, RenderProfile::enhanced}) {
        check(parse_render_profile(render_profile_name(profile)) == profile, "a profile name parses back");
    }
    for (const std::string_view bad : {"", "Retail", "ENHANCED", "off", "retail "}) {
        check(!parse_render_profile(bad), "only the exact lower-case names parse");
    }
}

void shadow_budgets_are_bounded_and_ordered() {
    using eawr::presentation::godot_backend::shadow_settings;
    for (const auto profile : {RenderProfile::retail, RenderProfile::enhanced}) {
        for (const bool space : {false, true}) {
            const auto settings = shadow_settings(profile, space);
            float previous = 0.0F;
            for (const float split : settings.split_offsets) {
                check(split > previous && split < 1.0F, "cascades have increasing nonempty depth intervals");
                previous = split;
            }
            check(settings.max_distance >= 4096.0F && settings.max_distance <= 8192.0F,
                  "tactical reach stays within the fixed land/space budget");
            check(settings.atlas_size <= 8192 && settings.atlas_size >= 4096,
                  "atlas stays within the supported GPU budget");
        }
    }
    check(shadow_settings(RenderProfile::enhanced, false).atlas_size
              > shadow_settings(RenderProfile::retail, false).atlas_size,
          "enhanced spends more texels on shadow edges");
    for (const auto profile : {RenderProfile::retail, RenderProfile::enhanced}) {
        const auto land = shadow_settings(profile, false);
        const auto space = shadow_settings(profile, true);
        for (std::size_t split = 0; split < land.split_offsets.size(); ++split) {
            check(land.split_offsets[split] * land.max_distance
                      == space.split_offsets[split] * space.max_distance,
                  "space's far reach must not enlarge the three near cascades");
        }
    }
}

RenderProfileRun run(const bool interactive, const bool self_test, const bool capture, const bool resize_test,
                     const bool launcher_start = false) {
    return RenderProfileRun{.interactive = interactive, .launcher_start = launcher_start, .self_test = self_test,
        .capture = capture, .resize_test = resize_test};
}

void only_a_players_live_view_uses_the_default() {
    check(default_render_profile(run(true, false, false, false)) == RenderProfile::medium,
          "an interactive run without capture or test is a player's view");
    check(default_render_profile(run(false, false, false, false)) == RenderProfile::retail,
          "a fixed run keeps the retail look");
    check(default_render_profile(run(false, false, true, false)) == RenderProfile::retail,
          "a capture keeps the retail look");
    check(default_render_profile(run(true, true, false, false)) == RenderProfile::retail,
          "a camera self-test keeps the retail look");
    check(default_render_profile(run(true, false, true, false)) == RenderProfile::retail,
          "a capture-locked interactive run keeps the retail look");
    check(default_render_profile(run(true, false, false, true)) == RenderProfile::retail,
          "a window-resize test keeps the retail look");
    // The launcher's player start (--eawr-launcher-start): a player's view, unless a capture or a test is asked.
    check(default_render_profile(run(false, false, false, false, true)) == RenderProfile::medium,
          "a launcher start is a player's view (the front end the player launches)");
    check(default_render_profile(run(false, false, true, false, true)) == RenderProfile::retail,
          "a launcher start with a capture keeps the retail look");
    check(default_render_profile(run(false, true, false, false, true)) == RenderProfile::retail,
          "a launcher start with a camera self-test keeps the retail look");
    check(default_render_profile(run(false, false, false, true, true)) == RenderProfile::retail,
          "a launcher start with a window-resize test keeps the retail look");
    check(default_render_profile(run(false, false, false, false, false)) == RenderProfile::retail,
          "the front end without the launcher marker (evidence and preview runs) keeps the retail look");
}

// The start decision: which runs read the saved settings, and which profile a start applies.
void the_start_decision_matrix() {
    const RenderProfileRun player_launch{.launcher_start = true};
    const RenderProfileRun front_end{};
    const RenderProfileRun interactive{.interactive = true};
    const RenderProfileRun capture{.launcher_start = true, .capture = true};
    const RenderProfileRun self_test{.interactive = true, .self_test = true};
    const RenderProfileRun resize{.launcher_start = true, .resize_test = true};
    const std::optional<RenderProfile> none;
    const auto retail = std::optional<RenderProfile>{RenderProfile::retail};
    const auto enhanced = std::optional<RenderProfile>{RenderProfile::enhanced};

    // Saved automatic (no saved profile) or no file: the run's default.
    check(startup_render_profile(none, none, player_launch) == RenderProfile::medium,
          "launcher start + absent or automatic AA -> Medium");
    check(startup_render_profile(none, none, front_end) == RenderProfile::retail,
          "a front-end preview run without the marker -> retail");
    check(startup_render_profile(none, none, interactive) == RenderProfile::medium, "interactive -> Medium");
    check(startup_render_profile(none, none, capture) == RenderProfile::retail, "launcher start + capture -> retail");
    check(startup_render_profile(none, none, self_test) == RenderProfile::retail, "self-test -> retail");
    check(startup_render_profile(none, none, resize) == RenderProfile::retail, "launcher start + resize -> retail");
    // The player's saved choice beats the default, either way.
    check(startup_render_profile(none, retail, player_launch) == RenderProfile::retail,
          "launcher start + new explicit Off -> retail");
    check(startup_render_profile(none, enhanced, player_launch) == RenderProfile::enhanced,
          "launcher start + saved enhanced -> enhanced");
    check(startup_render_profile(none, enhanced, front_end) == RenderProfile::enhanced,
          "a player start without the marker + saved enhanced -> enhanced");
    // --eawr-render-profile beats everything.
    check(startup_render_profile(retail, enhanced, player_launch) == RenderProfile::retail, "forced retail wins");
    check(startup_render_profile(enhanced, retail, capture) == RenderProfile::enhanced, "forced enhanced wins");

    // Evidence runs never read the saved settings; the launcher's own report alone is not evidence.
    check(!is_evidence_run(EvidenceRun{}), "a bare start reads the saved settings");
    check(!is_evidence_run(EvidenceRun{.report = true, .launcher_start = true}),
          "launcher start + its own report is a player's view");
    check(is_evidence_run(EvidenceRun{.report = true}), "a report without the launcher marker is evidence");
    check(is_evidence_run(EvidenceRun{.capture = true}), "capture is evidence");
    check(is_evidence_run(EvidenceRun{.capture = true, .report = true, .launcher_start = true}), "launcher start + capture is evidence");
    check(is_evidence_run(EvidenceRun{.launcher_start = true, .self_test = true}), "launcher start + self-test is evidence");
    check(is_evidence_run(EvidenceRun{.launcher_start = true, .resize_test = true}), "launcher start + resize is evidence");
    check(is_evidence_run(EvidenceRun{.launcher_start = true, .headless_probe = true}), "launcher start + headless probe is evidence");
    check(is_evidence_run(EvidenceRun{.launcher_start = true, .benchmark = true}), "launcher start + benchmark is evidence");
    check(is_evidence_run(EvidenceRun{.launcher_start = true, .renderer_runtime_test = true}),
          "launcher start + renderer runtime test is evidence");
    check(is_evidence_run(EvidenceRun{.launcher_start = true, .startup_metrics = true}), "launcher start + perf trace is evidence");
}

// The galactic layer chain: the profile reaches only the layers whose geometry edges it smooths.
void galactic_layers_take_the_profile_where_it_changes_the_picture() {
    check(galactic_layer_takes_render_profile({.world = true}), "the world layer (planets) takes the profile");
    check(galactic_layer_takes_render_profile({.world = true, .authored_models = true}),
          "the world layer with models takes the profile");
    check(!galactic_layer_takes_render_profile({.background = true}), "the backdrop keeps a native target");
    check(!galactic_layer_takes_render_profile({.background = true, .authored_models = true}),
          "the backdrop keeps a native target even with authored backdrop models");
    check(!galactic_layer_takes_render_profile({}), "an empty middle layer keeps a native target");
    check(galactic_layer_takes_render_profile({.authored_models = true}),
          "a middle layer with authored models (a mod) takes the profile");
}

// #9053: a window drag resizes on every frame; our per-resize work waits and runs once when the drag settles.
// A single resize (or a resize and back, as the camera probes do) still applies at once.
void a_resize_storm_settles_once() {
    using Step = ResizeSettle::Step;
    ResizeSettle settle;
    check(settle.observe({1280, 720}, 1000) == Step::none, "the first size is the starting size");
    check(settle.observe({1280, 720}, 1016) == Step::none, "an unchanged window needs nothing");

    // A drag: one new size per 16 ms frame for 20 s, 8 px a step, as the rig storm does.
    std::uint64_t now = 2000;
    std::size_t holds = 0, releases = 0, held_at = 0;
    for (std::uint32_t step = 1; step <= 1250; ++step, now += 16) {
        const auto result = settle.observe({1280 + 8 * (step % 40), 720 + 4 * (step % 40)}, now);
        if (result == Step::settling) { ++holds; held_at = step; }
        if (result == Step::settled) ++releases;
    }
    check(holds == 1 && held_at == ResizeSettle::burst_changes, "the third quick size change starts settling once");
    check(releases == 0 && settle.holding(), "settling lasts as long as the drag");
    const std::uint64_t last_change = now - 16; // the loop stepped the clock once more after the last size
    check(settle.observe(settle.window(), last_change + ResizeSettle::quiet_ms - 1) == Step::none,
          "a pause shorter than the quiet interval keeps settling");
    check(settle.observe(settle.window(), last_change + ResizeSettle::quiet_ms) == Step::settled,
          "one settle once the window keeps its size");
    check(!settle.holding() && settle.holds() == 1 && settle.releases() == 1, "many size changes, one settle");
    check(settle.changes() == 1250, "every size change was observed");
    check(settle.observe(settle.window(), now + 1000) == Step::none, "nothing more after the settle");

    // A single resize (maximise, fullscreen switch, a test's set_size) and a resize and back apply at once.
    ResizeSettle single;
    static_cast<void>(single.observe({1280, 720}, 0));
    check(single.observe({1920, 1080}, 100) == Step::none && !single.holding(), "a single resize is never held");
    check(single.observe({1920, 1080}, 400) == Step::none, "no settle without a burst");
    check(single.observe({1264, 704}, 500) == Step::none && single.observe({1280, 720}, 530) == Step::none
              && !single.holding(), "a resize and back (camera probes) is never held");
    check(single.observe({1296, 736}, 2000) == Step::none && !single.holding(),
          "a later resize after a quiet interval starts a new run");

    // A minimised window (zero extent) is no size and does not start or end settling.
    ResizeSettle minimised;
    static_cast<void>(minimised.observe({1280, 720}, 0));
    check(minimised.observe({0, 0}, 10) == Step::none && minimised.window() == ResizeSettle::Size{1280, 720},
          "a zero extent is ignored");

    // A dropped burst ends without a settle.
    ResizeSettle pinned;
    static_cast<void>(pinned.observe({1280, 720}, 0));
    static_cast<void>(pinned.observe({1288, 724}, 10));
    static_cast<void>(pinned.observe({1296, 728}, 20));
    check(pinned.observe({1304, 732}, 30) == Step::settling, "a burst starts settling");
    pinned.drop_hold();
    check(pinned.observe({1304, 732}, 1000) == Step::none && pinned.releases() == 0, "a dropped burst has no settle");
}

// #9087: a menu canvas rasterises its text at every new drawn scale. During a drag the text is held, so a 20 s
// storm rasterises a handful of times (the two quick changes before the drag is recognised, the hold and the
// settle) instead of once per frame; a single resize is never held.
void a_resize_storm_rasterises_menu_text_a_few_times() {
    ResizeSettle settle;
    bool held = false;
    std::size_t rasterised = 0, held_steps = 0, released_steps = 0;
    const auto frame = [&](const ResizeSettle::Size size, const std::uint64_t now) {
        const bool changed = size != settle.window();
        static_cast<void>(settle.observe(size, now));
        const auto step = text_hold_step(settle.holding(), held);
        if (step == TextHoldStep::hold) { held = true; ++held_steps; ++rasterised; }       // to the viewport's level
        else if (step == TextHoldStep::release) { held = false; ++released_steps; ++rasterised; } // the final scale
        else if (changed && !held) ++rasterised;                                          // a new drawn scale
    };
    frame({1280, 720}, 1000);
    rasterised = 0; // the starting size, rasterised once at startup
    std::uint64_t now = 2000;
    for (std::uint32_t step = 1; step <= 1250; ++step, now += 16)
        frame({1280 + 8 * (step % 40), 720 + 4 * (step % 40)}, now);
    check(held && held_steps == 1 && released_steps == 0, "the text stays held for the whole drag");
    frame(settle.window(), now + ResizeSettle::quiet_ms);
    check(!held && released_steps == 1, "the settle rasterises once at the final scale");
    check(rasterised == ResizeSettle::burst_changes + 1, "1250 sizes rasterise the menu text four times, not 1250");

    check(text_hold_step(false, false) == TextHoldStep::none, "no drag, nothing held: the text follows every scale");
    check(text_hold_step(true, true) == TextHoldStep::none, "held text stays held while the drag lasts");
    ResizeSettle single;
    static_cast<void>(single.observe({1280, 720}, 0));
    static_cast<void>(single.observe({1920, 1080}, 100));
    check(text_hold_step(single.holding(), false) == TextHoldStep::none, "a single resize is rasterised at once");
}

// #9087: the attract battle behind the menu is held for the whole drag and resumes once, at the settle; a covering
// screen keeps it held after the settle; a single resize never holds it.
void the_attract_battle_waits_out_a_window_drag() {
    ResizeSettle settle;
    bool held = false;
    std::size_t holds = 0, resumes = 0;
    const auto frame = [&](const ResizeSettle::Size size, const std::uint64_t now, const bool covered) {
        static_cast<void>(settle.observe(size, now));
        const bool next = attract_held(covered, settle.holding());
        if (next && !held) ++holds;
        if (!next && held) ++resumes;
        held = next;
    };
    frame({1280, 720}, 1000, false);
    std::uint64_t now = 2000;
    for (std::uint32_t step = 1; step <= 1250; ++step, now += 16) {
        frame({1280 + 8 * (step % 40), 720 + 4 * (step % 40)}, now, false);
        if (step >= ResizeSettle::burst_changes) check(held, "the attract stays held while the drag lasts");
    }
    check(holds == 1 && resumes == 0, "one hold for the whole drag");
    frame(settle.window(), now + ResizeSettle::quiet_ms, false);
    check(!held && resumes == 1, "the attract resumes once, when the drag settles");

    check(attract_held(true, false), "a covering screen still holds the attract (MAT-22)");
    check(attract_held(true, true) && attract_held(false, true), "a drag holds it, covered or not");
    check(!attract_held(false, false), "an uncovered menu at rest runs it");
    ResizeSettle single;
    static_cast<void>(single.observe({1280, 720}, 0));
    static_cast<void>(single.observe({1920, 1080}, 100));
    check(!attract_held(false, single.holding()), "a single resize (maximise) does not hold the attract");
}

} // namespace

// #9053: the four galaxy layers take a settled window size one at a time, LayerResizeStagger::gap_frames apart, so the
// old and the new render targets of the whole set are never alive together.
void the_galaxy_layers_take_a_new_size_one_per_gap() {
    LayerResizeStagger stagger;
    constexpr std::size_t layers = 4;
    std::array<bool, layers> sized{};
    std::array<std::uint64_t, layers> frame_of{};
    std::size_t at_once_peak = 0;
    for (std::uint64_t frame = 100; frame < 140; ++frame) {
        std::size_t this_frame = 0;
        for (std::size_t layer = 0; layer < layers; ++layer) {
            if (sized[layer] || !stagger.take(frame)) continue;
            sized[layer] = true;
            frame_of[layer] = frame;
            ++this_frame;
        }
        at_once_peak = std::max(at_once_peak, this_frame);
    }
    check(at_once_peak == 1, "one layer takes the size on a frame, never two");
    for (std::size_t layer = 0; layer < layers; ++layer) {
        check(sized[layer], "every layer gets the size in the end");
        if (layer > 0)
            check(frame_of[layer] - frame_of[layer - 1] == LayerResizeStagger::gap_frames, "one layer per gap_frames frames");
    }
    check(frame_of[0] == 100, "the first layer takes the size at once, no delay for a single layer");
    LayerResizeStagger later;
    check(later.take(5) && !later.take(5) && !later.take(5 + LayerResizeStagger::gap_frames - 1)
            && later.take(5 + LayerResizeStagger::gap_frames),
        "a repeat on the same frame is refused; the next layer waits exactly gap_frames");
}

void battle_memory_adds_up() {
    using namespace eawr::presentation::godot_backend;
    constexpr std::uint64_t mib = 1024U * 1024U;
    const auto targets = [](const RenderSettings& settings) { return battle_target_bytes(settings, 1920, 1080); };
    const auto off = targets({0, false, 16, 1.0F});
    check((targets({8, true, 16, 1.0F}) - off) / mib == 284, "High adds what was measured on the card (285 MiB)");
    const auto medium = (targets({4, true, 16, 1.5F}) - off) / mib;
    check(medium >= 430 && medium <= 444, "Medium at 1.5 times the resolution comes close to the measured 444 MiB");
    const auto twice = (targets({8, true, 16, 2.0F}) - off) / mib;
    check(twice >= 1290 && twice <= 1340, "High at twice the resolution comes close to the measured 1311 MiB");
    const auto large = battle_target_bytes({8, true, 16, 1.0F}, 2560, 1600) - battle_target_bytes({0, false, 16, 1.0F}, 2560, 1600);
    check(large / mib >= 555 && large / mib <= 570, "High on a larger screen comes close to the measured 557 MiB");

    const auto lists = [](const RenderSettings& settings, const std::uint32_t width, const std::uint32_t height) {
        return battle_light_list_bytes(battle_picture(settings, width, height));
    };
    check(lists({}, 32, 32) == 11520 && lists({}, 33, 32) == 2 * 11520, "a started square counts whole");
    check((lists({4, true, 16, 1.5F}, 2560, 1600) - lists({}, 2560, 1600)) / mib == 54, "the lists grow with the drawn picture (55 MiB measured)");
    const BattleEngineParts plain{.settings = {}, .width = 320, .height = 320};
    const auto engine = [](BattleEngineParts parts, auto&& change) { change(parts); return battle_engine_bytes(parts); };
    const auto base = battle_engine_bytes(plain);
    check(base == 100 * 11520, "the light lists");
    check(engine(plain, [](auto& p) { p.shadow_atlas = 4096; }) == base + 32 * mib
        && engine(plain, [](auto& p) { p.shadow_atlas = 8192; }) == base + 128 * mib, "a shadow map has two bytes per pixel");
    check(engine(plain, [](auto& p) { p.screen_copy = true; }) == base + 320 * 320 * 16, "the copy of the picture");
    check(engine(plain, [](auto& p) { p.mirror_edge = 512; }) == base + 16 * mib, "the mirror picture of water");
    check(engine(plain, [](auto& p) { p.ground = true; }) == base + 16 * mib, "the upload memory of a land battle");
    check(battle_growth_bytes({.textures = 1, .models = 1, .texture_bytes = 100 * mib, .model_bytes = 60 * mib}) == 26 * mib,
        "what still grows follows what is uploaded");
    check(battle_growth_bytes({.textures = 1, .models = 0, .texture_bytes = 8192 * mib, .model_bytes = 0}) == 128 * mib, "and has a limit");

    check(texture_card_bytes("data/art/textures/HULL.DDS", 4096) == 4096, "a DDS file is as large on the card");
    check(texture_card_bytes("data/art/textures/hull.tga", 9000) == 16000, "a plain picture gets a fourth byte and its copies");
    check(texture_card_bytes("dds", 9) == 16, "a short name is not a DDS file");
    check(unread_model_card_bytes(4096) == 1024, "a model that is not read yet counts with a quarter of its file");
    const auto mounted = with_mounted_models({.textures = 0, .models = 1, .texture_bytes = 0, .model_bytes = 500}, {"both"},
        {{"both", 4096}, {"gone", 0}, {"turret", 4096}});
    check(mounted.models == 2 && mounted.model_bytes == 1524, "a model that is a ship and mounted counts once, as the ship");
    using eawr::presentation::surface_gpu_bytes;
    check(surface_gpu_bytes(100, 300, false, true) == 100 * 44 + 600 && surface_gpu_bytes(70000, 3, true, true, true) == 70000 * 68 + 12,
        "a model that is read counts with its vertices and indices as uploaded");

    BattleMemoryNeed need;
    need.card_bytes = 2048 * mib;
    need.in_use_bytes = 300 * mib;
    need.target_bytes = 150 * mib;
    need.engine_bytes = 50 * mib;
    need.files = {.textures = 3, .models = 2, .texture_bytes = 600 * mib, .model_bytes = 100 * mib};
    check(need.total() == 1200 * mib, "the parts add up");
    check(battle_memory_line(need) == "EAWR battle memory, expected (MiB): card=2048 in_use=300 reused=0 targets=150 engine=50 "
        "textures=600 (3 files) meshes=100 (2 files) total=1200", "the log line names every part");
    const KeptBattlePicture kept{.bytes = 120 * mib, .changes = 7};
    check(kept.reusable(7) == 120 * mib && kept.reusable(8) == 0 && KeptBattlePicture{}.reusable(0) == 0,
        "the buffers of the battle before are reused only while the main view has not changed");
    need.reused_bytes = kept.reusable(7);
    check(need.total() == 1080 * mib, "what the battle before has left is not counted twice");
    need.reused_bytes = 400 * mib;
    check(need.total() == 900 * mib, "and never more than what is in use");
    need.reused_bytes = 0;
    need.card_bytes = 0;
    check(battle_memory_line(need).find("card=unknown") != std::string::npos, "a card that says nothing is named as such");

    constexpr std::uint64_t gib = 1024 * mib;
    check(!battle_overflow_switch() && battle_overflow_limit(battle_overflow_switch(), false) == 0,
        "main memory holds nothing unless the option or the switch allows it");
    check(battle_overflow_limit(std::nullopt, true) == 512 * mib, "the option allows half a GiB");
    check(battle_overflow_limit(0, true) == 0 && battle_overflow_limit(64 * mib, false) == 64 * mib, "the switch wins over the option");
    const auto overflow = [&](const std::uint64_t free_gib) { return battle_overflow_bytes(512 * mib, free_gib * gib); };
    check(overflow(0) == 0 && overflow(2) == 0, "with 2 GiB free or less nothing goes there");
    check(overflow(3) == 256 * mib && overflow(4) == 512 * mib && overflow(64) == 512 * mib && battle_overflow_bytes(0, 64 * gib) == 0,
        "a quarter of what is free above 2 GiB, and never more than allowed");
    const auto plan = [&](const std::uint64_t card, const std::uint64_t allowed = 0) {
        need.card_bytes = card * mib;
        return plan_battle_memory(need, allowed * mib);
    };
    check(plan(0).texture_drop == 0 && plan(0).fits_card, "a card that says nothing is left alone");
    check(plan(2000).fits_card && plan(2000).texture_drop == 0 && plan(2000).needed_bytes == 1200 * mib,
        "a card with room keeps everything");
    check(plan(1340).fits_card && plan(1330).texture_drop == 1, "nine tenths of the card may be filled");
    const auto one = plan(1000); // 900 usable; one level takes 450 off
    check(!one.fits_card && one.texture_drop == 1 && one.needed_bytes == 750 * mib, "the textures lose one level before loading");
    check(plan(800).texture_drop == 2 && plan(100).texture_drop == 2, "two levels at most");
    check(plan(1000, 512).texture_drop == 0 && !plan(1000, 512).fits_card, "main memory that is allowed keeps the detail");
    need.card_bytes = 1000 * mib;
    check(battle_memory_line(one, need) == "EAWR battle memory, chosen (MiB): card=900 needed=1200 main_memory_allowed=0 "
        "levels_less=1 needed_then=750 (too much for the card with full detail)", "the log says what was chosen and why");
}

int main() {
    if (!eawr::testing::support_contract_self_test()) {
        std::cerr << "FAIL: shared check/require self-test\n";
        return 1;
    }
    aa_levels_switch_and_budget();
    battle_memory_adds_up();
    resize_recovers_the_steady_level();
    settings_follow_the_owner_decision();
    space_battle_keeps_the_profile_smaa();
    evidence_override_wins_over_the_profile();
    names_round_trip();
    shadow_budgets_are_bounded_and_ordered();
    only_a_players_live_view_uses_the_default();
    the_start_decision_matrix();
    galactic_layers_take_the_profile_where_it_changes_the_picture();
    a_resize_storm_settles_once();
    a_resize_storm_rasterises_menu_text_a_few_times();
    the_attract_battle_waits_out_a_window_drag();
    the_galaxy_layers_take_a_new_size_one_per_gap();
    if (failures != 0) return EXIT_FAILURE;
    std::cout << "render profile contracts passed\n";
    return EXIT_SUCCESS;
}
