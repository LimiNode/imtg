# Durable due-index contract

**Status:** M2e candidate implements storage, indexed outbox discovery,
integrity checks and offline MDBX recovery. Operational acceptance is pending.
**Owners:** storage (atomicity, schema, migration) and reconciliation
(projection and delivery). See [ADR 0017](../adr/0017-durable-due-index.md)
and [storage](STORAGE.md). No Telegram or worker dependency.

## Admission

D2 keeps IMS1 and the existing six tables. No default opt-in. The indexed
profile uses IMS2 in the **same** metadata slot so an IMS1 reader rejects
it even with matching logical namespace versions. It includes a nonzero
64-bit schema epoch and the versioned outbox projection. A rebuild requires
a strictly newer epoch, including across restart. Different epochs reject
old cursors. Keep IMR1, tombstone generations, canonical key prefixes and
OE1/OE2 bytes intact. Reserve at least 12 named slots: six canonical, two
derived, four spare. Prepare all eight tables before intake. An empty
environment may bootstrap atomically. Non-empty ordinary open is strict
attachment; never create a missing table or silently upgrade.

Select `StorageSchema::outbox_due` with the checked result of
`OutboxRepository::due_index(epoch)`. IMS2 is the four-byte magic followed
by the big-endian epoch and the unmodified IMS1 body (without its magic).
The stateless decoder binding is local to the process; no code address is
persisted. Only the epoch participates in schema equality. A transaction
reports it through `outbox_due_epoch()`; a forwarding decorator must preserve
the capability. Rebuild consumers after this virtual-interface change.
In this profile `read` and bounded scans on `outbox_due` return empty logical
values and the observed revision. A point key must contain the eight-byte
deadline and a nonempty ID. A bare deadline is valid as a range bound only.
Use `watch("outbox_effects", id, revision)` for a compare-only dependency.
Neither present nor absent hints can be watched: a physically erased
position has no retained generation. Both backends return `InvalidArgument`
for such watches, incomplete point keys and reads, scans or watches of
the reserved `render_intents_due` table. These requests leave the
transaction active. Writes to either derived namespace still roll it back.
These restrictions apply only to the indexed profile. InMemory reuses the
ordered snapshot and write set, physically dropping removed hints on commit.
The optimistic check of the canonical generation remains mandatory.

## Outbox projection v1

| Authoritative OE state | Effective inspection deadline | Action after revalidation |
| --- | --- | --- |
| Pending, RetryableFailure | next_eligible_at | check ownership, attempts and target fences before claiming |
| ClaimedBeforeDispatch | max(next_eligible_at, lease_until) | takeover with a new token only after expiry |
| DispatchAdmitted | lease_until | quarantine as UnknownOutcome, retain DT1, no resend |
| UnknownOutcome | absent | explicit resolution only; approved retry restores a deadline |
| Succeeded, Failed, Superseded | absent | retain canonical evidence |

Derive from the validated persisted timestamps, not unrounded call arguments.
Use storage's checked, upward-rounded signed epoch milliseconds. The upper
bound for `now` rounds **down**, also before 1970. Reject overflow or an
unsupported clock. Sort as unsigned bytes:

```text
key   = BE64(uint64(milliseconds) XOR 0x8000000000000000) || full canonical ID
value = BE64(nonzero authoritative IMR1 revision)
```

All IDs are nonempty. An inclusive range ending at the **bare** eight
bytes for the next millisecond covers every tie and no legal later key.
At the greatest representable deadline, use the end of the table. No
assumption about a trailing FF byte. Check key length including all eight
bytes against both the native key cap and the admitted scan limit. Keep
the exact ID, never a hash or truncated prefix. Cap malformed bytes
before copying. Revision is only an observation, never a token.

## Mutation and uncertainty

In one transaction, read the currently visible old state (including earlier
staged changes), validate its expected hint and derive the replacement.
Missing, malformed or conflicting evidence fails closed. Physically erase
only a departed key; store only a new key or changed revision. A same-key,
same-revision change needs no index write. Never create an index tombstone.
Apply to TX2 creation, claim, renewal, admission, completion, retry, late
decisions, supersession, deletion and recreation. Roll back the entire
transaction on maintenance failure, including exceptions and map exhaustion.
InMemory must publish the same logical change under the original CAS fence.

After an unknown commit, discard tentative results and cursors. In a new
transaction check the original identity, payload, expected revisions, token,
state, DT1 and target evidence as applicable, plus the old and expected
index positions. Neither a hint nor the absence of one decides publication.
Superseded or contradictory evidence remains inconclusive. Never dispatch
from an uncertain claim, replay a callback or retry a lost admission.

The reference repository's point load verifies the expected active hint
and its observed revision in the same transaction. Compare the other
attempt position explicitly if it differs. A missing or inactive canonical
row cannot identify every obsolete key; only a reverse sweep can do that.

## Discovery

Collect a bounded page of owned keys and revisions in the short writer.
End the mapped visitor **before** point reads or mutations. Reload and
validate the exact ID, projected deadline, row revision, delivery eligibility
and the existing domain fences. A contradictory candidate aborts the turn;
empty results never trigger a canonical scan. Apply both the caller's claim
limit and the examination limit, including quarantines and rejected targets.
Share the physical transaction budget across scans.

An IMS2 transaction also bounds the authoritative rows admitted by
`read_outbox_candidate`. MDBX reuses one additional provider ReadBudget,
initialized from the configured scan limits, across **all** claim calls
and internal pages of that transaction. It charges physical keys and IMR1
values before copying. The allowance for hints is separate so prefetching
a full index page cannot starve the first canonical row. InMemory caps
logical keys and OE bytes passed to the decoder at 128 MiB per transaction;
its original O(N) snapshot still applies. An indexed decorator must forward
the bounded lookup, not replace it with an unrestricted point read.

On exhaustion return the validated prefix and its last consumed key. With
no such prefix return `StorageReadLimitExceeded` and roll back. Retry from
the last **committed** position in a fresh transaction; repeated refusal of
the first row requires inspecting the record or raising limits offline.
Ordinary point reads for fences, write validation and progress keep their
own limits. These are discovery bounds, not a cap on total I/O, RSS, heap
traffic, provider pages or encoded replacements. Rebuild consumers of
`ITransaction` before using this extension.

The opaque outbox cursor binds a format/domain tag, epoch, fixed first-turn
horizon and entire last **consumed** key. Resume exclusively, even if the
key was removed. Reject malformed, foreign, past-epoch or future-horizon
cursors. Do not lose an unconsumed page tail. A full page may need one
empty final turn. A continuation is not a snapshot. Persist progress only
after commit. Service a pass to exhaustion and start the next pass from
the beginning. Inserts or moves behind a cursor are picked up then; moves
ahead are revalidated. A frozen horizon prevents newly later deadlines
from extending the pass. Finite, bounded-length keys and strict advance
prevent a hot prefix from monopolizing a pass. Progress assumes workers
keep committing turns and the record stays eligible; no latency promise
under overload, clock regression, perpetual conflicts or endless rescheduling.

The outbox repository selects this path only for a nonzero transaction
epoch. `ODC1` carries the epoch, frozen horizon in signed milliseconds
and length-prefixed key using the repository envelope's little-endian
integer encoding. The key itself remains byte-ordered. Resume validates the
hex-encoded LES1 fields, target encoding, kind and complete lengths without
requiring the previous row to still exist. A structurally valid position
is not proof of origin, a receipt, a lock or cross-worker coordination.
Only resume a cursor produced for the same database. Discard it on clock
rollback and start another pass. A legacy `OBC1` cursor is not interchangeable.
The physical scan budget can shorten a pass even before the examination cap;
continue in a new transaction. Forward validation cannot diagnose omissions.

## Integrity and offline recovery

A separate bounded sweep checks canonical -> expected hint (including
missing rows) and hint -> canonical (orphan, inactive/stale, wrong deadline,
duplicate position, mismatched revision, malformed encoding). A wrong
position with a valid expected one is a duplicate. Stop on inconsistency;
online sweeps across transactions are diagnostic only. Never infer that
a queue is complete from a successful poll.

1. Quiesce all clients and take exclusive offline ownership. Back up the
   environment and verify the source profile, flags and namespace versions.
   The derived tables must be absent on IMS1. For IMS2 and a resumed
   build, reject a nonempty reserved render table before changing the
   schema marker or progress. Outbox repair never removes render data.
   Do not rely on a new marker to stop an already running D2 process.
2. Publish a non-admissible building marker and prepare the two derived
   tables atomically. No online dual writes or in-place canonical rewrite.
3. Clear old hints for a rebuild. Repopulate from canonical rows in bounded
   writer turns. Persist phase, epoch and exclusive progress in the same
   commit as every batch, including tombstone-only progress.
4. Verify both directions under exclusive ownership. Publish stable IMS2
   only in the final successful transaction. Close and strictly reopen
   before intake. An interruption resumes from committed progress or starts
   a controlled new derived-only rebuild. Reload metadata after uncertainty.
   Invalid canonical data requires operator action, not automated repair.

### Operating the offline conversion

Use the source-only `MdbxStorageBackend::rebuild_outbox_offline(target,
page_size, max_batches)` only with a backup and every client stopped.
Exclusive ownership is an **operator precondition**, not an OS lock supplied
by the pinned provider. Preserve file location, page geometry and logical
versions. Supply a durable writable target with a strictly higher nonzero
epoch and sufficient map and read budgets. Do not copy a live environment.

The same metadata key contains either a supported stable profile or
`IMB2` plus the exact target schema, one phase byte, big-endian 64-bit
batch/effect/hint counters and cursor length, cursor bytes, then a big-endian
64-bit FNV-1a checksum over all preceding bytes. The checksum detects
accidental corruption of progress; it does not authenticate the file or
replace exclusive ownership. A damaged marker or the earlier unchecked
draft `IMB1` is not resumable: restore the verified offline backup.
An interrupted run accepts the same target only. Each call prepares tables
once and runs at most the requested number of short writer transactions
after admission. Clear consumes bounded keys from the beginning until empty;
Populate resumes after the last physical canonical position, including
tombstones. Verify consumes `OutboxDueIndex::verify_page` cursors and
checks the physical count before publishing Ready. An explicit fresh open
of the exact target is the final acceptance check. Never resubmit the same
epoch as a new repair.

An inconsistent projection in a stable indexed database requires stopping
intake and rebuilding with a higher epoch. Ordinary open never repairs it.
If publication acknowledgement was lost, check for the exact stable target
first; resume only from the committed building marker or verified source.
Incompatible metadata, invalid canonical data, insufficient map space or
failed verification must stop the rollout. Keep intake closed and diagnose
the cause or restore the offline backup; do not strip the marker, forge a
cursor or enable the ID path on an incompletely converted store.

For diagnostics start `verify_page` with an empty continuation; follow only
the returned positions for that database. Check errors **and** the issue
field before advancing. An omitted hint cannot be found by a forward claim
turn. A malformed hint returns a serialization error; other inconsistencies
report the first offending ID. This is inspection, not authorization or
repair. Use offline verification to certify the complete dataset.

For a complete MDBX traversal with a configured key budget below native
capacity, the synthetic upper fence cannot span the entire physical key
space. At apparent EOF probe the all-FF fence prefix using the **same**
budget. Any native key above this fence necessarily starts with those bytes
and exceeds the configured bound. Report exhaustion rather than certifying
a potentially incomplete sweep. Allow a boundary probe in the budget.

The CTest targets `imtg_due_recovery_tests` and `imtg_due_process_tests`
exercise damage, rollback, map limits, multiple interruptions and reopen.
The checkpoint-enabled executable is isolated from shipping targets.

## Deferred render profile and verification

Render selection requires the legacy base row, admitted desired generation,
conversation, current desired state and side revision. A missing side row
alone grants nothing. Pending/retry use eligibility, claims also wait for
lease expiry, terminal/planned rows have no work. Specify an explicit
initial deadline for admitted legacy rows before enabling the second DBI.
Do not reuse the delivery quarantine machine for render claims.

Require deterministic conformance on both backends, independent corruption
and restart controls, interrupted conversion, key and map limits, competing
writers, renewal churn and measured sparse/dense traversal through one million
rows. Report process exit separately from power loss, and timing separately
from probes, bytes, decoded effects and writer occupancy.
