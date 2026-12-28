# Merged decorations: light and drawing order

Applies to map objects whose type has `Is_Decoration`: bushes, ferns, small stones, crates, street furniture, and the moons in
the backdrop of space maps.

| Rule | Behaviour |
|---|---|
| BML-01 | When a map has loaded, the original merges the decorations of one type into one mesh per group of neighbours; an object that stands alone is a group of one. The merge moves the vertex positions by the bone and the placement and copies the rest of each vertex as the model file stores it, normal and tangent frame included. A merged object is therefore lit as if it were not turned: all copies of a bush have one colour, and a bush whose stored normals face north is dark at noon. |
| BML-02 | A type is merged when it has `Is_Decoration`, every mesh of its model has exactly one material, no mesh is a tree or skinned, and nothing but meshes hangs on the model. The original walks only the map objects that it does not keep in step between the players; the viewer does not know that set and takes every flagged object. Of the flagged types that block the ground (crates, statues, power boxes) one was checked against a picture, `Prop_Urban_Statue_C` on Manaan 02, and it is merged. Every other object keeps its turned normal, also with the same effect: a rock cluster without `Is_Decoration` beside a merged one is lit by its real facing. |
| BML-03 | A shadow mesh is merged like any other mesh, so a merged object still casts from it. |
| BML-04 | The rule holds for the backdrop of space maps (`Moon_Large` and its relatives). The merged object has no bones any more: it plays no idle animation, and its glow, a square on a bone that otherwise turns to the light, stands still in the plane the file gives it, turned by the placement only, and cuts through the ball. That bone gives the square nothing, not even its own place: the file shifts the glow by an eighth of the ball's radius, and the original shows it around the middle. The back of the square is not drawn. Light, rim and glow of such a moon stand where they would stand if the moon were not turned. A backdrop planet without `Is_Decoration` (`Dagobah_Backdrop_Large`) turns, animates and is lit by its placed direction, and so does a decoration that carries an effect point (`Black_Hole`, `Destroyed_Planet_Remains_Part_1`). |
| BML-05 | How the groups form. Every object starts as a group of its own. The two groups with the smallest mean distance between their objects are joined, as long as the places of the joined group span at most 325 in x and in y and no object of one group is more than 325 away from an object of the other (all on the ground plane). This repeats until no pair is left. From 300 objects of a type on, each group in turn joins the nearest of the groups after it instead, and the round repeats until nothing changes. A group becomes one merged object per mesh of the model: the first mesh of all members, the second mesh of all members, and so on. A merged object holds at most 65,534 corners and 21,844 triangles. The members are added in the order of the group, and the one that would go past a limit starts the next merged object of that mesh. |
| BML-06 | Drawing order. The original sorts everything in the see-through phase by the distance from the camera to the middle of the object's box, farthest first. What is sorted is the merged object, not the group. Each merged object has a box of its own, around the moved corners it holds. Its members are drawn in one block and in the order of the group, also when a member lies in front of another object. A group of a model with one mesh that stays below the limits is therefore one block. With several see-through meshes, or after a split, the group has several boxes, and an object of another type can be drawn between them. No effect can leave the sorting: the original does not read the sort flag that an effect file carries. Heat is sorted in the same way; all other phases are not sorted by distance. |
| BML-07 | Grass cards (`Grass.fx`) are placed by their own middle, not corner by corner. The merge moves the middle of the card by the bone and the placement, keeps the card's shape and its place around the middle as the file has them, and raises or lowers the card by the difference between the ground at its middle and the ground height of the placement. So the cards of one object follow the slope. |

## Evidence

Read in the debug build (the merge at the end of map loading, and its vertex copy), and seen in pictures of the original:

- Naboo 02: four copies of one bush with four different turns have the same colour. Noon: original 45, 56, 27, the viewer
  with the turned normal 80, 90, 35. Sunrise: original 92, 118, 36, the viewer 76, 99, 36.
- Naboo: `Prop_TempRock_Cluster_02` (a decoration) has the light of the stored normals; `Prop_TempRock_Cluster_00` and
  `_01` (no decorations, same effect) have the light of the turned ones.
- `_mp_space_kessel` of workshop mod 1770851727, one light in the map: fitted to the picture, the light on the moon is 90
  degrees away from the map's light, and 5 degrees when the moon counts as not turned. The square of the glow is 2 degrees
  off its authored plane; turned to the camera or to the light it would not cross the ball where it does. It is round about
  the middle of the ball, within 0.1 of the 0.66 model units the file shifts it by.
- `_mp_space_polus` of the same mod: the camera sees the back of the square, and the picture has no glow.
- Maps with a merged object in the backdrop: 14 of 112 space maps of the original game, 8 of 163 with the mod chain
  1770851727, 58 of 200 with 1129810972, 33 of 173 with 2191440256, 49 of 196 with 2712013423, none of 299 with 1125571106.
  Every such model is a moon with `Planet.fx` and a `MeshAdditive.fx` glow.

- `_mp_land_mandalore`, two kinds of grass that overlap (reed and a yellow cover), the groups calculated with BML-05 and
  compared with pictures of the original from two sides. From the south the two groups of reed lie 231 and 179 away and the
  yellow group 105: the yellow is on top, also over a reed object that stands in front of it. From the east the order is
  reed 243, yellow 198, reed 119: the front reed is on top of the yellow. Sorted object by object the south picture would
  have the reed on top.
- BML-07 is read only. No picture of grass on a slope has been compared.

## In the viewer

On a space map the backdrop builds the merged mesh itself (`space::merged_decoration`): positions moved, everything else as
in the file, drawn with the translation of the placement. Every effect then gets the right normal, our own shader as well as a
translated one.

The land map loader gives a merged object a surface upload of its own. `BatchMeshAlpha.fx` and `BatchMeshGloss.fx` then
light it with the stored normal, which travels as an extra vertex value (`src/presentation/godot/legacy/dx8_mesh.hpp`).
The engine's own normal stays the turned one, so shadows and everything else that reads it do not change. A stored normal
of zero length falls back to the turned one.

A translated effect sees a merged object as in BML-01, whatever effect it is: the vertices at their place, the normal and the
tangent frame of the file, and a world matrix that turns nothing. Plants (`Tree.fx`, `Grass.fx`) keep their own space.

Not reproduced on land by our own shaders: merged objects with another effect (`MeshGloss.fx`, `MeshAlpha.fx`, `MeshBumpColorize.fx`,
`TerrainMeshBump.fx` and a few more) still take the turned normal in the viewer. `Grass.fx` has its own rule
([vegetation effects](vegetation-effects.md)).

The order of BML-06 on land: when the map is composed, `scene::merge_groups` puts the merged decorations of each type into the
groups of BML-05, and `scene::merged_sort_places` gives every see-through part the middle of its merged object and its number
in it. The parts stay objects of their own. The engine sorts see-through objects by the distance from the camera to the middle
of the box an object has, less a fixed amount per object. So each part gets a box with the middle of its merged object
(`src/presentation/godot/sort_box.hpp`) and 1/64 unit per number as the amount. Nothing is sent while the camera moves. The
numbers can move a group past another one only when both are almost equally far away: by a quarter of a unit in a group of
16. What is drawn with the solid objects (S-42 in [shader-translation.md](shader-translation.md)) is not sorted. When a fade of
such an object ends, it takes its place in the order again.

Not reproduced on land: the ground height of BML-07. The props that a battle in space places are still sorted one by one.
