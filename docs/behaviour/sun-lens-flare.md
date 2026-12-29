# Lens flare of the sun

What the original draws over a space scene when the sun is in view, in our own words, and what the remake does with it.
Evidence: the debug build, read; retail stills and films of one map (Dagobah) and of the main menu, 2026-12-28 and 29; the stock data and
models.

Terms: the *view axis* is the line from the eye through the middle of the picture. A place in the picture is given by its offset from
the middle at a depth of one unit, so that a wider view only scales the picture.

| Rule | Behaviour |
|---|---|
| LFL-01 | The flares are listed in `Data/XML/LensFlares.xml`. Each `LensFlare` has a `Name` and any number of `Flare` parts with `Diffuse` (a colour of three numbers), `Radius`, `Fraction`, `Slot_X`, `Slot_Y` and `Num_Slots`. Letter case does not count in names. A second list of the same name adds its parts to the first. A mod may bring its own file. |
| LFL-02 | All flares use one texture, `lensflare.tga` (or `.dds`, by the usual rule for texture names). It is divided into `Num_Slots` by `Num_Slots` equal cells, and a part shows the cell in column `Slot_X` and row `Slot_Y`, counted from the top left. A mod may bring its own texture. |
| LFL-03 | A part is a square that faces the eye, with its sides along the picture's sides. Half its width is `Radius` divided by 11, as an offset. It has the same size in the picture wherever it stands, and it does not turn. |
| LFL-04 | The parts stand on the line from the sun through the middle of the picture. A part with `Fraction` 0 stands at the sun, 1 in the middle, 2 as far beyond the middle. The offset at the sun is ten elevenths of the sun's own, so the first part stands a little further in than the sun. |
| LFL-05 | The strength depends on the angle between the view axis and the direction of the sun: nothing from 60 degrees on, full at 0, with a smooth step between, taken over the cosine of the angle. Inside a normal battle view it therefore hardly changes. |
| LFL-06 | The strength rises at once and falls by 2 a second, by at least a thousandth for each picture. Past 60 degrees the flare goes out at once. |
| LFL-07 | A flare is placed by the sky: a star sky carries an attached point named after a flare (`Lensflare0` in the stock data) on the bone that turns towards the sun. The four stock star skies with that point have a flare; the Maw's star sky and every land map have none. |
| LFL-08 | The flare is hidden behind what belongs to the background scene and stands before the sun: rays from the eye to four places close around the sun are tried, and the strength follows the share of them that is free. Only the background scene is asked. Ships, stations and asteroids of the battle do not weaken it. |
| LFL-09 | All parts are drawn together, additively, each in its `Diffuse` colour times the strength. That product is held to the range 0 to 1 before the texture is applied. They are drawn after the sky, the sun and the planets and before the battle. A planet is therefore covered by the flare, and a ship or an asteroid covers the flare. |

## In the remake

- The list and the texture are read from the mounted game and its mods. A sky point that no model or particle file answers is
  looked up in the list. Without a list, a texture or a sun direction there is no flare, and the report names the reason.
- One mesh with one material and one draw holds all parts. The vertex stage places them from the camera that draws the picture, so
  moving the camera costs only the update of one number. Nothing is drawn from 60 degrees on (LFL-05). The sun can be out of the
  picture before that, and then the parts near the middle still show.
- The strength is that of the battle camera. Another view of the same scene shows the flare only while the battle camera does and the
  sun is within its own 60 degrees.
- Its depth lies between the background objects and the world, which gives the order of LFL-09. In the Compatibility renderer, whose
  depth is too coarse for that, planets cover the flare too.
- Project policy for a broken list: a part whose cell is not in the texture is left out, numbers are held to a million, and no more
  than 1024 flares and 4096 parts are read. The report says how many were left out.
- The report gives the point as a surface with the route `lens_flare`, and `lens_flare_strength`.

## Open

- LFL-08 is not built. In the stock maps nothing of the background that can hide the flare in this way was found yet; a planet does not
  (seen in a still). Candidates are background units with a collision mesh, such as a Death Star. Until footage shows
  one, the flare keeps its strength.
- LFL-06 is read, not measured: in the film the camera turns too slowly for the fall to show.

## Compared with the original's films

The camera of the films sees 55 degrees across; the sun leaves a picture 1280 points wide.

| Sun from the middle | LFL-05 | Film, all parts fitted |
|---|---|---|
| 610 | 0.89 | 0.89 |
| 670 | 0.85 | 0.84 |
| 725 | 0.81 | 0.78 |
| 865 | 0.70 | 0.66 |
| 985, at rest, the farthest filmed | 0.59 | 0.51 to 0.60, by group of parts |

- The film's values are taken against its own frames with the sun near the middle. At the farthest place the parts are faint and
  the film is compressed.
- A Star Destroyer that crosses the sun hides the flare only where it is. The parts beside it keep their strength, also with the sun's
  centre covered (LFL-08, LFL-09).
- The battle behind the main menu shows the flare too.

## Compared with the original's stills

The remake at the four Dagobah places of the stills, 1280 by 720, the same view: every part lies where it lies in the original, also with
the sun fully behind the planet. With the sun at the planet's edge, brightness inside a part's rim less the brightness outside it:

| Part | Original, red / green / blue | Remake |
|---|---|---|
| Pale disc round the sun | 36 / 35 / 36 | 36 / 34 / 35 |
| Large green disc | 12 / 15 / -4 | 13 / 16 / -5 |
