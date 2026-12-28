# Galactic multiplayer departure

GCMP-09 implements owner decisions D5 and D8 for the first Galactic multiplayer release.

The network installs `SeatLeave` at its agreed cutoff tick. The galaxy applies the configured seat-control policy
([WGS-P02/P04](behaviour/walks/gc-session-save.md)): the lead moves to the lowest active human seat, and the last
human leaving a faction activates its configured AI/passive fallback. Controller configuration and persistent state
are retained. The campaign continues; the remaining human can keep playing or quit.

`GalacticDeparturePolicy::configured_fallback` names that outcome. Galactic sessions select
`SessionOptions::unconfirmed_departure = UnconfirmedDeparture::host_continues`. This option applies only when
there is no other surviving voter. With multiple survivors, departure still requires their existing frontier,
recovery and acknowledgement agreement. The default `connection_loss` policy, including tactical play, is unchanged.

## Two players: the host keeps the campaign

A two-peer link split cannot distinguish which peer permanently left, so a fixed rule decides: the host (peer zero)
always keeps the campaign (owner decision, 2026-12-22).

- **Online hold.** In an online room the host waits first (owner decision, 2026-12-23). The room's pair-loss agreement runs with two
  seats and the host alone decides (`MeshIncidentOptions::host_decides_pair`, `mesh_decides`): it gives the guest up 60 s after the
  loss was seen, or at once when its player chooses "Keep the seat open". The guest never gives the host up. A guest that is back in
  time goes on where the match stopped: both sides send the lost frames again, also when the host only saw its connection replaced.
  A guest whose own session is over (its link broke inside a save) ends the hold by asking to come back. LAN has no hold.
- **Host.** On a LAN, or after the hold, the guest's seat departs with the configured fallback and the match plays on. No split is recorded: the
  recovery base and the input history stay, so the guest can come back. This also holds when the guest is only silent
  (its stream still reads open) past the completeness timeout, and when it never answers an input-delay vote. A cut can be so
  short that only the guest sees it: the transport then puts a new connection in place of one that never read closed here. Without
  the hold what was in flight is lost, so the guest departs as soon as its stream is no longer the one the session began with, or
  when it asks to come back. A save in progress is refused then and does not hold the departure back. A connection that is still
  opening takes no frames: what the host cannot send to a lost guest never ends the host's match.
- **Guest.** The match stands still at its last completed tick, and without the hold (or after it) the session ends as a lost
  connection there. The player chooses Rejoin, "Continue alone" or Quit, from the moment the loss is seen.
- **Continue alone** (`LockstepSession::continue_alone`, `GalacticLanMatch::continue_alone`). The guest's session runs
  again from the tick it stopped at and departs the host, whose faction gets its configured fallback. `split()` is
  true from then on: the two are separate campaigns, are not reconciled and can never be joined again. The choice is
  gone once the guest has voted on a return, because the host may have committed it.

### A larger match that is down to two

The same rules hold for a match that began with three or more seats once two of them are left (owner decision, 2026-12-23), online
with the hold and on a LAN without it. Nothing is recorded for the change: `LockstepSession::pair()` derives it from who is still in
the match.

- **Who is the host.** The lowest seat that is left: the host while it is there, and otherwise the player who also has the galaxy's lead.
- **When two are left.** A departed seat, an agreed departure and a sealed leave count at once. A departure that is still being agreed
  counts only once the other survivor has voted for it, or the room's agreement removed the seat. Before that this seat alone may have
  lost everybody, and then the others play on without it: it stands still, ends as a lost connection and may only rejoin.
- **A second loss during that agreement.** The host settles the first departure by itself and gives the second player up as well; that
  one comes back on a fresh base. When it had not heard the other vote yet, nobody plays on and the match ends for both.
- **Players who left earlier.** One whose connection was lost returns to the host's campaign as before, also after another player came
  back first: a completed return closes no connection to a player who had already departed (legacy EAWR-11472), and it is still told that it was removed, within seconds of its links being back. A guest that continues alone
  shuts its streams to every other player.

An abort announced by a seat that already departed ends only that seat's own session, in a match of any size.
`UnconfirmedDeparture::continue_alone` still lets both sides of a split play on at once; the galactic match no longer
selects it. Quits are unchanged: a deliberate leave is final for either player and freezes nobody.

A departed seat can return only through the checkpoint recovery of GCMP-15 (`docs/galactic-mp-recovery.md`); a player-sent `SeatRejoin` command
is refused explicitly, because a returning seat is admitted by an agreed recovery and nothing else. A deliberate leave is final.
This is a project policy, not a retail claim (DEV-45).

The LAN view reports the departed seat and agreed tick. A local leave ends local play; a remote departure keeps
gameplay enabled. Missing seat-control policy fails before installing departure inputs, so the network cannot
remove a voter while the galaxy silently refuses its leave.

The option adds no wire fields or message kinds and does not change peer wire revision 3.
