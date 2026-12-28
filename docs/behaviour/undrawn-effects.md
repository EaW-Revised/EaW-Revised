# Stock effects that stay undrawn: MeshSolidColor, MeshCollision and MeshLightVisualize

## Applicability

Three stock effects colour helper geometry: flags that mark a place on a map, collision hulls and a light probe. Some meshes
that use them are stored visible. This note says why no route draws them and what is still unknown. The rule is
`scene::is_undrawn_effect`; the shader route of such a surface is `intentional_skip`.

Sources: the compiled effect files and models of the installed game (data), the header census of the installed mod chains
(data), and one original capture of a marker in a space battle (legacy EAWR-3824).

## Rules

| Rule | Behaviour | Evidence |
|---|---|---|
| UDE-01 | All three effects declare the ordinary opaque render phase and a complete colour pass: `MeshSolidColor` writes its Color without depth writes; `MeshCollision` writes Color times the light scale, with distance fog; `MeshLightVisualize` writes twice the irradiance of the scene lights. So the effect itself never hides a surface. If the original shows nothing, the reason is the object or the mesh. | data |
| UDE-02 | `MeshSolidColor`: 8 flag models and 3 single-colour sky spheres. Nearly every stock type with a flag model is a marker (`Is_Marker`). The original does not draw a marker placed on a space map. The sky spheres belong to the plain-colour cinematic sky domes. | capture (space battle), data |
| UDE-03 | `MeshCollision`: two visible stock meshes. On the IPV-1 patrol craft it is one triangle without area, which covers no pixel. The other is a test prop that shows every effect. The other 735 stock collision meshes are stored hidden. | data |
| UDE-04 | `MeshLightVisualize`: one stock model, which no object type of the stock game or of seven installed mod chains names. | data |
| UDE-05 | An object whose behaviours name `MARKER`, in the general list or in the list of the battle's own mode, gets no model at all when the map is loaded, unless a debug command shows the markers. So neither its surfaces nor the effects and light points of its model exist. `Is_Marker` and the `Marker` element do not decide it: reinforcement points are written as `Marker` elements without that behaviour, and they are drawn. | debug build; a mod's land map in the original beside ours (its placeholder buildings are markers with whole building models) |

On land maps the scene builder follows UDE-05 (`src/scene/scene_build.cpp`), with the lists that are in force after a variant has
inherited from its parent (ML-24); selection, the radar and the battle start read the
map records and do not change. On space maps the older rule stays (`Is_Marker` or the `Marker` element): for every type placed
on the space maps of the stock game and of two mod chains both rules give the same answer.

## Project policy

The surfaces are left out on purpose, in every spelling of the name, and the `gaps` translation policy leaves them out too.
For the stock game this loses nothing that is known to be visible.

## Unknown

- Whether it draws the flag of a type that is not a marker: stock `Bonus_Spawn_Point` and `Tech_Power_Up`, and the infantry
  spawner types of several mods, which use a flag as their land model.
- What it draws for visible `MeshCollision` meshes of mods. Three models could lose a visible part by this skip: the Sluis Van
  station prop (`zb_sluisvan_station_collision_visible.alo`) and the wheel turret (`wheel_turret.alo`) of one mod, and the temple
  laser turret (`bf2_laser_turret_temple_security.alo`, used by two turret types) of another. By UDE-01 the original should draw
  them in their Color. An original capture of one of them settles it.
- The plain-colour cinematic sky domes: no script of the stock game that uses them was found.
