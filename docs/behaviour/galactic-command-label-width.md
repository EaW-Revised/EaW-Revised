# Galactic command bar readouts

## GCLW-01 Size a label using its current text

After a selection change, restore the authored box using the new text and font.
If that text needs more space, keep its alignment at the authored anchor. Clearing
the selection should restore the income label's ordinary width on the first update.

**Evidence.** In a debug trace of the Revised viewer at 1280 by 720, clearing a
selection left the empty income control 56 pixels wide. Redrawing the same empty
selection reduced it to the authored width of about 35.6 pixels. The previous
text's minimum width still applied when the first update set the size.

**Test.** Give a synthetic planet a wide income readout, clear the selection and
keep the game paused. The retained command bar and a fresh redraw must agree,
including the size of the empty income control.
