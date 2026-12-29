# FoC mod loading and data overrides

This walk supplies the loading contract for the real-mod scope check (legacy EAWR-1286),
tracked by the mod-loading walk (legacy EAWR-1427). It covers startup and demand-driven
file lookup, rather than a per-frame simulation service. Activation establishes the
search roots; archives and loose files supply bytes; XML registries admit definitions;
unit tables, scripts and asset caches consume those definitions.

Evidence is build-specific. A debug-build reading establishes the inspected path,
not every Steam release or the process-wide outcome after an assertion. Original
symbols, addresses and raw output remain in ignored research files. Evidence IDs
below identify plain-language source descriptions. `same` applies only to the
stated boundary; it never means that a whole mod is compatible.
Current-code comparisons were read at revision `4f2b47eb`; later changes need
their own qualification against these rules.

## Activation and file selection

Evaluate these stages at startup, then use the resulting file service for logical
reads. Root order and archive registration order are separate inputs.
Rows ML-05 to ML-09 were compared again when the search order was built (legacy EAWR-10255).

| ID | FoC rule | Source | Ours today and module |
|---|---|---|---|
| ML-01 | The inspected command-line parser recognizes `MODPATH=` and `STEAMMOD=` without case sensitivity in the option name; the original value is retained. Its token delimiters are space and double quote. This is not a general quoted-path parser. | Debug build EML-01. | **differs**, mod root: scanner/viewer options accept a supplied filesystem root or chain; they do not parse FoC's launch string. Normalize launch intent before a scope-check comparison. |
| ML-02 | A nonempty `MODPATH` value is appended to the registered root vector without deduplication. Lookup tries roots in insertion order; the first root containing a requested loose file wins. Repeated options can register multiple roots. | Debug build EML-01/EML-02. | **same** for ordered distinct roots, VFS/mod root: `src/vfs/vfs.cpp` `mod_chain_roots` supplies leaf, then parent roots. Its semicolon option and acceptance of a `Data` directory are project interfaces, not FoC command-line syntax. Every viewer mode, the UI gallery and the options screen included, mounts the whole chain. |
| ML-03 | `STEAMMOD` activation requires the Steam-build path, a nonzero user ID and a matching queried Workshop item. It services callbacks and sleeps 5 ms while awaiting query completion, with no timeout in this helper, then compares the parsed published ID and registers the matching item's folder. No match adds no root. | Debug build EML-03. | **missing**, mod root: there is no native published-ID-to-installed-folder adapter. The scope check can supply a legally installed folder directly; subscription/download behavior is a separate setup stage. |
| ML-04 | Alternate-root lookup recognizes exactly `./Data/`, `.\Data\`, `Data/` and `Data\`, ignoring case in that prefix. It removes the prefix and probes `<root>\Data\<suffix>` in root order. Other names are not automatically redirected into each mod. | Debug build EML-02, including the four-entry prefix table. | **differs**, VFS: canonical logical names and mounted `data` prefixes replace native prefix routing. Audit callers that use bare or absolute paths separately from normal `data/...` requests. |
| ML-05 | An ordinary read tries registered mod loose files, then the requested native disk path, then all mounted public archives, then registered fallback loose files. First successful open wins; exhaustion returns false. Therefore a parent-mod loose file or a current-game loose file can beat a mod archive. | Debug build EML-02/EML-04; debug-build rig run EML-R1. | **same**, VFS: `resolve_manifest_chain` and `Vfs::mount` search the loose files of every current root, then the current game's archives, then the base game's archives and loose files. The rig runs covered a mod loose file against archives, including a parent mod's loose file against the leaf's archive; the current-game and fallback loose-file positions rest on the read. |
| ML-06 | An archives-only read skips both mod/current disk lookup and fallback disk lookup. It succeeds only from a mounted public archive. Ordinary read overloads inspected here pass false for this flag. | Debug build EML-04. | **missing** as a caller-selectable read policy, VFS: `Vfs::open` uses the mounted effective winner. No FoC caller requiring this policy is qualified by this walk. |
| ML-07 | Startup loads the fallback game's manifest and its `Patch.meg`, `Patch2.meg`, `64Patch.meg`, then the current manifest and the same three patch slots. Each manifest contributes nonempty declaration values in XML order. There is no archive-directory glob on this path. | Debug build EML-05/EML-06; debug-build rig run EML-R1. | **same**, VFS: `resolve_manifest_chain` registers the base game's manifest and patch slots, then the current manifest and the same slots. ML-48 covers the audio archives. |
| ML-08 | Every successfully added archive is inserted at the front of one archive list. Public lookup walks that list from the front and returns the first matching entry. Registration names compare case insensitively; re-registering a manifest name does not move it, but the patch slots rank at their own place even when the manifest lists them (EML-R1). An unavailable archive is diagnosed and not inserted. | Debug build EML-06; debug-build rig run EML-R1. | **same**, VFS: one registration history ranked across roots; a later registration wins and a repeated name does not move, except that a patch slot takes its own place. The rig run showed the game's `64Patch.meg` winning over a mod's manifest archive, `Patch.meg` and `Patch2.meg`, and a mod's own `64Patch.meg` taking its place. |
| ML-09 | The current `./Data/MegaFiles.xml` is itself opened through the file service. Its winning file supplies the whole declaration list. Declared archive paths are then opened through that service too. Startup does not independently load a manifest from every registered mod root; a loose-only mod need not supply its own manifest on this path. A failed manifest read contributes no declarations in the inspected helper. | Debug build EML-02/EML-05/EML-06; debug-build rig run EML-R1. | **same** for manifest selection, VFS: the first current root with a manifest supplies the whole list and later ones are not read; an archive it omits is not mounted. A manifest-less mod root still supplies loose files (`EAWR-VFS-0012`) and any archive named by the list or a patch slot. Base and expansion roots still require a manifest. |
| ML-10 | Archive lookup trims surrounding whitespace, uppercases the name, converts `/` to `\`, splits folder/leaf and removes a leading `.` and leading separator at the inspected split boundary. It searches the CRC table for that reconstructed name without a full-name comparison after a hit. Internal `.`/`..` components are not collapsed by this helper. | Debug build EML-07. | **differs**, VFS: `canonicalize` uses ASCII lowercase, resolves internal dot components and rejects escape/absolute/drive paths; archive indexing compares canonical names rather than using CRC as sole identity. These validation policies must remain explicit. |
| ML-11 | Loose-file opens use the native Windows file API; the alternate-root prefix test is case insensitive. That is separate from the archive name transformation in ML-10. | Debug build EML-02/EML-04. | **differs**, VFS: loose trees are indexed by portable canonical names and case collisions are rejected deterministically. Native case-sensitive-directory settings, non-ASCII folding and ambiguous collisions remain unverified. |
| ML-12 | Failure to find bytes returns a failed open; the file service does not synthesize a replacement asset. Assertions, warnings, omitted definitions and visual fallback are decisions of the caller. | Debug build EML-04/EML-06; XML and text callers below. | **same** at the VFS boundary: `Vfs::open` returns a not-found diagnostic; loaders and renderer routes decide the consequence. Successful fallback at a later stage must not hide this outcome. |
| ML-13 | Both launch activation paths derive shader and terrain-shader directories from each supplied mod root. The effect path manager appends supplied directory strings to its vector without deduplication. Registration alone does not qualify effect search or include order. | Debug build EML-01/EML-03/EML-14. | **missing**, asset caches/material admission: current viewer adapters and `docs/shaders.md` qualify known material families and bounded translation routes, without equivalent dynamic mod effect-root registration (legacy EAWR-1483). |
| ML-14 | The Workshop query callback marks completion even on query failure. Item loading requires state bit `0x04` present, bit `0x02` absent, a successful folder query with a 1024-byte buffer and a nonempty returned path. The retained path is uppercased, `/` becomes `\` and a trailing `\` is appended if absent. The item must then be recognized as FoC-tagged; other results are removed before published-ID activation. The meanings of the service state bits are not inferred here. | Debug build EML-13/EML-16. | **missing**, Workshop/mod-root setup: no queried-item activation/filter adapter (legacy EAWR-1444). A directory supplied directly is a separate setup contract; query failure and unavailable items need distinct setup outcomes. |
| ML-15 | The inspected manifest helper consumes each root child's nonempty value without checking the root or child tag name. Its XML reader trims value whitespace, rejects a root without children and rejects multiple roots. This is a parser boundary, not permission to invent archive names. | Debug build EML-06. | **differs**, VFS: `resolve_manifest_mount` requires the expected manifest root and `File` child shape. Keep stricter admission policy explicit in compatibility diagnostics (legacy EAWR-1441). |

The remaining VFS differences, in ML-04, ML-06, ML-10 and ML-11, are tracked together (legacy EAWR-1441).
Native launch/Workshop resolution is separate setup work (legacy EAWR-1444).

Workshop folder handling is qualified by ML-14. Neither the root
vector nor a command-line token establishes a Steam dependency ordering rule.
The meaning of a supplied leaf/parent chain in our tools should be recorded in
the report, along with each root's effective provenance.

## XML admission and inheritance

| ID | FoC rule | Source | Ours today and module |
|---|---|---|---|
| ML-16 | A GameObject registry is an ordered list of files. Only admitted files contribute definitions; discovering an unrelated XML file does not activate its objects. | Debug build; XML registry audit AU-133, R-07/R-09. | **same**, XML loaders: `src/data/xml.cpp` `load_catalog`; physical inventory is separate from activation. |
| ML-17 | A registry or included XML path selects one winning file through the file service. A mod replaces that entire file; this path does not merge corresponding nodes from weaker versions. An omitted stock include in a replacement registry is not automatically reintroduced. | Debug build EML-04/EML-08; R-07. | **same** after file selection, XML loaders: `load_catalog` opens one VFS winner per registry and include. |
| ML-18 | GameObject and hardpoint registry entries use `File` and resolve relative to the XML data directory. Hardpoints first store admitted include names by filename CRC, then parse in ascending map-key order; that is not GameObject list order. The key is the standard CRC-32 of the `File` text as written (no case or slash change, no path prefix, extension kept), ascending as an unsigned number; entries with an equal key are one entry and the later one stays. The hardpoint startup path assigns each uppercase-name CRC binding, replacing an earlier binding. | Debug build EML-08; R-07. | **same** within a layer, XML loaders: `load_catalog` reads the hardpoint files in key order and `index_winners` lets a later hardpoint binding replace an earlier one. Layer precedence remains a project policy (DEV-6). |
| ML-19 | A missing object include produces a diagnostic and assertion in the debug build. If that assertion returns, the include is omitted and later entries are attempted. A failed registry read returns failure. | Debug build; R-07, AU-133. | **differs**, XML loaders: `load_catalog` retains outcomes but returns a catalog with diagnostics for a bad registry; runtime diagnostic enforcement is incomplete (legacy EAWR-793). An omitted missing include contributes no objects in both. |
| ML-20 | Inheritance is attempted before registering a new name. It requires a previously completed base. An earlier completed object with the same name may supply that base. | Debug build R-08; FoC retail R-11. | **differs**, XML loaders: `src/data/xml_merge.cpp` resolves the selected catalog definitions on demand, without FoC's registration sequence. A type that names itself over an earlier type of the same name is refused instead of taking that one as its base (legacy EAWR-1431). |
| ML-21 | Registering a duplicate object name keeps the earlier public binding; the debug build asserts. File precedence does not turn this into last-object-wins. | Debug build R-08; FoC retail R-11. | **partial**, XML loaders: `index_winners` keeps the first game-object definition within a layer; layer precedence remains a project policy. Stock contains 123 duplicate-name groups across categories, including nested abilities; it has no same-category top-level game-object duplicates. Separate table entries for index walks remain open (RGC-187). |
| ML-22 | An isolated self-base cannot complete itself. At most ten parse passes run; after the first pass, only files owning incomplete types are parsed again. Successful loader return alone does not prove every type completed. | Debug build R-09, AU-133; FoC retail R-11. | **differs**, XML loaders: a type that loops, or that ten passes leave incomplete, resolves with its own authored values (`src/data/xml_merge.cpp` `Catalog::resolve_in`, RGC-74); a missing base is still a resolution error, which each caller skips (legacy EAWR-1431). |
| ML-23 | A variant starts with a full copy of its base and applies its own tags in document order. For a scalar, the last effective authored occurrence wins. | Debug build AU-80; unit-data retail parse facts. | **same** for ordinary nonempty scalar overrides, XML loaders/unit tables: `Catalog::resolve`, `EffectiveObject::value`, `src/units/unit_support.cpp` `Object::single`. Copy-dependent and list exceptions follow below. |
| ML-24 | Empty tag values and `TBD` leave the previous or inherited value unchanged. Object-type files are read with leading and trailing whitespace trimmed, and the check runs before the tag is looked up, so it covers every object-type tag whatever its parser: a whitespace-only value is empty, and a variant's blank `Space_Layer` keeps its base's layer. | Debug build AU-80, E2062-01..03. | **partial**: M2 `Object::single` uses shared `retail::single` to skip placeholders, including inherited `Space_Layer`; zero-radius static scenery without obstacle behavior remains untracked. Generic XML replacement still retains an empty authored occurrence (legacy EAWR-273). |
| ML-25 | A boolean is true for `1` or a value starting with Y or T, ignoring case; other values are false. Numeric parsers accept a leading numeric value and ignore trailing text. | Debug build AU-80/AU-81; unit-data retail parse facts. | **differs**, unit tables: `boolean` accepts only yes/true/1 and no/false/0; `number` requires a valid fixed-point decimal with an optional float suffix (legacy EAWR-273). |
| ML-26 | `Squadron_Units` appends per ordinary occurrence, but the first authored member token in a variant replaces its inherited list; later tokens/occurrences append. Omission or empty text preserves inherited members. `Starting_Spawned_Units_Tech_0` and `Reserve_Spawned_Units_Tech_0` append per occurrence and onto inherited lists; a spawned-unit occurrence consumes its first type/count pair. [WAR-84](gc-autoresolve.md) corrects the earlier shared inherited-append interpretation and extends the strength-related policies. | Squadron member replacement: fresh debug build G4-AR12. Starting/reserve pair append: AU-82, corroborated by fresh G4-AR12 binding, parser and variant-copy reads. | **same** for squadron member replacement and placeholder-only inheritance: `retail::list` and `src/units/unit_tables_profiles.cpp` `load_squadron`. **differs** for inherited spawned rows: M2 `Object::list` selects the most-derived authoring layer and omits base-layer lists (legacy EAWR-273). |
| ML-27 | `Squadron_Offsets` and `Fire_Inaccuracy_Distance` append in a base type; each authored occurrence in a variant replaces that list, leaving the variant's last occurrence. The string lists `Behavior` and `SpaceBehavior` follow the same rule. | Debug build AU-82; E2062-04 for the string lists. | **differs**, unit tables: `Object::list` returns every occurrence from the selected layer, including every variant occurrence (legacy EAWR-273). For gameplay, `rebuild_behavior_lists` in `src/data/xml_registry.cpp` joins a base type's repeated `Behavior`, `LandBehavior` or `SpaceBehavior` tags in document order. A variant's last real occurrence stands. The catalog retains every authored node and rebuilds the gameplay list after overrides, including changes to the parent. `LandBehavior` follows by analogy (the audit names the other two). Repeated names stay in the list; what the original does with a behaviour listed twice is open (UFS-04), and no reader here counts them. Stock base types that repeat one: `N_Small_Ground_Base_Shield_Build_Pad`, `Prop_Good_Ground_Area`, `Prop_MoistureCollector`. No stock variant repeats a string-list tag; `Escort_TIE_Fighter` repeats `Fire_Inaccuracy_Distance`, which M2 reads only for hardpoints, not a craft's object weapon (DG-24). |
| ML-28 | The inspected GameObject leaf-tag mapper uppercases the key for CRC-table lookup. Empty values return success without mutation; a nonempty unknown key returns false. The ordinary leaf caller does not log that false result; the nested `SubObjectList="Yes"` path does warn on a failed mapping. Unknown tags therefore do not all share one warning policy. | Debug build EML-09; AU-80. | **differs**, XML loaders/tag registry: `src/data/xml_registry.cpp` preserves unknown nodes with diagnostics rather than applying this original dispatch policy. The scope census should keep those useful diagnostics and separate them from FoC acceptance. |
| ML-29 | The inspected GameObject parser asserts that a name fits below 128 bytes, and the ordinary mapped tag key below 256 bytes. Hardpoint definition names must fit below 256 bytes. These are debug assertions before fixed-buffer copies, not verified release-build recovery rules. | Debug build EML-08/EML-09. | **differs** on purpose, XML loaders: longer names load whole and each gets one `EAWR-LOAD-0019` load note (tags: the definition's direct children). The release build's behaviour is unverified. |
| ML-30 | The shared inspected XML reader rejects a document with a root but no child nodes, multiple roots or a reported element syntax error. Those are read/parse failures, distinct from an absent include. Full rule set in ML-30a. | Debug build EML-06/EML-08. | **differs**, XML loaders: `load_catalog` accepts an empty correctly named registry, while `src/data/xml_registry.cpp` `parse_document` handles malformed XML separately. Preserve the distinction and qualify empty-root compatibility: diagnostic enforcement (legacy EAWR-793), regression coverage (legacy EAWR-799). |
| ML-30a | XML R-12, reader. The reader skips everything up to the first `<` and requires it to open a declaration (`<?`), else the file fails ("missing the standard xml header"). Text before the root element is skipped. The element after it is the root; a different end-tag name, an end of file inside an element, an attribute without `="`, a `--` inside a comment, or a root with no child elements fails the read. After the root, any `<` that does not open a comment fails it as several roots (text, whitespace and comments are fine). Text mixed in after child elements is skipped with a debug message and is not an error. Entities and CDATA are not processed. A failed read is returned to the caller; the game-object loader then creates no object from that file ("can't create objects from game object database file") and goes on with the next one. The debug build also pops a message box; no release-build behaviour is verified. | Debug build EML-06/EML-08 (reader entry, element, value, attribute and comment functions, and the game-object database loader's use of the result). | **same** for a registered file: it is dropped whole with an `EAWR-LOAD-0004` note. **Differs** (more lenient, kept): a registered file with a single root and no declaration, single-quoted attributes or a space before `=` loads here. **Differs**, unreferenced files: the reader never opens a file that no registry names, so the inventory pass's parse failure of such a file is a diagnostic only, with no load note. Checked against the 25 files of the Remake 4.0 / Fall of the Triumvirate / Holdouts chain: none is registry-listed (one is only named inside a registry comment), and a port of the original reader fails every one of the 25 as well (mismatched or unclosed end tag, several roots, or no declaration). |
| ML-55 | The inspected document header reader scans to the first opening angle bracket, requires a question mark immediately after it, then skips through the next closing angle bracket without checking declaration name, version or encoding. This describes the header routine only; whole-document outcomes for variants remain unverified. | FoC debug-exe walk, header routine and assembly; capture pending. | **partial**, XML loader: after a strict parse failure it retries an initial processing instruction after optional BOM and whitespace, emits a load note when the retry succeeds, and preserves byte positions. |

Hardpoint category policy is tracked separately (legacy EAWR-1442); the original
name thresholds need safe compatibility validation (legacy EAWR-1443). Useful unknown
tag diagnostics should remain in the scope census (legacy EAWR-793).

## Hardpoint and object field admission

| Rule | Original behaviour | Evidence | Remake comparison |
|---|---|---|---|
| HPA-01 | Object-definition and hardpoint fields have separate typed name tables. Entry loading dispatches to the table for that scope; an unknown nonempty key has no typed destination or fallback into the other scope. `Fire_Category_Restrictions` and `Fire_Inaccuracy_Distance` register only for hardpoints, so authoring them directly on `TransportUnit`, `UniqueUnit` or `Props_Story` does not configure an object weapon. Conversely, object-definition `Projectile_Types` does not configure a `HardPoint`; its valid projectile field is `Fire_Projectile_Type`. | Debug build: both entry readers, scope-specific table dispatch and failed-key lookup; ET-T053 and ET-T060. | **same** for these misplaced fields: they remain inert. Object weapons use their own registered data, including `Targeting_Fire_Inaccuracy`; ordinary hardpoints keep their separate category, scatter and projectile consumers. This rule establishes no general policy for unrelated unknown fields; it is applied per field from the tag-table sweeps: a field in the hardpoint table (ET-T060) and not in the object-definition table (ET-T053) is inert when authored on a space object class. Registered that way for `Allow_Opportunity_Fire_When_Idle`, `Allow_Opportunity_Fire_When_Targeting`, `Defend_Mode_Weapon_Delay_Multiplier`, `Fire_Category_Restrictions`, `Fire_Cone_Height`, `Fire_Cone_Width`, `Fire_Inaccuracy_Distance`, `Fire_Max_Recharge_Seconds`, `Fire_Min_Recharge_Seconds`, `Fire_Projectile_Type`, `Fire_Pulse_Count` and `Fire_Range_Distance` (the stock Hutt and unique-unit ships that author the defend-mode delay multiplier on the object configure nothing; the per-hardpoint ability delay multipliers of a `HardPoint` remain separate todo rows). |

## Lua lookup

| ID | FoC rule | Source | Ours today and module |
|---|---|---|---|
| ML-31 | General startup registers `Data/Scripts/Library/`, `GameObject/`, `FreeStore/`, `Miscellaneous/` and `Story/`, in that order under `Data/Scripts/`. These roots feed logical file lookup, so mod precedence comes from ML-05, rather than a second independent Lua mod-root order. Mode-specific additions are separate. | Debug build EML-11; L-03/L-07. | **same** for galactic object scripts (`GalacticObjectScripts`, `src/campaign/galactic_story_scripts.cpp`): all five folders in this order (legacy EAWR-13008). **Differs** elsewhere, Lua host integration: authoritative space AI admission/configuration is a bounded stock closure and does not admit every general/story root. The P0 host's configured paths do not establish space-session admission (legacy EAWR-1429). |
| ML-32 | Each script instance owns an isolated state and loaded-module set. Loading a module in another instance does not populate this instance's cache. | Debug-build Lua audit; L-01. | **same**, Lua host: `src/script/authoritative/scheduler.cpp` creates a state per instance. |
| ML-33 | `LUA_PATH` begins `./?.lua;./?.lc`; configured directories follow in insertion order, with `.lua` before `.lc` for each. A trailing slash is added only when neither slash kind ends the directory; duplicate directories compare exactly. A state copies the path at creation. | Debug build; L-03. | **differs**, Lua host: authoritative `bindings.cpp` `find_module` searches that pattern order but concatenates raw directories without normalization and does not publish `LUA_PATH` (legacy EAWR-817). |
| ML-34 | `require` uses the module name verbatim as the `_LOADED` key and substitutes it verbatim for each `?`. A truthy cached value returns immediately. The first loadable module executes; nil/no result becomes true, false is stored but does not count as a cache hit, and failure is not cached. | Debug build; L-03a. | **same** for these cache/execution rules, Lua host: authoritative `require_module`; available module bytes are restricted to a preloaded session manifest. |
| ML-35 | A found script that fails compilation stops module search with that error. Module execution temporarily publishes `_REQUIREDNAME`; no automatic in-progress cache entry breaks recursive same-name loads. | Debug build; L-03a. | **same** at this boundary, Lua host: authoritative `require_module` loads the first manifest hit, propagates failure, and sets/restores `_REQUIREDNAME`. |
| ML-36 | Lua file opens, including `loadfile` and `dofile`, use the logical file callback. `loadstring` reads supplied bytes. There is no separate native-filesystem authority implied by the Lua API. | Debug build; L-03b/L-07. | **differs**, Lua host: the P0 host routes file functions through VFS, while the authoritative sandbox provides `require` from a session manifest and removes `loadfile`/`dofile` (legacy EAWR-1429). |
| ML-37 | The inspected x64 installation selects text-source scripts from `64Patch.meg`; old compiled chunks fail its required 8-byte `size_t` ABI. | Debug-build chunk audit L-06 plus installed data; build-specific. | **same** for text modules admitted to the authoritative host. Older chunk conversion in `src/script/pglua.cpp` is a separate compatibility route, not evidence that FoC executes the old chunks. |
| ML-38 | A module dependency is looked up when the script requests it through the configured logical file interface. An otherwise valid dependency is not restricted to a fixed list of stock AI plan names. | Debug-build Lua audit; L-03a/L-03b/L-07. | **partly matches**, Lua host integration: the battle and campaign scoring instances pin every `.lua` of the `Library` and `Miscellaneous` directories their scheduler searches (one shared helper, `scoring_script_directories` / `pin_script_directories`, no module list), so a scoring module's sibling dependency resolves; a module outside those directories is still refused (legacy EAWR-6815). The galactic auto-resolve and AI contrast load (`PGAICommands` base definitions) reads every `.lua` of the `Library` directory its scheduler searches through the same enumeration (`read_script_directories`, no module list), so a mod's own copies of the base scripts may `require` any other library module, a subfolder module and a differently cased name included (legacy EAWR-6900, EAWR-6897). **Still missing**: `src/script/foc/tactical_ai_loading.cpp` `required_modules`/`selected_plans` and `src/skirmish/ai.cpp` admit a stock closure to the authoritative manifest; a mod's new dependency needs admission before execution. Preserve bounded, deterministic loading when extending that closure (legacy EAWR-1429). |

## Asset, text and audio admission

These rules end at asset acquisition. Rendering, voice allocation and runtime
event selection are owned by their behavior contracts.

| ID | FoC rule | Source | Ours today and module |
|---|---|---|---|
| ML-39 | A model request first uses a normalized name to search cached renderables, then emitters, with case-insensitive first-match selection. Only a miss with demand loading enabled attempts acquisition. The file loader tries the supplied name, then registered search-directory candidates in insertion order, using ordinary logical reads; a failed acquisition contributes no decoded resource. The request has a second constructed-name retry: a stored base string, the normalized name and `.alo` (instruction listing; content of the base string unverified, ANR-02/ANR-03 in [asset-name resolution](../asset-name-resolution.md)). | Debug build EML-17. | **differs**, asset caches: `src/scene/scene_assets.cpp` probes a fixed model directory and caches successful and failed model loads by supplied logical path. There is no equivalent demand-loading gate or original normalized renderable/emitter lookup contract (legacy EAWR-1497). Decoder/render behavior remains separate. |
| ML-40 | The name-based texture loader tries the supplied name, then a `.dds` candidate constructed by its dot-token operation. A final lookup miss logs a warning and returns a lazily created shared default texture only when the caller requested fallback; otherwise it returns no texture. Decode failure is a separate boundary. | Debug build EML-15. | **differs**, asset caches: scene, unit, effect, particle and in-battle interface textures share one name rule, `resolve_texture` (`src/assets/asset_name_resolver.cpp`, ANR-01 and its listed deviations); a name written with an extension tries that file first, then its `.dds`; the in-battle interface, which used to try `.dds` first for every name, now does so only for a name without an extension (`dds_first_name`). One file is chosen by name and a decode failure never moves on to a sibling. The shared default texture for a final miss is still absent (legacy EAWR-2614). |
| ML-41 | The shared asset-name helper lowercases the name and removes dot suffixes within its leaf, stopping at a directory separator and retaining the directory portion. Texture requests check that normalized cache key before file loading and insert a returned resource; no resource means no insertion on this path. The subordinate texture finder tries its current candidate, then registered texture paths in order through ordinary reads. Its exact concatenation treatment needs a separate trace because call arguments are incomplete in the decompile. | Debug build EML-18. | **differs**, asset caches: scene caches and viewer texture caches use supplied or resolved logical paths, often including the extension, with route-specific failed-load retention. A correct VFS winner does not establish equivalent cache identity or miss behavior (legacy EAWR-1497). |
| ML-42 | A successful 3D asset acquisition reads one winning file into a memory-backed chunk reader. That stream dispatches model, animation and emitter chunks; the inspected path does not combine matching chunks from weaker copies of the file. Cached resource selection precedes acquisition under ML-39. | Debug build EML-17/EML-19. | **same** for whole-file byte acquisition, asset loaders: `src/assets/model.cpp` reads one VFS winner, and `apps/viewer/src/map_mode_particles.cpp` opens one selected file before `particles::load_alo`. Shared original cache dispatch, emitter/renderable identity and decode/application parity are not established by this bounded match. |
| ML-43 | Startup tries the requested `MasterTextFile_<language>.DAT`; if missing and the request is not English, it tries English, then the eleven language slots in enum order. If none opens, the debug path diagnoses/asserts and restores the original requested language. | Debug build EML-10. | **same** for requested, then English: `src/data/ui/text_database_vfs.cpp` `load_language_text_database`, with one `EAWR-UI-0105` warning naming the file read. **differs** for the third step: the order of the original's language list is unverified, so another installed language is taken alphabetically. The file is used whole, with no per-key merge from a weaker layer; a damaged file is an error, not a missing one. |
| ML-44 | The chosen language database is opened and loaded as one complete file: count, record headers, UTF-16 text and ID bytes. The inspected loader does not merge missing mod keys from weaker database files. | Debug build EML-10. | **same** after selection, text assets: `load_text_database` reads one VFS winner and `TextLookup` reports an absent key. Missing-key presentation and collision selection are separate qualification questions. |
| ML-45 | The inspected map-loading entry opens the supplied map filename through an ordinary logical read, copies the selected file into a memory-backed chunk reader and loads that single stream. A failed open diagnoses/asserts and returns false if the assertion returns. This entry does not merge weaker maps or select another map on an open failure. | Debug build EML-20. | **same** at file acquisition, map assets: `src/assets/map.cpp` `load_map` opens the supplied VFS path and reports failure; map discovery, selected-name construction, chunk interpretation and battle startup need their own outcomes. |
| ML-47 | SFX event admission reads one winning registry and opens its `File` entries through the file service. The inspected startup keeps a list in admission order for parsing; it does not merge weaker copies of the same XML file. Preset application occurs during event parsing. | Debug build EML-12; audio audit BA-01/BA-02 (AU-01/AU-02). | **same** for whole-file selection and admitted-file order, XML/audio loading: `src/data/xml.cpp`, `src/presentation/audio/sfx.cpp`. Duplicate event binding, localized sample mounts and sample-cache fallback are not qualified by this row. |
| ML-48 | 2D audio startup adds fallback nonlocalized, current nonlocalized, fallback selected-language and current selected-language archives in that order as public archives. 3D startup adds fallback then current nonlocalized archives. A missing required registration diagnoses/asserts and returns false on the inspected path; optional archive validation has separate failure cleanup. These registrations feed the global archive history, rather than an independent per-layer audio winner. | Debug build EML-21. | **partial**, VFS/audio setup: `resolve_manifest_chain` registers the three conventional English/non-localized names after the patch slots, base before current. There is no selected-language stage or required-registration outcome (legacy EAWR-1498). |
| ML-49 | The inspected audio-driver file callback constructs a logical file and performs its read-open. A miss disposes the file and returns failure; a successful open returns that file handle. It does not invent substitute sample bytes. Event/sample-cache decisions happen outside this callback. | Debug build EML-22. | **same** for byte-open success/failure, audio assets: `apps/viewer/src/battle_audio_prepare.cpp` `sample` opens VFS bytes before WAV decoding and records a missing or undecodable sample. The event-to-sample name rule is BA-30 ((legacy EAWR-1708): names as written, ML-04 for Data-rooted names, decoder chosen by content); cache/reload parity remains unverified. |
| ML-52 | The generic texture-file route creates a 2D resource, reads the complete file buffer and passes that buffer to an in-memory image decoder. PNG and JPEG content is supported independently of the filename suffix, including PNG content named `.tga`. Filename retry and optional default selection remain the separate ML-40 boundary. | Debug build EML-23; [documented image-decoder formats](https://learn.microsoft.com/en-us/windows/win32/direct3d9/d3dxcreatetexturefromfileinmemoryex). | **same** for the measured PNG/JPEG content boundary: `src/assets/texture.cpp` selects these codecs by signature, inspects dimensions before allocation and emits RGBA8. The texture pixel budget is an explicit implementation safety limit. The resource API remains 2D; volume/cube parity is not qualified by this row. |

## Capacity qualification

| ID | FoC rule | Source | Ours today and module |
|---|---|---|---|
| ML-50 | The inspected text loader requires a positive 32-bit record count and dynamically allocates record/text/ID arrays. Each text length must be below 4096 UTF-16 units and each ID length below 4096 bytes; the debug build asserts before reads into fixed temporary buffers. No universal maximum record count is established here. | Debug build EML-10. | **differs** on purpose, text assets: `load_text_database` keeps a zero-record file and longer texts or keys within its 512 MiB safety bound, and reports each case in one `EAWR-UI-0102` warning per file. |
| ML-51 | A category/distance row in `Fire_Inaccuracy_Distance` or `Targeting_Fire_Inaccuracy` is appended only when its category names resolve. The category token can be a compact mask such as `Fighter\|Bomber`: the mask converter splits names on pipes, commas and whitespace and ORs their resolved bits. Any unknown member produces a diagnostic and omits the whole row; it does not reject the weapon or object, retain partial bits, create a zero-mask row, or apply its distance to all targets. The outer row reader takes the first category token and distance token using comma/whitespace separators. Name lookup trims surrounding whitespace and matches the uppercase name in the loaded category dictionary; it supplies no spelling aliases. Valid rows retain their order, and the first row whose mask intersects the target supplies its distance (DG-24). | Debug build: category/float-list parser, bitfield and category-name conversion, and hardpoint inaccuracy lookup; typed tag inventory ET-T060/ET-T053. | **same** for compact-mask resolution and unknown-row admission in `src/units/unit_tables_decode.cpp` and `src/units/unit_combat.cpp`. The loader records an unresolved diagnostic so strict stock-data checks still reject accidental unknown names. `Fire_Category_Restrictions` uses a separate string-list path, settled by ML-53; category masks and priority/category lists are outside this parser rule. Variant occurrence replacement remains the ML-27 seam. |
| ML-53 | `Fire_Category_Restrictions` is stored as a list of name strings when the hardpoint entry is parsed and resolved one name at a time against the loaded category dictionary (debug build: after parsing; ours: at hardpoint parse, which needs the category dictionary loaded first, and it always is). A name the dictionary does not contain produces an error report and is skipped: the other names still contribute their bits, and the hardpoint loads. At fire time the weapon is refused only when the target's category mask intersects the accumulated bits, so an unresolved name never matches a target. A mod that replaces the category dictionary and keeps older names in its hardpoints therefore loses only those names' restrictions. | Debug build: hardpoint-data parse and post-parse category resolution, category-restriction test at fire time; typed tag inventory ET-T060. | **same** in `src/units/unit_tables_profiles.cpp` (unknown name reported once per hardpoint, authored names retained for identity) and `src/units/unit_combat.cpp` (unknown names add no bit). The loader records an unresolved diagnostic so strict stock-data checks still reject accidental unknown names. |
| ML-54 | A projectile type that does not author `Projectile_Rocket_Straight_Distance`, `Projectile_Rocket_Curve_Distance` or `Projectile_Rocket_Curve_Offset` keeps the value its object type carries before the XML entry is parsed: 40, 50 and 30. The three inputs are independent; an authored value replaces only its own default, and a ROCKET projectile is never refused for omitting them. Other flight defaults of the same type (maximum flight distance 50, lifetime unlimited) are unchanged by this rule. | Debug build: object-type constructor defaults and the tag-table member offsets of the three rocket tags (consecutive members in that order). | **same** in `src/units/unit_combat.cpp` (absent inputs default per input, with a once-per-projectile warning in lenient loads) and `src/campaign/space_entry_stock.cpp` (reachable-rocket check uses the defaulted curve distance). Stock rockets author all three, so stock content is unchanged. |

A collection's initial reserve, an allocator's block size, an on-disk integer
width and a rejection threshold are different facts. Do not report a pool's
initial allocation as a maximum object count. The following are current project
bounds to measure independently in the scope check; they do not establish FoC
limits:

| Boundary | Current bound and code |
|---|---|
| Active archive tables | 4,000,000 filename/entry records; 256 MiB cumulative name bytes, `src/vfs/vfs_archive.cpp` |
| Archive manifest | 4 MiB, `src/vfs/vfs.cpp` `resolve_manifest_mount` |
| VFS asset read | 2 GiB, `src/vfs/vfs.cpp` |
| Portable model/animation/texture readers | 512 MiB file, 16,777,216 collection entries and 256 nesting levels, `src/assets/asset_internal.hpp` and the [asset contract](../../asset-formats.md) |
| Text database | 512 MiB, `src/data/ui/text_database.cpp` `load_text_database` |
| Hardpoints per tactical type | 255, `include/eawr/sim/tactical/durability.hpp`; validated in `src/sim/tactical/durability.cpp` |
| Ordinary abilities per tactical type | 2, `include/eawr/sim/tactical/abilities.hpp`; validated by unit and tactical loaders |
| Replay initial entities | 1,000,000, `include/eawr/sim/replay.hpp`; this is a replay bound, not an XML type-count limit |

No universal supported-mod size follows from these separate bounds. Measure
definition count, admitted script bytes, decoded assets, live entity/hardpoint
counts and peak memory separately.

## Additional hardpoint editor annotations

| Rule | Original behaviour | Evidence | Remake comparison |
|---|---|---|---|
| HPE-02 | Runtime hardpoint field conversion uses the child element's text. For the fields below, `Editor_Ignore`, `Editor_Mod_Addition` and `Editor_Mod_Multiplication` attributes do not disable the element or transform its value. Boolean, integer and float conversion use text directly; category/float lists and string sequences tokenize the same text. These attributes remain editor metadata even when their text is a valid runtime number. | Debug build: hardpoint entry mapping, typed scalar and list conversion, and separate exact-name XML attribute lookup; ET-T060, ML-51 and ML-53. | **same** visible result: ordinary runtime field loading applies no editor arithmetic or suppression. Each field's own inheritance, parsing and tactical consumer rules remain separate. |

This rule covers the additional audited attribute pairs below. It does not
establish that arbitrary XML attributes are ignored.

| Hardpoint field | Ignored editor attributes |
|---|---|
| `Allow_Opportunity_Fire_When_Idle`, `Allow_Opportunity_Fire_When_Targeting` | `Editor_Ignore` |
| `Fire_Category_Restrictions` | `Editor_Ignore` |
| `Fire_Inaccuracy_Distance` | `Editor_Ignore`, `Editor_Mod_Addition`, `Editor_Mod_Multiplication` |
| `Fire_Max_Recharge_Seconds`, `Fire_Min_Recharge_Seconds` | `Editor_Ignore`, `Editor_Mod_Addition` |
| `Fire_Min_Range_Distance` | `Editor_Ignore` |
| `Fire_Pulse_Count`, `Fire_Pulse_Delay_Seconds` | `Editor_Ignore`, `Editor_Mod_Multiplication` |
| `Fire_Range_Distance` | `Editor_Ignore`, `Editor_Mod_Addition` |
| `Randomize_Between_Fire_Bones` | `Editor_Ignore` |
| `Turret_Elevate_Extent_Degrees`, `Turret_Rotate_Extent_Degrees` | `Editor_Ignore` |

## Evidence and unresolved qualification

Fresh evidence IDs describe these debug-build paths. The private evidence index
records the read-only query receipts and exact inspected sources; it is ignored.

| Evidence | Inspected boundary |
|---|---|
| EML-01 | Command-line token processing and mod-root registration |
| EML-02 | Alternate loose-root opener, registered roots and accepted prefix table |
| EML-03 | Steam published-ID activation and queried item selection |
| EML-04 | Ordinary/archives-only logical read dispatch and failure return |
| EML-05 | Startup manifest and patch registration sequence |
| EML-06 | Manifest value traversal, archive registration and public archive lookup |
| EML-07 | Archive path transformation and CRC-table lookup |
| EML-08 | Hardpoint master list admission, CRC file order and definition binding |
| EML-09 | GameObject leaf/nested tag dispatch and name/key assertions |
| EML-10 | Startup language availability selection and complete text database loading |
| EML-11 | General startup Lua directories and script path registration |
| EML-12 | SFX registry admission and ordered parsing list |
| EML-13 | Workshop result completion and FoC classification filter |
| EML-14 | Effect directory append/clear |
| EML-15 | Name/file texture entry points, DDS retry and optional shared default |
| EML-16 | Workshop item state gates, folder query and returned-path normalization |
| EML-17 | Cache-first model request, demand-load gate and ordered 3D file acquisition |
| EML-18 | Shared asset name normalization, texture cache and ordered texture finder |
| EML-19 | One-stream model/animation/emitter chunk dispatch |
| EML-20 | Supplied map file open and one-stream handoff |
| EML-21 | 2D/3D public audio archive registration and required-registration failures |
| EML-22 | Audio-driver file-open callback and byte-open failure |
| EML-23 | Generic 2D texture creation, complete file-buffer acquisition and content-based image decoding |
| EML-R1 | Debug-build runs with two synthetic mods, alone and chained: which copy of a script or XML file is read (legacy EAWR-10255) |

Older AU/R/L citations refer to the named XML/unit/Lua/audio contracts and audits
linked below. Their retail observations qualify only the build and scenario
recorded there. The walk itself performed no retail run or real-mod install; EML-R1 was added later.

The following are **unverified**, not claims that FoC follows our current policy.
The source for each is an unresolved query/capture boundary. Do not assign a
same/differs verdict until the original side is established.

| Question | Current module boundary | Evidence needed to settle it |
|---|---|---|
| Workshop service-state interpretation, download/subscription behavior and published dependency order | VFS/mod-root setup; direct paths are supported; ML-14 qualifies the inspected folder/state branches | Match the virtual service calls/state masks to their build-specific interface, then capture repeated `STEAMMOD`/`MODPATH` options with synthetic loose markers on a Steam-enabled installation. Folder acquisition and query selection alone do not establish dependency ordering. |
| Mode-specific Lua directory additions and the complete AI/story host capability surface | Lua host; authoritative space AI admits a bounded closure | Trace mode entry and script-root admission; synthetic same-name modules in general, space-AI and story roots establish the additional order. An `include` helper defined by a script must be audited as script code; it is not automatically a distinct host file API. |
| Model retry suffix, registered model/texture directory construction, particle-group acquisition, map discovery and runtime invalidation | ML-39/ML-41/ML-42/ML-45 qualify inspected acquisition/cache boundaries; `src/scene/scene_assets.cpp` caches existence, successful models and failed model loads by supplied path | Trace the remaining argument/registration consumers and particle-group opener, then replace/remove one synthetic asset per category. Record cache hits, requested candidates and winning bytes before decoding; cover dot/separator and extension collisions. A capped call tree and an incomplete C-library argument list do not establish the remaining filename construction. |
| Shader/effect search priority, include-relative paths and failed-compilation fallback | `docs/shaders.md`, renderer adapters and effect routes | Trace the effect path manager and compiler/include callback; use two distinct synthetic effects and an include collision. Activation registers mod shader/terrain directories, but registration alone does not prove the winning effect or archive visibility. |
| Other XML registry duplicate/inheritance policies, including audio presets/events beyond the cited audit | XML loaders/unit tables/audio | Trace each category's registration and inherited-data parser; collide two definitions and exercise earlier/later bases. ML-20 through ML-27 qualify GameObjects, not a universal XML inheritance engine. |
| Audio event-to-sample localized path selection, sample caching/reload and language-change registration | ML-48/ML-49 qualify startup archive registration and the file callback; `src/presentation/audio/` and viewer audio resources own later stages | Trace the sample selector/cache and language-change consumers, then collide/remove a synthetic WAV and record event resolution separately from lookup/decode. Startup registration does not establish language-change or missing-sample fallback behavior. |
| Text duplicate/CRC-collision identity, absent-key display and non-ASCII key folding | The original looks a name up by its stored CRC alone (UI-T5 in `docs/ui/ui-layer.md`); `src/data/ui/text_database.cpp` prefers an exact key and renders a missing key | Trace which record wins among equal stored CRCs and capture synthetic duplicate/colliding/absent keys. Do not equate whole-file replacement with first/last duplicate record selection. |
| Universal object-type count, hardpoints per unit and allocator/pool exhaustion | XML/unit tables, tactical durability, asset/particle caches | Follow allocation/growth/exhaustion consumers, then run escalating synthetic counts while recording failures and peak memory. The inspected dynamic registries do not prove unlimited capacity; reserve/block sizes do not establish a cap. |
| Native path corner cases and release-build assertion consequences | VFS/XML/text diagnostics | Case-sensitive directories, non-ASCII names, internal dot components and duplicate/colliding archive names need isolated probes. Capture malformed and threshold inputs in a disposable test setup, recording whether the release build rejects, skips, continues or aborts. |

## Existing documentation and registry scope

The [VFS contract](../../vfs.md) states the current project ordering policy; its
third-party evidence is not by itself a debug-build qualification. The
[XML model](../../xml-model.md) correctly distinguishes physical inventory from
registry activation, but its later-definition policy differs from ML-21. The
[XML edge cases](../xml-registry-edge-cases.md) and
[debug-build audit](../debug-build-audit.md#xml-registry) agree with ML-19 through
ML-22. EaW-only admission and file-service addenda do not qualify uninspected FoC
paths. The [unit-data note](../../unit-data.md#value-rules) already records the
differences in ML-24 through ML-27. The [Lua contract](../lua-script-model.md)
agrees with ML-32 through ML-37; its P0 claims must not be applied to the
authoritative sandbox without checking that host.

The [asset format contract](../../asset-formats.md) establishes our VFS acquisition
and decoder bounds, with some format/presentation observations; it does not
establish every original asset-cache search path. The [shader contract](../../shaders.md)
and [shader behavior](../shader-translation.md) cover translation and approved
effect behavior, with original mod effect search priority missing there. The
[audio contract](../battle-audio.md) agrees with ML-47's admitted-file/preset
boundary. ML-48 adds startup audio archive registration missing there; original
sample-cache and language-change behavior remain unverified until the probes above.

The tag registry describes application coverage, not parser or override parity.
At the inspected main revision, `Variant_Of_Existing_Type` is applied for selected
space object classes, but that label does not qualify ML-20/ML-22. For the tags this
walk reads, unresolved application rows are:

| Tag and classes | Registry status | Existing owner |
|---|---|---|
| `Reserve_Spawned_Units_Tech_0`: SecondaryStructure, SpaceUnit, SpecialStructure, StarBase, UniqueUnit | todo: parsed without reserve application | fighter coverage (legacy EAWR-651) |
| `Squadron_Offsets`: Container | todo: destination not traced | fighter coverage (legacy EAWR-651) |
| `Starting_Spawned_Units_Tech_0`: SecondaryStructure | todo: not reached for this class in the M2 scene | fighter coverage (legacy EAWR-651) |
| `Variant_Of_Existing_Type`: TransportUnit | todo: carried hero/unselected transport metadata is touched without deploying its body | combat coverage (legacy EAWR-650) |

`Squadron_Offsets` and `Squadron_Units` are applied for Squadron, and
`Fire_Inaccuracy_Distance` is applied for HardPoint. Cinematic and land classes
remain outside this walk's implementation scope. A real-mod census must compare
every (class, tag path), including a known tag newly authored on another class;
the existing name-level inventory gate cannot establish that coverage.

## Implications for the real-mod scope check

Use a synthetic loading contract first, then legally installed real mods on a
test host. Keep game/mod bytes, asset names beyond the established documentation,
and rich provenance reports out of the repository. Loading a catalog successfully
does not prove registry completion, simulation application, script closure or
successful rendering.

Start each source-collision case with a fresh original process and a fresh project
VFS/session/cache. Record a cache hit separately from a file open. Removing or
replacing a file while an asset remains cached does not measure startup precedence;
runtime reload/invalidation needs its own qualified case.

Record independent outcomes for activation, effective file selection, registry
admission, object resolution, applied tags, script loading/execution, asset decoding
and battle startup. The required multiplayer colour constants remain a separate
setup gate; classify a missing colour as setup failure, not archive precedence.

The XML probes should replace a whole registry, replace one included file, define
the same object in two different includes, derive from an earlier name, reference
a forward base, and author empty/TBD scalar and inherited/repeated list values.
Report missing includes separately from malformed admitted files and bad registry
roots. Record both a loader return and each definition's usability.

The Lua probes should collide a library name with a mode-specific name, replace
the same logical script across mod roots, provide `.lua` and `.lc`, and exercise
nil/false/truthy module results, a syntax error and a dependency outside the
current session manifest. A scripts-only failure is not an XML coverage failure.

Record a synthetic marker's winning source at each stage rather than judging
loading order from a model's appearance. For file-selection probes, put different
marker bytes at the same logical path in the leaf loose tree, leaf archives,
parent loose tree, parent archives and retail sources; remove winners one at a
time. Test archive declaration order separately from root order. Test case and
separator variants independently from path escape and malformed input.

For assets, replace the same logical model, texture, particle, map, language
database and sound sample independently. Then remove an asset referenced by a
valid object and record lookup, decode and fallback outcomes separately. A
replacement text database needs both a retained key and an omitted stock key to
distinguish whole-file replacement from key merging. A shader file being visible
in the VFS is not proof that the renderer executes its effect. Keep shader
selection, translation/admission and rendering as separate results.

The report taxonomy should follow the scope-check plan:

| Outcome | Evidence to record |
|---|---|
| Built and working | Winning logical source, admitted object/script/asset, applied tag or successful run stage |
| Built but broken by mod input | The first failed contract stage, diagnostic and smallest synthetic reproduction |
| Not built yet | The missing original behavior and its module/gap owner, independently of successful parsing |
| Outside M2 | The mode or presentation scope that excludes it; preserve the finding for later compatibility work |

Rank follow-ups by the number and styles of mods each unblocks, after separating
parser failure from behavior application. A common tag marked applied in the
stock registry can still be broken by a different inheritance pattern or a newly
authored object class. Run the headless phases before a viewer battle so an
earlier loading failure is not hidden by a later fallback.

The known differences are compatibility work after M2. Link existing issues
rather than implementing them in this walk: object binding (legacy EAWR-792),
diagnostic enforcement (legacy EAWR-793), scalar/list parsing (legacy EAWR-273), Lua
directory policy (legacy EAWR-817), and registry regression coverage (legacy EAWR-799).

New scoped gap owners are the Lua dependency closure (legacy EAWR-1429), bounded
inheritance completion (legacy EAWR-1431), file lookup policy (legacy EAWR-1441),
hardpoint registry policy (legacy EAWR-1442), language/threshold qualification
(legacy EAWR-1443), Workshop activation (legacy EAWR-1444) and gallery chain admission
(legacy EAWR-1446), texture candidate/default policy (legacy EAWR-1482), effect roots
(legacy EAWR-1483), cache identity/demand loading (legacy EAWR-1497) and audio archive
setup (legacy EAWR-1498). All are linked by the tracking issue (legacy EAWR-1427).

For space-battle mod compatibility, the five highest-impact follow-ups are:

| Rank | Gap | Why it precedes a viewer battle |
|---|---|---|
| 1 | Remaining source-lookup differences (legacy EAWR-1441) | A mod that uses an unusual path form can select the wrong bytes before any object is parsed. |
| 2 | First GameObject binding (legacy EAWR-792) | Two admitted definitions can select the wrong public type despite correct whole-file lookup. |
| 3 | Inheritance completion (legacy EAWR-1431) | Forward bases and same-name variants can produce different usable fields or unresolved objects. |
| 4 | Scalar/list override semantics (legacy EAWR-273) | A valid type can silently lose inherited fighters, offsets or numeric/boolean values. |
| 5 | Script dependency admission (legacy EAWR-1429) | A valid replacement script can fail when it requires a new mod helper outside the stock closure. |

This ranking concerns mods loaded into the space battle. It does not make
post-M2 compatibility fixes prerequisites for the existing stock M2 milestone.

## Hardpoint editor annotations

- **HPE-01** (debug build, HPE-E01) `Editor_Mod_Multiplication` on
  `Fire_Range_Distance`, `Fire_Min_Recharge_Seconds` and `Fire_Max_Recharge_Seconds`
  is an editor annotation, not a runtime multiplier. The hardpoint entry passes
  the child tag and its text to the typed field mapping; these three fields use
  the float reader, which converts only that text and never queries attributes.
  The XML reader stores attributes separately and retrieves them only by an
  explicitly requested name. Therefore an authored annotation leaves the field's
  effective runtime value unchanged. This says nothing about element values,
  inheritance, ability range modifiers or weapon delay modifiers, which keep
  their own consumers. The scoped annotation is retained as XML metadata and
  classified `foc-ignores` in the tag registry.
