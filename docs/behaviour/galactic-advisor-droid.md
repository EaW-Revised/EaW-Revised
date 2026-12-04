# Galaxy HUD advisor droid animation (legacy EAWR-9289)

The droid on the galaxy command bar (the shell's `b_Help_Droid_<faction>_ALT<n>` mesh) moves when an advisor message appears.
It is the shell's own clip, started by the popup (WGP-127: the accepted popup "requests the current galactic/tactical shell
animation", ordinary and urgent entries alike). Presentation only: no sim state, no save content.

Evidence: retail debug-build captures (stock FoC, Galactic Conquest, 1280x720, 30 fps recording): the Empire droid with urgent
entries posted through the Lua debugger (2026-12-03 first session), then the Rebel (R2), Underworld (C-3PO) and Empire droids with
ordinary (control-change) and urgent entries (second session, same day). The droid's motion is measured with a sub-pixel
registration per frame. Frame numbers are in `out/pw/9289-advisor-droid/retail.md` (addendum 12-03: Rebel clips `ord3` popups at
frames 208/420/614 and `urg1` 218, Underworld `uw1` 233/734, Empire `emp2` 307/800); the comparison with the viewer on main (rig run
20261203-123337-75119f, GTX rig, 3/3 pass) is in `out/pw/9289-advisor-droid/index.md`. The recordings are not in the repository.

| ID | Rule | Source |
|---|---|---|
| GAD-01 | An accepted advisor popup starts the shell's clip at its first frame, on the popup's first frame. Ordinary and urgent entries make the same request. | WGP-127; debug build capture (urgent and ordinary entries, Empire, Rebel and Underworld droids; one wiggle starting on the popup's first frame, offset 0-1 frame) |
| GAD-02 | The clip plays once and holds: no loop while the popup is shown, none after it, none between messages. After it the droid is exactly where it was before. The retail droid's motion is short (about 0.6 s of the popup's 3.7 s in the capture, about 1 px up and 0.5 px sideways at 1280x720). | debug build capture |
| GAD-03 | A popup accepted while the clip plays starts it again from its first frame (not ignored, not queued). | debug build capture |
| GAD-04 | The clip is the shell model's first idle clip, `<model stem>_idle_00.ala` (the catalogue names no clip; the same naming the idle-animation loader uses). A mod's own shell plays its own clip. A shell with no clip file, or whose bones the clip does not bind to, stays static with one `EAWR-UI-0324` notice and no error. | `src/presentation/ui/hud_shell.cpp` pause shell, `docs/asset-formats.md` idle clips |
| GAD-05 | The clip runs in wall-clock time with the popup service (not the strategic clock): a paused galaxy still moves the droid. | WGUI-67 (advisor update is wall-clock) |

Not done / unverified (fidelity list):

- Ordinary entries: verified for the control-change line (all three droids: same start, about 0.55 s, two up-beats, peak 1.1-1.3 px at 720p, same as urgent). Hint and battle-result lines were not produced; they use the same popup path (WGP-127).
- Rebel (R2) and Underworld (C-3PO) droids: verified against retail in the same capture (retail.md addendum 12-03); the clip authors a bone per faction (`b_Help_Droid_Empire_ALT0`, `_Rebel_ALT1`, `_Under_ALT2`) and the shell shows the one of the local faction.
- Whether a restart blends from the current pose or snaps (about 1 px at 30 fps cannot tell).
- The tactical shell's droid (`b_droid_help_tactical`) is not animated: no capture, and its popup is a different surface.
- The droid's button hit area stays at its resting place while the art moves (a 1 px motion).
