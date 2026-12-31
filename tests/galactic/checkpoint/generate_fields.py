"""Audit checkpoint Fields against declarations; never rewrite released wire order.

Adapted from the child-state field inventory generator. The inventory follows nested
member types as well as the registered roots, so adding a member or a nested state
struct requires serialization, an explicit alternate codec, or a documented
derived-state exclusion.
"""
import argparse
from pathlib import Path
import re
import sys

# The shared source-reader map: a logical path reads all of its physical members.
sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "presentation/renderer"))
from viewer_mode_sources import SOURCE_BUNDLES, source_text  # noqa: E402

EXCLUDED = {
    "eawr::campaign::AutoResolveCombatant": {
        "transport_object": (
            "Derived from the saved AutoResolveRoster.objects kind by id, this flag is set for the gathered and retained "
            "queues by the restore step in src/campaign/auto_resolve_live.cpp."
        ),
    },
    "eawr::campaign::Arbitration": {
        "forecast": "the local click ticket on the resolver call copy, never the saved admission (#3148)",
        "solver_rule": "only on the resolver call copy, never the saved admission (#3148)",
        "land_prompt": "only on the admission's call copy; the session turns it into the saved route and clears it (#14112)",
    },
    "eawr::sim::tactical::detail::CollectionTree::Node": {
        "link_boxes": "a copy of the bounds of its links, rebuilt from the saved links by the tree's load step in checkpoint_access_internal.hpp",
    },
    "eawr::sim::tactical::detail::CollectionTree::Link": {
        "slot": "its place in the links of its node, rebuilt from the saved links by the tree's load step in checkpoint_access_internal.hpp",
    },
    "eawr::sim::tactical::AbilitySlot": {
        "ended": "AB-51 diagnostic: why the ability last went off; nothing in the simulation reads it, and a restored battle starts without one",
    },
    "eawr::sim::galactic::ControlPlanet": {
        "income_ability_terminated": "serialized by planet identity in the sparse galactic owner tail in session.cpp",
    },
    "eawr::script::authoritative::Handle": {
        "aux": "a position wrapper's z; Fields<Value> in checkpoint_owner_internal.hpp refuses to save a handle whose third word is nonzero instead of dropping it",
    },
    "eawr::sim::tactical::QueueEntry": {
        "controller_seat": "serialized and identity-validated by the v4 co-op controller tail in session_state.cpp; disabled policy requires the default value",
    },
    "eawr::sim::tactical::PlayerEconomy": {
        "pool_controllers": "serialized and token/owner-validated by the v4 co-op controller tail in session_state.cpp; disabled policy requires an empty map",
    },
    "eawr::sim::tactical::RespawnState": {
        "controller_seat": "serialized and owner-validated by the v4 co-op controller tail in session_state.cpp; disabled policy requires the default value",
    },
    "eawr::sim::tactical::SpawnerState": {
        "controller_output_ordinal": "serialized by spawner identity in the v4 co-op controller tail in session_state.cpp; disabled policy requires zero",
    },
    "eawr::sim::tactical::AbilityState": {
        "pending_buzz_controller": "serialized with live identity and validated against its pending request in the v4 co-op controller tail in session_state.cpp; disabled policy requires the default value",
    },
    "eawr::sim::tactical::UnitState": {
        "control": "serialized and validated by the tagged controller tail in session_state.cpp save_checkpoint_state/load_checkpoint_state; disabled policy requires the default value",
        "controller_seat": "serialized and validated by the tagged controller tail in session_state.cpp save_checkpoint_state/load_checkpoint_state; disabled policy requires the default value",
        "garrison_unit": "setup-only birth mark of an initial escort object (WU-37); the live mark is the session's garrison state block, so the checkpoint restores it there",
    },
    "eawr::sim::tactical::LandMovingMember": {
        "research_maximum": (
            "restore_land derives profile.maximum_speed * (1 + the member's saved upgrade_bonuses[5]) "
            "before LandMovement::from_checkpoint checks velocity. Zero bonus leaves the override unset."
        ),
        "fleeing": (
            "derived from the saved contact rows and Fleeing_Infantry_Speed_Bonus: restore_land calls "
            "LandMovement::bind_fleeing before LandMovement::from_checkpoint checks velocity (LC-112)."
        ),
        "deployed_walk_speed": (
            "derived in each tick from the order, the saved deployment phase and the type's deployment policy before motion, "
            "and cleared again at the end of the motion pass, so it is always zero in a saved state (LDA-02)."
        ),
    },
    "eawr::sim::tactical::LandLocomotionProfile": {
        "occupation_width": "restore_land resolves immutable member locomotion by company wrapper type, member type and source name in the live or hidden roster",
    },
    "eawr::sim::tactical::LandMovingSquad": {
        "research_maximum": (
            "Before LandMovement::from_checkpoint, restore_land scales formation maximum_speed by "
            "1 + the root's saved upgrade_bonuses[5]. Zero bonus leaves it unset. Direct wrappers copy "
            "the member override and generic teams leave it unset."
        ),
        "fleeing": (
            "derived from the saved contact rows and Fleeing_Infantry_Speed_Bonus: restore_land calls "
            "LandMovement::bind_fleeing before LandMovement::from_checkpoint checks velocity (LC-112)."
        ),
        "occupation_width": "restore_land repeats spawn_land_company for live and detached squads using the company container grid for teams or the sole member profile otherwise",
    },
    "eawr::sim::tactical::LandPathRequest": {
        "occupation_width": "restore_land copies the live or detached squad grid, the lead grid for a formation centre and the matching request grid for a pending search before LandPathService::restore",
    },
    "eawr::units::LandCompanyMember": {
        "stay_in_transport": "immutable unit-table creation admission; transport members are refused before runtime land state exists",
    },
    "eawr::sim::tactical::session_detail::LiveUnit": {
        "placement_cache": "derived transform cache rebuilt from position and rotation",
        "banked_placement_cache": "derived banked transform cache rebuilt from heading and roll",
        "matrix_builds": "per-tick diagnostic counter",
        "banked_matrix_builds": "per-tick diagnostic counter",
        "engines_recovered": "per-tick movement replan scratch",
        "cause_damage_mode": "per-tick ability service scratch",
        "take_damage_mode": "per-tick ability service scratch",
        "ability_armor": "per-tick ability service scratch, derived from the saved ability slots (AB-73)",
        "in_tractor_beam": "derived from live source/category entries each tick",
        "unpowered": "combat_world() derives base power loss each tick for the viewer",
    },
    "eawr::sim::tactical::ArrivalState": {
        "opening": "derived on load from the setup's opening-arrival set (OA-01) in session_state.cpp; never saved",
    },
    "eawr::sim::tactical::StoryWorld": {
        "opening_released": "saved after the story world, only for a battle whose setup holds its opening arrival (OA-05), in checkpoint_access_internal.hpp",
    },
    "eawr::sim::tactical::TacticalSession::ReinforcementSearchResult": {
        "nanoseconds": "host timing; not deterministic state"},
}
# Every owner omission is explicit, so newly added state still fails the gate.
OWNER_EXCLUSIONS = {
    "eawr::sim::galactic::NativeInvasion": {
        "packed into the one origin byte the field list writes (invasion_origin_byte)": "reader_released origin taken",
    },
    "eawr::sim::galactic::GalacticSession::Impl": {
        "immutable setup encoded by the recording codec": "setup",
        "registry objects encoded by the world object sections": "registry planets routes fleets",
        "runtime callbacks rebound by the caller": "ability_consumption_handler ability_story_handler construct_story_handler fleet_story_handler landing_story_handler loss_story_handler ground_ability_story_handler conflict_tail control_handler corruption_completion_handler corruption_mission_handler corruption_mission_probe corruption_result_handler credit_notification_handler faction_taken_handler hasher movement_access_provider native_actor_changes_handler native_movement_listener native_owner_listener neutralization_handler native_production_handler native_production_outcome_handler native_replayers script_technology_rule planet_ruins_story_handler pre_mode_service scoring_notice_handler script_kill_handler technology_notice_handler timeline_service",
        "synchronous consumption guard, zero at every checkpoint barrier": "consuming_spy native_rewound_next native_rewound_invasion script_kill",
        "orbit links and reward constructions waiting for the story: the step that collects them delivers them, and a reward takes its own while it runs; empty at every save barrier (WST-31/33)": "orbit_links reward_orbit_links orbit_links_held",
        "running count of the notices told to the story, compared only around one reward; process-local, never saved (WST-20)": "noted_story_notices",
        "scratch of one battle return, from its control commit to its loss commit": "return_losses noting_return_losses starbase_killer",
        "account changes of the running step for its story service; the next step discards whatever is left before it reads the balances, so a save loses nothing (WST-33)": "credit_changes",
        "scoped native commit callback pointer; restored on exit and rebound from the runtime handler for each commit": "native_live_ability_actor_changes",
        "async lane shell input copied by refresh_lane from the live session; empty on every live session, never authoritative, hashed or checkpointed": "lane_base_credits",
        "derived service inputs and indexes rebuilt on load": "ability_input_generation ability_work conflict_requests_enabled conflict_tail_outer_timer control_stealth_generation control_stealth_inputs economy_input_generation gathered_income_inputs graph income_control_generation income_edges income_forecast_cache income_gather_generation income_input_generation income_inputs_stored income_modifier_generation income_modifiers income_breakdown_key income_breakdowns income_order_generation shown_income incident_route_cache income_source_candidates movement_access_generation native_invasion_transport_count native_invasions_enabled observer_input_generation observer_neighbours    published_actor_records reduction_sources_cache reduction_sources_key shared_offer_basis   published_economy_input_generation   published_production published_production_generation  published_production_originals published_sale_types snapshot technology_price_expiry victory_tail_deferred  production_generation",
        "match-local diagnostic collector; never authoritative, hashed or checkpointed": "load_note_collector load_note_count discovery_shape_noted",
        "derived hash caches and host diagnostics": "cached_hash cached_hash_present digests dirty hash_pending hash_policy production_offer_hashes production_offer_rows exchange_scratch discovery_records discovery_targets income_forecast_rebuilds income_modifier_rebuilds income_sources_gathered observer_projection_records population_objects population_producers population_projection_cache population_projection_key production_entries production_offer_rebuilds production_lock_batch production_lock_publication_pending production_producers verify_cached_hash snapshot_batch_depth snapshot_pending_events tick_scope_depth published_lean",
        "pending queue projection is a derived memo, rebuilt after restore": "population_pending_queue_projection",
        "test-only runtime options of the population projection memo, never authoritative state": "population_memo_enabled population_memo_drop_orbit population_memo_ignore_pending_key",
        "local per-player publication caches rebuilt on demand, never serialized": "view_publications",
        "immutable snapshot section copies and revision counters rebuilt on load": "published_sections section_generation event_frames_generation",
        "immutable native setup schemas supplied with the session setup": "native_fiscal_schema native_income_schema native_population_schema",
        "native AI barrier publication state rebuilt after load": " native_barrier_active native_commit_publication native_commit_publications ",
        "in-flight output latch and match-local refusal diagnostics, never saved or hashed": "native_output_published native_post_publication_faults",
        "runtime callbacks rebound by the caller (feedback)": "feedback_notice_handler",
        "admitted History service owner rebound by the scripted adapter": "history_service_deferred",
        "unhealthy or in-flight state cannot reach a save barrier": "failed native_applying",
        "the first cause of a failed step, for its message only; a failed session is never saved (#13514)": "failure_cause failure_mutex",
        "console instant build switches: hashed by the campaign and saved only as version 2 of the optional debug-console section (id 23), while a faction holds one; never in the owner codec (#13445)": "instant_build_players",
        "the running step's replay flag, set and cleared by the session that owns the step; false at every save barrier": "repeated_step",
        "where the running step began and the last journaled landing a replayed script ordered again; read against applied journal entries only, which a load does not bring back (WST-57)": "repeated_frontier repeated_order",
        "what the replayed script entries of the completed frontier changed and which of them its scripts have repeated, for the replayed scripts of that frontier only; never written by a live game (#12995, #13295)": "repeated_changes repeated_passed repeated_revision repeated_rows repeated_rows_frontier repeated_view",
        "transient nested surface-launch admission guard, active only while native_applying forbids saves": "launch_leg",
        "set only while one refused readmission reports its corrections, inside the ordered commit; false at every save barrier": "correcting_refused_intent",
        "set only around one world launch or fleet admission inside the ordered script commit; false at every save barrier (WST-98)": "hold_script_delivery",
        "system pause hold derived from conflict, summary and child ownership and rebound on load": "system_hold",
        "applied native journal history is carried by the recording section; the owner keeps only its length (#4058)": "native_effects",
        "who wrote the applied journal entries, carried by the recording section as its replay tag 19 (#13296)": "native_authors",
        "who wrote the entries of a staged replay that are not applied yet: a save made during a replay leaves it out, and the replay goes on from it like one of an older recording (#13296)": "native_replay_authors",
        "the author of what is appended now, set by a scope inside a step, and the count of the script services of one step; none and zero at every save barrier, as each step counts anew (#13296)": "native_author script_service script_service_frontier",
        "prebattle autosave admission window derived by the conflict owner each step, never saved (#2524)": "prebattle_autosave_window",
        "host-set command-journal capacity, applied after construction or load by the host and never saved or hashed (#6703)": "journal_bound",
        "the limit of live objects that a creation meets, a constant of the build that only a test lowers, after construction or load; never saved or hashed (#13341)": "live_object_bound",
        "journal room kept for a script's landing between its batch and the ordered commit that writes it; zero at every save barrier (WST-57)": "journal_reserved",
    },
    "eawr::campaign::GameSession::Impl": {
        "session-local forecast tickets consumed by the click step, absent from replay and save commands (#3148)": "forecast_orders",
        "which load notes of the auto-resolver this session has handed out after a switch: presentation only, never saved (#14030)": "resolver_notes_wanted resolver_notes_reported",
        "local forecast of a networked battle prompt, presentation only, never saved, hashed or sent (#14121)": "room_prompt room_solve",
        "optional solver tail in GameSession::save_checkpoint_state, absent for unmodified original games": "solver_override pinned_rules outcome_history outcome_record_index",
        "serialized separately by world, script, child and return owner codecs": "galaxy scripts child staged return_state live_hero_returns native_ai story_engine story_goals",
        "runtime callbacks rebound by the caller": "auto_progress auto_resolve_reset auto_resolver forecast_service room_forecast_service auto_state_reader auto_state_writer auto_withdraw child_globals child_tech conflict_gate conflict_viability control_observer corruption_mission_readiness corruption_mission_service hasher hash_policy hero_placement hero_resolver hero_structures layers outcome_services pending_alert story_battle_service story_handler story_rewards story_spawner debug_verbs ai_control_switch technology_handler vote_progress",
        "immutable content lookup tables rebound on load": "resolver_inputs story_config story_destroy_noticed story_factions story_heroes story_market_items story_missions story_planets story_scripts story_types",
        "WAR-74 / WAR-08 content constants (AutoResolveVoteDefaultToTactical, AlwaysBypassAutoResolve) reapplied from the mounted data by install_live_conflict_adapters on every start and restore, never saved (#9083)": "vote_default_tactical bypass_auto_resolve",
        "transient story-script failure set: filled by a tick's story service with the plots whose script had a thread fail, consumed and cleared by that tick's control-lock release, never saved": "failed_story_plots",
        "a replayed reward's notices, waiting for the story to reach that reward in the same step; empty at every save barrier (WST-20)": "reward_notices",
        "a replayed script landing, waiting for the script's own order in the same step or, from a resident script, the next galactic service; a save refuses while one waits (WST-57)": "script_landings",
        "the levels a replay's first story service starts from, read and cleared in that step; empty at every save barrier (WST-20)": "starting_tech",
        "the campaign start's orbit links and constructions, derived from the setup when the plots install and told before the first story service; a started story never reads them (WST-31/33)": "story_start_notices",
        "the triggers of a movie's end, set by its report and cleared when the rewards are applied: they only tell the presentation whether a movie holds the galaxy, never saved (WST-73)": "movie_end_triggers",
        "transient outcome and publication history": "latest_auto_outcome latest_context latest_result entry_notes return_notes load_diagnostics entry_infos hero_notes entry_fallback story_notes story_notices story_reported story_locks story_triggers story_presentation particle_attaches gui_click_tick gui_clicks_this_tick",
        "liveness token whose weak_ptr appliers hold so they fail cleanly once the session is gone; process-local, never saved": "story_plot_alive",
        "host-side diagnostic oracle trace session id": "native_oracle_session",
        "LOAD_CAMPAIGN request and its refusal warnings (WST-95): host state for the next frame, never saved or hashed; a save refuses while the request is pending": "campaign_switch campaign_switch_fresh script_warnings",
        "history rebase scheduled by a save or load and applied at the next step; a recapture before it sees the saved window (#4058)": "scheduled_base",
        "runtime stand-in a battle prepared before the campaign's GlobalValue link publishes to; a restored battle publishes again at its restore, never saved (#13067)": "late_globals",
        "unhealthy or reconstruction-only state cannot reach a save barrier": "failure reconstructing_native_notices restoring_child",
        "the running step's executor, set only inside a step (#683)": "executor",
        "the recorded story tellings the running step of a replay consumes; reset with the executor when the step ends (WST-33)": "story_step_journal",
        "AB-45 profile preference input: supplied again by the host on every start and restore (solo options or the agreed MP roster); each entered battle's own setup is what a save keeps": "manual_ability_players",
        "the running story service's comparison values, set only inside that service (WST-20/33)": "story_step",
        "debug-used latch: rebuilt by executing the recorded debug-console commands and saved only as the optional debug-console section (id 23), absent while false; never in the owner codec": "debug_used",
        "what the galaxy told the scoring script during a step; the end of the step queues the calls in the script scheduler, so the list is empty at every save barrier (#7075)": "scoring_notices",
        "the story battle child's plot runtime, rebuilt with the child (fresh or restored); its state is saved by the child's script engine": "child_story",
        "the conflict the viewer reported its zoom-in done for (ConflictZoomDone, a recorded command): not saved, a restored waiting conflict is zoomed and reported again (#9377)": "zoom_released",
        "local presentation routing of a click's forced presses to the clicking seat, drained with the story rewards; a press still queued at a save barrier reaches every seat of the plot owner after a load, never saved or hashed (#10521)": "clicked_triggers",
    },
    "eawr::campaign::GameSession::Impl::TimelinePublication": {
        "process-local publication slots rebuilt from saved timelines": "child_slot historical_slot",
    },
}
for owner, groups in OWNER_EXCLUSIONS.items():
    EXCLUDED[owner] = {field: reason for reason, fields in groups.items() for field in fields.split()}

FIELD_SCOPE = "eawr::sim::tactical::checkpoint_detail"
FIELD_SOURCES = {
    "src/sim/tactical/checkpoint_fields_internal.hpp": FIELD_SCOPE,
    "src/sim/tactical/checkpoint_access_internal.hpp": FIELD_SCOPE,
    "src/sim/tactical/land_checkpoint_fields_internal.hpp": FIELD_SCOPE,
    "src/sim/galactic/checkpoint_fields_internal.hpp": "eawr::sim::galactic::checkpoint_detail",
    "src/sim/galactic/checkpoint_commands_internal.hpp": "eawr::sim::galactic::checkpoint_detail",
    "src/campaign/checkpoint_fields_internal.hpp": "eawr::sim::galactic::checkpoint_detail",
    "src/campaign/checkpoint_owner_internal.hpp": "eawr::sim::galactic::checkpoint_detail",
}
OWNERS = {
    "src/sim/galactic/session.cpp": ("checkpoint_owner", "eawr::sim::galactic::GalacticSession::Impl"),
    "src/campaign/game_session_lifecycle.cpp": ("checkpoint_game_owner", "eawr::campaign::GameSession::Impl"),
}
# Owner structs serialized by hand-written lambdas instead of a Fields list: (struct, writer object, writer start,
# reader object, reader start). Every declared member must be read through the writer object in the writer lambda
# and assigned through the reader object in the reader lambda (each lambda body ends at its first "\n        };").
HAND_CODECS = {
    "src/campaign/auto_resolve_live.cpp": ("ResolveState", "runtime->", "checkpoint->first = [",
                                           "restored.", "checkpoint->second = ["),
}
# These Fields specializations delegate to independently checked replay codecs.
CUSTOM_CODECS = {
    "eawr::sim::tactical::TacticalReplay", "eawr::sim::tactical::TacticalSetup",
    "std::monostate",
}

# State owners can inherit private subsystem stores. Keep their lexical scope
# and resolve inherited nested types just as qualified C++ lookup does.
DECLARATION = re.compile(
    r"\b(struct|class)\s+(\w+(?:::\w+)*)\s*(?:final\s*)?"
    r"(?:\s*:\s*([^{};]+))?\s*\{")


def scopes(source, header):
    """Track lexical namespace/class scopes, including out-of-class definitions."""
    openings = {}
    for match in re.finditer(
        r"\b(?:namespace|struct|class)\s+(\w+(?:::\w+)*)\s*(?:final\s*)?"
        r"(?:\s*:\s*[^{};]+)?\s*\{", source
    ):
        openings[match.end() - 1] = match[1]
    # Anonymous helper declarations in another header must not be mistaken
    # for public state declarations in the surrounding named namespace.
    for match in re.finditer(r"\bnamespace\s*\{", source):
        openings[match.end() - 1] = f"(anonymous in {header})"
    stack = [""]
    positions = []
    for index, char in enumerate(source):
        positions.append(stack[-1])
        if char == "{":
            name = openings.get(index, "")
            stack.append("::".join(filter(None, (stack[-1], name))))
        elif char == "}":
            stack.pop()
    return positions


def resolve(name, scope, types, aliases, seen=None):
    """Use C++ lexical lookup rather than matching a type's final component."""
    seen = set() if seen is None else seen
    prefixes = scope.split("::") if scope else []
    if name.startswith("::"):
        prefixes = []
        name = name[2:]
    while True:
        candidate = "::".join([*prefixes, name])
        if candidate in types:
            return candidate
        # A qualified name can start with an alias, e.g. State::CommandSource.
        components = candidate.split("::")
        for length in range(len(components), 0, -1):
            alias = "::".join(components[:length])
            if alias in aliases and alias not in seen:
                target, declaring_scope = aliases[alias]
                resolved = resolve(target, declaring_scope, types, aliases, seen | {alias})
                if resolved:
                    expanded = "::".join([resolved, *components[length:]])
                    if expanded in types:
                        return expanded
                    if expanded in aliases and expanded not in seen:
                        inherited = resolve("::" + expanded, "", types, aliases, seen | {alias})
                        if inherited:
                            return inherited
        if not prefixes:
            return None
        prefixes.pop()


def inventory(overrides):
    root = Path(__file__).resolve().parents[3]
    types = {}
    # State types may move across simulation headers; discover the whole tree.
    files = sorted((root / "include/eawr/sim").rglob("*.hpp"))
    files += sorted((root / "src/sim").rglob("*.hpp"))
    files += [root / "include/eawr/units/land_companies.hpp"]
    for tree in ("include/eawr/campaign", "src/campaign", "include/eawr/script/authoritative", "include/eawr/script/numeric"):
        files += sorted((root / tree).rglob("*.hpp"))
    files += [root / member for path in OWNERS for member in SOURCE_BUNDLES.get(path, (path,))]
    files = sorted(set(files) | {root / path for path in overrides
        if path.endswith(".hpp") and path.startswith(("include/eawr/", "src/"))})
    aliases = {}
    inheritance = {}
    for file in files:
        path = file.relative_to(root).as_posix()
        source = overrides[path] if path in overrides else file.read_text(encoding="utf-8")
        source = re.sub(r"//[^\n]*|/\*.*?\*/", "", source, flags=re.S)
        source = re.sub(r'"(?:\\.|[^"\\])*"|\'(?:\\.|[^\'\\])*\'', '""', source)
        lexical = scopes(source, path)
        for match in re.finditer(r"\busing\s+(\w+)\s*=\s*(\w+(?:::\w+)*)\s*;", source):
            scope = lexical[match.start()]
            aliases["::".join(filter(None, (scope, match[1])))] = (match[2], scope)
        for match in DECLARATION.finditer(source):
            kind, local_name, bases = match.groups()
            scope = lexical[match.start()]
            name = "::".join(filter(None, (scope, local_name)))
            if bases:
                inheritance[name] = (scope, [re.sub(r"\b(public|protected|private|virtual)\b", "", base).strip()
                    for base in bases.split(",")])
            if kind == "class" and local_name not in ("GameSession::Impl", "GalacticSession::Impl"):
                name = "::".join(filter(None, (lexical[match.start()], local_name)))
                types.setdefault(name, (None, None))
                continue
            start = end = match.end()
            level = 1
            while level and end < len(source):
                if source[end] == "{":
                    level += 1
                elif source[end] == "}":
                    level -= 1
                end += 1
            body = source[start:end - 1]
            declarations = []
            depth = offset = 0
            for index, char in enumerate(body):
                if char in "{(":
                    depth += 1
                elif char in "})":
                    depth -= 1
                    if char == "}" and depth == 0:
                        prefix = body[offset:index].split("{", 1)[0]
                        if "(" in re.split(r"[={]", prefix)[0] or re.search(r"\b(?:struct|class|enum)\b", prefix):
                            offset = index + 1
                elif char == ";" and depth == 0:
                    declarations.append(body[offset:index].strip())
                    offset = index + 1
            fields, member_types = [], []
            for declaration in declarations:
                declaration = re.sub(r"\[\[.*?\]\]", "", declaration).strip()
                declaration = re.sub(r"^(?:public|private|protected):\s*", "", declaration)
                if not declaration or declaration.startswith((
                    "friend", "using", "static", "template", "struct", "enum", "class", "operator",
                )) or re.search(r"\boperator\b", declaration) or "(" in re.split(r"[={]", declaration)[0]:
                    continue
                # Multiple declarations such as id{}, host{} retain the first type.
                base = re.split(r"[={]", declaration)[0].strip()
                parts, part_start, nesting = [], 0, 0
                for index, char in enumerate(declaration):
                    if char in "<{([":
                        nesting += 1
                    elif char in ">})]":
                        nesting -= 1
                    elif char == "," and nesting == 0:
                        parts.append(declaration[part_start:index].strip())
                        part_start = index + 1
                parts.append(declaration[part_start:].strip())
                for index, part in enumerate(parts):
                    part = re.split(r"[={]", part)[0].strip()
                    member = re.search(r"(\w+)\s*(?:\[[^]]*\])?$", part)
                    if not member:
                        raise ValueError(f"Unrecognized declaration in {file}: {declaration}")
                    fields.append(member[1])
                    member_types.append(part[:member.start()] if index == 0 else base[:base.rfind(" ")])
            name = "::".join(filter(None, (lexical[match.start()], local_name)))
            if name in types:
                raise ValueError(f"Duplicate declaration of {name} in {file}")
            types[name] = (fields, member_types)
        # Classes also establish lookup scopes and can be alias targets, although
        # only struct field lists are audited here.
        for match in DECLARATION.finditer(source):
            if match[1] != "class":
                continue
            name = "::".join(filter(None, (lexical[match.start()], match[2])))
            types.setdefault(name, (None, None))
    # Files are discovered lexically, so all declarations must be collected
    # before exporting base-class nested types into the derived lookup scope.
    for _ in range(len(inheritance)):
        additions = {}
        for owner, (scope, bases) in inheritance.items():
            for base in bases:
                resolved = resolve(base, scope, types, aliases)
                if not resolved:
                    continue
                for nested in types.keys() | aliases.keys():
                    if nested.startswith(resolved + "::"):
                        inherited = owner + nested[len(resolved):]
                        if inherited not in types and inherited not in aliases:
                            additions[inherited] = (nested, "")
        if not additions:
            break
        aliases.update(additions)
    return root, types, aliases


def indexed_coverage(name, body):
    """Reject indexed serialization unless its complete coverage is audited.

    Whole-member serialization needs no exception. The sole indexed codec uses a
    six-slot legacy domain plus the gated seventh slot in the extended domain.
    New indexed codecs must add an explicit, reviewed coverage contract here.
    """
    indexed = set(re.findall(r"\bv\.(\w+)\s*\[", body))
    errors = []
    for field in sorted(indexed):
        known = name == "eawr::sim::tactical::session_detail::LiveUnit" and field == "upgrade_bonuses"
        loop = r"for\s*\(\s*std::size_t\s+slot\s*=\s*0\s*;\s*slot\s*<\s*6\s*;\s*\+\+slot\s*\)\s*a\s*\(\s*v\.upgrade_bonuses\s*\[\s*slot\s*\]\s*\)\s*;"
        gated = r"if\s*\(\s*a\.fire_range_bonuses\s*\)\s*a\s*\(\s*v\.upgrade_bonuses\s*\[\s*6\s*\]\s*\)\s*;"
        if not known or not re.search(loop, body) or not re.search(gated, body):
            errors.append(f"{name}: indexed field {field} lacks full-array coverage")
    return errors


def hand_codec_errors(overrides):
    """Audit owner structs whose checkpoint bytes are written by hand (no Fields list)."""
    errors = []
    for path, (struct, writer_object, writer_start, reader_object, reader_start) in HAND_CODECS.items():
        source = overrides.get(path, source_text(path))
        source = re.sub(r"//[^\n]*", "", source)
        declared = re.search(r"\bstruct " + struct + r" \{(.*?)\n\};", source, re.S)
        if not declared:
            errors.append(f"{path}: hand-written codec struct {struct} not found")
            continue
        members = []
        for declaration in declared[1].split(";"):
            declaration = re.split(r"[={]", declaration.strip())[0].strip()
            member = re.search(r"(\w+)$", declaration)
            if member:
                members.append(member[1])
        for label, start, object_prefix in (("writer", writer_start, writer_object), ("reader", reader_start, reader_object)):
            at = source.find(start)
            end = source.find("\n        };", at)
            if at < 0 or end < 0:
                errors.append(f"{path}: {struct} {label} lambda not found")
                continue
            body = source[at:end]
            member = re.escape(object_prefix) + r"(\w+)"
            if label == "writer":
                used = set(re.findall(member, body))
            else:
                # A reader must restore the member: decode it with in(...), assign it, or emplace it. A validation read
                # alone does not count.
                used = set(re.findall(member + r"\s*(?:=(?!=)|\.emplace\()", body))
                for call in re.findall(r"\bin\(([^;]*)\);", body):
                    used |= set(re.findall(member, call))
            missing = [member for member in members if member not in used]
            if missing:
                errors.append(f"{struct}: {label} missing={missing}")
    return errors


def check(overrides=None):
    overrides = overrides or {}
    root, types, aliases = inventory(overrides)
    registered = {}
    coverage_errors = []
    for path, scope in FIELD_SOURCES.items():
        source = overrides.get(path, (root / path).read_text(encoding="utf-8"))
        for match in re.finditer(r"template <> struct Fields<([^>]+)> \{(.*?)\n\};", source, re.S):
            qualified, body = match.groups()
            if qualified in ("detail::CollectionTree", "detail::CollectionTrees"):
                continue
            name = resolve(qualified, scope, types, aliases) or qualified.lstrip(":")
            if name in CUSTOM_CODECS:
                continue
            coverage_errors.extend(indexed_coverage(name, body))
            # An array written slot by slot (LiveUnit::upgrade_bonuses keeps its
            # version-gated seventh slot) is one field; writing the same subscript
            # twice, or a plain field twice, is still a duplicate.
            fields, subscripts = [], set()
            for field, subscript in re.findall(r"\bv\.(\w+)(\[[^\]]*\])?", body):
                key = (field, re.sub(r"\s", "", subscript))
                if not subscript or key in subscripts or field not in {name for name, _ in subscripts}:
                    fields.append(field)
                if subscript:
                    subscripts.add(key)
            # Command keys expose nested members and the payload is referenced in
            # both read/write branches of its existing payload codec.
            registered[name] = list(dict.fromkeys(fields)) if name == "eawr::sim::galactic::GameCommand" else fields
    for path, (function, name) in OWNERS.items():
        source = overrides.get(path, source_text(path))
        match = re.search(r"void " + function + r"\(A& a, T& v\) \{(.*?)\n\}", source, re.S)
        if not match:
            raise ValueError(f"Owner field list {function} not found in {path}")
        coverage_errors.extend(indexed_coverage(name, match[1]))
        # Nested timeline fields have a separate Fields list; audit that owner too.
        registered[name] = re.findall(r"\bv\.(\w+)(?!\w*->)", match[1])
        if "v.timelines->" in match[1]:
            registered[name].append("timelines")
            registered[name + "::TimelinePublication"] = re.findall(r"\bv\.timelines->(\w+)", match[1])
    errors = coverage_errors
    errors.extend(hand_codec_errors(overrides))
    for name, fields in registered.items():
        if name not in types:
            errors.append(f"{name}: declaration not found")
            continue
        declared = set(types[name][0])
        excluded = EXCLUDED.get(name, {})
        missing = declared - set(fields) - set(excluded)
        extra = set(fields) - declared
        stale = set(excluded) - declared
        duplicate = len(fields) != len(set(fields))
        if missing or extra or stale or duplicate:
            errors.append(f"{name}: missing={sorted(missing)}, unknown={sorted(extra)}, "
                          f"stale exclusions={sorted(stale)}, duplicate={duplicate}")
        for member_name, member_type in zip(*types[name]):
            if member_name in excluded:
                continue
            for token in re.findall(r"\b\w+(?:::\w+)*\b", member_type):
                child = resolve(token, name, types, aliases)
                if child and types[child][0] is not None and child not in registered and child not in CUSTOM_CODECS:
                    errors.append(f"{name}: nested struct {child} has no Fields list")
    return errors, len(registered)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--check", action="store_true", help="check without modifying wire fields")
    parser.parse_args()
    errors, count = check()
    for error in errors:
        print(error)
    if errors:
        raise SystemExit(1)
    print(f"checkpoint field completeness: {count} structs covered")
