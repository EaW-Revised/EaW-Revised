# Startup splash

The FoC debug build supplies the following startup rules. The recording needed
to qualify duration, fade, aspect handling and removal is still outstanding.

| Rule | Behaviour | Evidence |
|---|---|---|
| SPL-01 | After game constants and graphics initialization, startup selects the language's `Localized_Splash_Screen`; the UK locale instead selects `Localized_UK_English_Splash_Screen`. An empty selected name falls back to `Splash.TGA`. | debug build |
| SPL-02 | Startup loads the selected name as a texture, places it in a full-screen rectangle and draws it to both buffers before continuing initialization. | debug build |

EAWR resolves the name through its texture-name rules, probing each mounted
layer in priority order. A missing or unreadable texture falls through to the
next candidate and ultimately to a black background. The project's early engine
splash is black; the selected texture is shown after the content mount and
before the remaining menu preparation. Timing and the transition are pending
the retail and viewer recordings.

## EAWR rules (project choices, not retail rules)

| Rule | Behaviour | Basis |
|---|---|---|
| SPL-E1 | Layer order: the splash name is probed layer by layer in `Vfs::layer_ids()` order (mod chain leaf first, then its parents, expansion, base). A mod that ships the declared name, in any texture-name form, shows its own picture over the stock one. A mounted two- and three-layer fixture asserts the order (scene_asset_state_tests). | Retail looks a loose file up in the registered roots in order and the first root holding it wins (ML-02, `docs/behaviour/walks/mod-loading.md`, debug build). |
| SPL-E2 | Aspect: the picture is placed in the centred 16:9 box of the window (`fit_16x9`, as the opening loading screen) and the window stays black around it. At 16:9 the box is the whole window, so that output is unchanged; wider windows show bars at the sides, narrower ones bars above and below; the art is never stretched. The box follows the window while the splash is up. | Owner rule 2026-10-31: ultrawide overrules retail; 16:9 stays as it is. |
| SPL-E3 | Start-up cost: while the content mounts, a worker finds the splash as a loose file (the first layer with a loose `GameConstants.xml` names it, the texture-name rules pick the file) and reads it into the OS file cache, so the splash's own read after the mount is a cache hit. Only the loose-file case is hinted; a splash inside an archive is read as before. The hint never chooses anything: the selection after the mount is the one in SPL-E1, and a wrong or missing hint costs nothing but the read. Timeline marks `startup_constants_read`, `splash_name_selected`, `splash_prefetch_joined`, `splash_read`, `splash_decoded`, `splash_image` and `splash_uploaded` (`--eawr-menu-timeline`) give the steps. | Presentation only. |

A startup mount that fails prints its message to the log before the viewer stops (the neutral image stays because nothing was mounted).
