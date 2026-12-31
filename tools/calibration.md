# Space auto-resolve calibration

Run locally with the same build and mounted data on every machine. Keep all generated files private. They identify installed units. The examples assume `sim_headless` on PATH and an installation in `GAME_ROOT`. Supply `--exe` to select an executable and `--mod-root` for the usual mount chain on generate, fight and stock.

## Small batch check

```sh
python3 tools/calibration.py generate list.jsonl --game-root "$GAME_ROOT"
python3 tools/calibration.py generate repeat.jsonl --game-root "$GAME_ROOT"
cmp list.jsonl repeat.jsonl

for n in 1 2 4 8; do
    python3 tools/calibration.py fight list.jsonl "part-$n.jsonl" --game-root "$GAME_ROOT" --workers "$n" --count 3
    cmp part-1.jsonl "part-$n.jsonl"
done

python3 tools/calibration.py fight list.jsonl rest.jsonl --game-root "$GAME_ROOT" --start 3 --count 7
python3 tools/calibration.py join list.jsonl ten.jsonl rest.jsonl part-1.jsonl
python3 tools/calibration.py stock list.jsonl baseline.jsonl --game-root "$GAME_ROOT" --count 10
python3 tools/calibration.py score list.jsonl ten.jsonl baseline.jsonl
```

Use fresh outputs for a new measurement. The default slice is one fight at zero-based `--start`. One process loads the catalog for a slice. Stderr reports seconds per newly computed fight, including its three seeds and excluding initial loading and checkpoint writes. Rerun an interrupted command to skip completed ids. Stock predictions checkpoint after each batch of up to 32 fights. Give each machine its own output. Join sorts by id, accepts identical overlap and rejects conflicts or mixed lists, tick limits, data or builds. It can also join stock slices. Use the same tick limit for all comparisons. The default is 18,000 simulation ticks per seed. Override it with `--ticks`. Both join and score reject mixed limits. Regenerate older fight files without the contact fields.

## Assumptions

* The list uses ordered pairs of mobile space categories. The default list has 800 fights, including 264 mixed fights. Mixed fleets combine two or three distinct mobile category masks on each side and repeat that combination to approximate the same four cost ratios. The other fleets repeat one type. Each side has at most 16 slots and each hero or station appears at most once per side. With fewer than two distinct mobile category masks the generator omits the mixed group and targets 600 fights. Eligible types need a positive build price, falling back to score credits or the linked hero's price. Types rejected by the skirmish loader are excluded. The station, hero and carrier groups use available data only. For many categories the list grows to retain every pair. Every fourth id starting with 3 is held out.
* Exclude the campaign superweapon category. Skip names marked as tutorial, training, death clone or prop variants.
* The requested left-to-right cost ratio is a target. Choose the closest opposing fleet for a seeded attacker. If the relative error exceeds 5%, try other attackers too. Compare at most 32 candidates per side (eight for mixed fleets). The list records actual starting credits per side. Category pairs and special groups share the same odds schedule.
* Both sides run the live skirmish AI on opposing teams using the first two playable non-neutral factions with AI profiles. The first usable campaign space map supplies the bounds, first defender marker and nearest attacker entry marker. The fleets form lines centered on those markers at their authored headings. The arena is revealed and omits map objectives, production and reinforcements. Entity creation and placement use type order within each side. The AI chooses its orders. Spawned escorts fight, and only purchased slots determine elimination and losses. A surviving squadron retains its whole value.
* Stock answers use the campaign resolver's instant route with two AI seats, initial tech zero and the same planet. Each fight gets a fresh resolver for each campaign seed from 1 through 16. A downgraded station counts as surviving while any level remains. The stock row gives mean lost credits in `lost`, left and right win fractions in `win_share`, and the sampled `campaign_seeds`. The higher win share determines `winner`, with 0 for ties.

## File contract

Files contain one UTF-8 JSON object per line. Each result references the canonical list digest in `list`, its fight `id`, the data fingerprint, program version and tick limit. Each entry in `runs` carries a seed, winner (1 left, 2 right, 0 draw or timeout), lost credits for both sides, zero-based survivor indices per roster, elapsed ticks and a digest over all completed scripted tick hashes. The order count and digest cover the executed tactical command bodies. The data fingerprint includes the map, AI data and script identities. Timing and worker count stay outside the file.

Each fight run also records the following observations. Tick zero is deployment. Subsequent ticks count completed steps. Missing observations are JSON `null`.

* `first_damage_tick` records the first direct projectile hit that reduces an opposing unit's hull or shields. An impact without damage does not count.
* `closest_tick` and `closest_distance_raw` record the earliest minimum 3D center distance between live opposing units at deployment and after each step. Divide the raw Q24 integer by 16,777,216 for world units.
* `first_loss_tick` records the first unit destruction on either side. Observations include individual craft and escorts even when their loss costs no roster credits.

Score reports the median and nearest-rank 90th percentile of `ticks - first_damage_tick` in each split and group. A run with damage contributes its observed duration even if truncated at the limit. Runs without damage are omitted from these two columns. The timeout count covers all scored seeds with both rosters still present at the limit. The limit list gives fight id, seed and closest approach, distinguishing timeouts from final-step wins and mutual destruction.

A new solver emits one row per fight with `list`, `id`, `winner` and `lost` (two credit amounts in roster order). Copy the digest from the simulation rows or compute it with `calibration.digest(calibration.read(path))` using a Python Path. Additional fields are ignored. A solver may cover a superset of the measured slice.

Accuracy uses fights where at least 80% of all seeds agree on a nonzero winner. With three seeds this requires unanimity. For each side, average simulated lost credits over all seeds, take the absolute difference from predicted losses and divide by starting credits. The report averages those percentage-point errors over all fights in each split and group, including undecided fights. Empty denominators print `n/a`.
