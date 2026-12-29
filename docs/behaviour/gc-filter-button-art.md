# Galactic filter button art

| Rule | Behaviour | Evidence |
| --- | --- | --- |
| GCF-01 | The two minimap-side filters retain their icon during hover and add the RGB of `Mouse_Over_Texture_Name` without weighting it by that texture's alpha. The shared hover frame does not replace either icon. `Swap_Texture` selects replacement versus retained layers; `Selected_Alpha` independently controls the selected overlay. | Debug-build captures of both stock filters in Galactic Conquest, 2026-10-20; effective command-bar XML and atlas pixels; existing selected-layer rule HCB-12g. |
| GCF-02 | Every command-bar button that does not swap its textures draws its `Blank_Texture_Name`, `Icon_Texture_Name` and state art each at that texture's own size times `Scale`, centred on the same point, whatever the button is called. A mod may give a button a 1 x 1 blank and leave the picture to its icon: the pause, fast forward and help buttons of a large mod do. That holds for the state art whatever the icon's size is, also with no icon. A flash without `Flash_Texture_Name` is the selected art (else the icon) at that layer's size (WST-144). A flash with a `Flash_Texture_Name` is drawn at that picture's own size **without** `Scale`, on every bar button, larger or smaller than the button; that it shares the layers' centre is an assumption. The click area stays the shell mesh. Production cards (GHUD-S74) and queue slots (PU-63) keep their own icon rule; a card is a numbered `b_Create_NN` below the bar's slot count that is not a filter: a large mod names its unit filters `b_Create_26` and up. | Debug build: the button render draws a blank quad, an icon quad and a state quad, each from its own texture and scaled by the component's `Scale` (GHUD-S73, HCB-12g); a flash with no art of its own copies the selected quad; effective command-bar XML and atlas sizes of stock and 15 installed mods: at rest only that mod's buttons change, and two other mods get a hover or selected picture at its own size; retail capture with that mod (2026-12-28) shows all three. |

Both stock components, `b_filters0` and `b_filters1`, author `Swap_Texture=False`,
`Selected_Alpha=True` and `Click_Shift=True`. Their normal icons, selected icons and
disabled icons are distinct per filter, while their blank and hover textures are
shared. All names and flags come from the mounted component catalog.

The renderer uses the existing blank/icon/state layer order. For additive hover,
it makes an RGB-only copy of the resolved hover texture once during setup; the
shared authored texture remains unchanged. Normal, selected and disabled states
keep their own resolved art and blend settings. Swapping components retain the
ordinary state-texture replacement path.
