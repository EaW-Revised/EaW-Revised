# Galactic command bar verification

## GBV-01 Compare controls after the build tray has placed them

When the viewer checks an unchanged command bar by rebuilding it, compare the controls
at the end of layout. The tray moves build slots to their cards, moves nearby controls
and can lift a queue strip. The bar's intermediate positions can differ even when the
finished controls are identical. A change that survives layout still counts as a mismatch.

**Evidence.** This is a Revised viewer diagnostic. In a debug trace of a running campaign,
the first build button moved back to its bar position during the check and returned to its
previous position when the tray ran. All 42 reported differences disappeared after that
step. See [GBT-14, GBT-15 and GBT-18](../ui/galactic-build-tray.md) for placement rules.

**Test.** Pause the synthetic production fixture with a ground order and the replacing
tray enabled. Allow repeated updates with the same command key. The order should remain
in the selected queue and the verifier should report no mismatches. As a negative control,
displacing a control after tray layout should still be detected.
