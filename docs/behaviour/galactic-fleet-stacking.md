# Ships in the orbit roster

## GHUD-S105 — One ordinary stack per true type

**Evidence.** In a Windows Revised playtest, two identical ships first
appeared together. After moving one to another fleet, arranging the cells
and merging the fleets again, the source panel emptied. The destination
still showed two singles for that pair and a single plus a pair for a
second type. The separate entries persisted into the next campaign week.
The tester requested one stack per type except for the single-ship box.

The original does the same (debug build, orbit panel list build, read
2026-12-31). It adds every local fleet in the panel's orbit position to one
list whose only key is the true type; a further ship of a type raises the
count. The saved cell is not part of the key. While it builds the list it
gives each further ship the cell of its stack, so differing cells after a
merge or a blocked drop do not last. The single-ship box takes one ship out
of the count.

Within each orbit card, count ships by their true type (WGUI-72). A saved
position can place a stack but cannot divide it. Prefer the first remembered
cell in member order when positions disagree. A blocked drop can join an
existing matching stack without needing an extra cell. A player can still
transfer just one ship to a different fleet (GHUD-S86).

The single-ship box (pathfinder, GHUD-R43/44) shows its chosen member
separately. Exclude exactly that member from the ordinary stack, keeping the
fleet total intact. Clearing the box restores the member to its stack.

**Known differences in the cell, not in the stack.** The original takes the
cell of the first ship in the list; the remake takes the first ship that has
a remembered cell. The original writes the shared cell to every ship of the
stack at each list build; the remake does so on a drop and on save. After a
merge the stack can therefore sit in another cell than in the original, and,
from reading the code, can move when the ship that supplied the cell leaves.

**Test cases**

- Merge two fleets with differently placed singles of one type and a pair
  plus a single of another. Expect two ordinary stacks of two and three,
  including after restoring conflicting saved positions.
- Keep equal types in separate fleet panels independent. Different true
  types remain separate even if their positions or artwork match.
- Place one of three in the single-ship box. The other two share one
  draggable entry. Clear the box to show three again. A lone selected ship
  leaves no ordinary entry.
- Drop onto an occupied cell with a matching stack elsewhere. Keep the
  matching stack together and leave the unrelated occupant in place.
