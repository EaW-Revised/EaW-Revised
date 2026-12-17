# Land skirmish start boundary

The P1 land start builder reads mounted map markers, faction default companies and the multiplayer company-cap curve. Physical movement masks, geometry, locomotion and contact settings enter through an explicit content adapter. The builder supplies the land host with victory rules and an economy account for each player, including starting credits, tech level and population cap. Completed producers earn income or offer purchases according to their data. A purchased company enters the reinforcement pool on completion and still needs a call-down (LC-42..51, LC-108).

`MP_Default_Pre_Built_Base` is a copied, domain-neutral match option. The land builder explicitly takes the authored option (or an explicit match override), rather than the space fixture preset. For each team marker the builder selects the first replacement matching the faction of the team's first lobby slot. The player in that slot owns the replacement, even on a mixed-faction team. With pre-built bases off, only build pads that ignore the option qualify. With pre-built bases on, a marker pad that respects the option can start with a completed structure only if its owner's faction has exactly one build choice and the choice, completed type and pad attachment profile are available. This selection is provisional (LR4-25). Bound static objects enter the land roster with their owner and pose. Reinforcement points and scripted placements without obstacle geometry can also enter as static roots. Other unbound scene objects remain census-only.

Maximum tech stays authored; a value below the initial tech level of one (WLEN-54) is refused.

An absent `Land_Skirmish_AI_Default_Forces` tag is recorded as a start note naming the faction and creates no default companies. An authored empty list also creates none, but is distinguishable from absence. No walk rule currently establishes a required-tag failure; this is an explicit P1 input contract.

Spawn selection uses reverse TED record order, the shared marker-search rule SK-11 in docs/skirmish-start.md and `markers_named` in the existing space builder. WLEN-55 supplies the Team_NN_ land marker family. Ownership remapping reuses WLEN-53 without a separate land implementation.

LC-46 evaluates the authored faction curve at controllable-player count, then applies last-known capacity. The exact integer-conversion rounding is **unverified**. P1 exposes truncation toward zero at this conversion seam, rather than claiming debug-build evidence for a rounding rule. LC-47's non-multiplayer defender branch is outside this skirmish builder.

For land production limits and prerequisites, the project counts a completed product transferred from the reinforcement pool as still in the pool until its first group lands successfully or the product is refunded or discarded. Living units inside a host still count as owned. Population and lifetime production counts are tracked separately.

The existing SKSU recording metadata admits only space victory selections. The land builder keeps match and seat metadata in the start result and records its match identity in the tactical setup.
