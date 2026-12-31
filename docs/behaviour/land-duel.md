# Land melee duels

## LDU-01 Admission and rendezvous

[LR7-01 through LR7-12 and LR7-23](../research/land/R7-hero-clash.md)
describe the debug build. The land prefix follows [LR1-02](../research/land/R1-frame-map.md).
Commands run before the clash search (LR1-01/02). Existing pairs discard
moves, including an isolated move on the kill frame. A new search sees
the target left by the last accepted command.
Every fifteenth logical frame the service gathers living, grounded, single-member
hero candidates in parallel. In database order, opposing types inside the
inclusive range reserve both bodies and their command roots. The two paths
end on opposite sides of the original midpoint along world X, half the
authored spacing away. Existing targets of a different type exclude a candidate.
Ordinary targeting excludes both participants, while targeted abilities
require the same duel when their target is engaged. Existing incoming damage
can still reach the pair. One move issued during the clash did not resume
after release in the LR7-35 trial. Each load reads the clips of the heroes
it holds, one side at a time. The table merges join the two sides in database
order, so a pair registers when one hero is in the starting force and the
other only in a production menu or the console.

## LDU-02 Exchange

LR7-13 through LR7-18 specify the exchange. A shared variant is chosen
after excluding the preceding outcome. Playback uses the mounted clip's
playable frames and rate. The configured first hero leads the shared clock regardless
of body ID or starting side. A damaging exchange hits once at or beyond
four fifths of its duration. The rounded amount uses the loser's admission hull,
the percentage and flat amount, then the winner's multiplier. Death retires
the pair. Land section 30 records both bodies and roots, goals, admission
hull, outcome, variant, elapsed frames and hit latch. The land start binds
the rule values and clip clocks into content identity.

## LDU-03 Observed timing and model

The two debug build captures in LR7-30 through LR7-32 show a 14-frame
interval from first displacement to final spacing at a starting distance
of 31.3. The close pair slides out over 28 or 29 frames. The six mounted
clips have 101 stored frames, 100 playable frames and a rate of 30 fps.
The first hit is 83 frames after alignment. Later exchanges take 100 or
101 frames. The first loss was 0.375 of the second participant's hull.
The other participant lost 0.09 per hit with the Easy damage scale.

LR7-33 confirms the same 14-frame interval at 80 and 100 units. Clear
approaches begin two ticks after admission and use 15 movement samples.
The duration is independent of ordinary walking speed. The strides are
even, so a hero starts at full stride instead of accelerating from rest.
The original starts at full stride too, then shortens its last strides:
from 100 units the first hero covers 2.88 to 2.91 a frame for ten samples,
then 2.75, 2.75, 2.59, 2.59 and 1.50, where ours covers 2.75 each time.
Blocked segments use the ordinary path service.

The close trials in LR7-34 take 46 or 47 frames from inferred admission,
including the walk. Close pairs use a triangular walking speed profile for
15 frames and pause for two ticks. The model estimates a stop within one
stride of the goal, then slides from the stopped poses over 29 samples.
This gives 47 ticks from admission to final spacing. Intermediate positions
and the exact stop are approximations. The checkpoint stores the duration
and progress of the current phase along with its starting poses.
Three services after alignment the first exchange starts. This
offset is inferred from the observed hit and the mounted clip. The model
uses the 100-frame end of the observed recurrence range for every exchange,
draws included. The kill frame removes both locks before publication.

## LDU-04 Winner speech

When one participant dies, the other wins, whatever dealt the last blow
(LR7-18). The clash record's `First_Hero_Win_Speech` or
`Second_Hero_Win_Speech` is then queued as a speech line. The original makes
no test of owner, side or visibility, so every player hears it. The land step
returns the winner as tick output. It is not part of the state, the hash, a
save or the content identity. A pair released without a death has no winner.

The first destruction in the journal awards the duel, even when the winner
dies later in the same tick. This follows the debug build inspection.
There is no audio capture for the two-death case.

## Remaining fidelity questions

U-R7-02 remains open. Frame zero is provisionally eligible. Hits enter
the same tick's impact journal. The first eligible frame and cancellation
versus damage ordering within one frame have no capture yet.
Around 16 draws during a running fight the captured hits are 200 frames
apart 13 times and 202 frames 3 times, never 201. Two exchanges without a
draw between them took 101 frames, so the occasional extra frame is not tied
to draws and its cause is unknown. After an opening draw the first hit falls
184 frames after alignment in all three captured cases, one of them in
LR7-33. Ours falls at 183.
U-R7-03 remains open for failed paths and the timing of blocked approaches.

Action-driven groups, conversations and cinematics are
outside this melee service (U-R7-06). The melee record uses the explicit
first and second types. The broader involved-types list is unused. A
missing paired clip or incompatible clock prevents admission. A single
positive outcome cannot obey the no-repeat rule and is rejected.
