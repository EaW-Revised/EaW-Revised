# Activation shader translation cache

This is an EAWR cache policy, with no claim about the original game's cache.

- **STC-01 — content identity.** Activation resolves the effective compiled/source
  form and the entire ordered VFS include graph afresh before lookup. The framed
  digest includes logical roots, root/include bytes, include parent context,
  ordered macros/options, stage entries/profiles, verified complete compiler
  package/lock digest and ABI/capability manifest, descriptor/parser, translator,
  binding/state/admission/selection/resolver policies, shader ABI,
  language/platform/architecture, and finite
  capability/variant tokens. Effective layer/mount and opt-out provenance remain
  in the outer activation result even when payloads share a key. Current time,
  team, light, fade and instance values stay dynamic. Timestamps are never content
  identity. Unsupported compiled content does not silently fall back to source.
- **STC-02 — owned and validated.** The cache holds opaque owned serialized bytes
  supplied by the compile/reflect owner. A required decoder/validator reconstructs
  P1 descriptors into activation-owned storage before admission on every lookup;
  the same validator runs before store. Length, version, key and payload SHA-256
  are checked first. Renderer state and borrowed or DLL-owned pointers never
  cross this boundary. A corrupt record is a recoverable miss, and regeneration
  belongs to activation. The cache does no translation or renderer publication.
- **STC-03 — optional player storage.** Only an injected dedicated player user-data
  directory is used. Missing, denied, busy or full storage reports a cache status
  and leaves uncached activation usable. Opt-out is checked before any cache I/O,
  including explicit invalidation, for both source and compiled selection and
  warm entries. No generated
  materials or source enter mod/game roots, reports or release packages.
- **STC-04 — bounded retention.** Injected file/entry/scan limits bound disk use,
  allocation and cleanup work. Verified hits refresh recency; eviction sorts by
  recency and then digest for deterministic ties. Recency never affects identity.
  Returned payload bytes are independently owned, so eviction or invalidation
  cannot invalidate an in-flight generation. P6 retains generation resources and
  owns cancellation and atomic renderer handover.
- **STC-05 — publication.** Writers acquire a nonblocking operating-system file lease and
  publish a complete versioned, hashed envelope with a same-directory rename.
  Readers accept only complete verified records. Concurrent writer leases make
  writes unavailable, with uncached activation still usable; readers may continue
  using complete records. The operating system releases the lease if its process
  exits or crashes; a remaining lock-file name does not block future writes.
  A failed write never admits its temporary file. Windows uses an exclusive open
  handle; POSIX uses an advisory exclusive file lock. Both refuse symlink locks.
  Root, entry, temporary and lease links are refused with an I/O error without
  modifying their targets. Contract tests hold an independent native lease,
  race two writer threads and exercise each link position. If host privileges
  prevent link creation, those cases print an explicit skip reason.

- **STC-08 — only the translator's output is stored.** An entry holds the translated stage (its bytecode, SPIR-V, GLSL and reflection),
  a compiled source stage, or the translator's own refusal. Three things happen after the entry is read, at every start, and leave no
  trace in it: our step that turns the stage into the engine's shader language, the choice of a technique (every technique's stages are
  translated and stored, each under its own bytecode's hash, so an entry cannot answer for another choice), and the question
  whether the engine and the driver accept the shader. The key therefore names no engine version, renderer, graphics driver, card
  vendor, detail setting or version of our step: a change of those translates nothing again. Nor does it name the layer or
  archive a file came from: a layer is named by its place in the chain, so another mod order that supplies the same files
  finds the same entries.
- **STC-09 — emptied on request.** `clear` takes every entry out of the directory under the writers' lock: files with an entry's
  name only, never a link, never another file. Beside a writer at work it does nothing and says so, and it reports a directory that
  has more files than the scan limit. Only a start that is asked to prepare everything again uses it (SAC-43 in
  [shader-activation.md](shader-activation.md)).
- **STC-10 — taking over an older directory.** `adopt` moves the entries of a directory an older version used into this one, under
  the writers' locks of both, and then removes the lock file, an unfinished write and the old directory when it is empty. The rules of
  STC-09 hold: files with an entry's name only, never through a link; anything else stays. The limits of this directory hold too: an
  entry that is there already, or finds no room, is deleted instead of moved, and the ones used last move first. Reading the two
  directories counts towards the given time; when it is over the next call goes on. No failure is reported: an
  entry that did not come over is translated again. Every entry is checked at its first use as always (STC-02).
- **STC-11 — a failed write loses nothing and is said.** A new entry is written to its own file first. Only when that is complete do
  older entries make room, and a rename puts it in the old one's place in one step. So a stop of the game, a full disk or a refused
  rename leaves the old entry as it was. Entries that made room do not come back when the rename is refused. This is about a stop of the process: the file is not forced to the disk, and an entry cut
  short by a power failure is found by its check at the next read (STC-02). Results the store does not take are counted, and the log
  says how many may need translating again: beside a second window that writes, that one may have stored the same result.

The compile/reflect payload format and finite capability/variant vocabulary
belong to their producers. This helper does not define another effect descriptor
or enable the production translation route.
