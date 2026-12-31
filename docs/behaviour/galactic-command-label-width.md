# Galactic command bar readouts

## GCLW-01 Size a label using its current text

After a selection change, restore the authored box using the new text and font.
If that text needs more space, keep its alignment at the authored anchor. Clearing
the selection should restore the income label's ordinary width on the first update.

**Basis.** This is a rule of our viewer: the bar kept between updates must equal a
fresh redraw. Godot keeps a control at least as wide as its current text needs, so a
size set before the text changes can keep the previous text's width.

**Test.** Give a synthetic planet a wide income readout, clear the selection and
keep the game paused. The retained command bar and a fresh redraw must agree,
including the size of the empty income control.
