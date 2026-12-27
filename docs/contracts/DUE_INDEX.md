# Durable due-index contract

**Status:** M2e storage primitives and indexed outbox discovery implemented
on the candidate branch. Offline recovery remains an acceptance criterion.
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
values and the observed revision. Writes to derived namespaces are forbidden;
the reserved render table has no active logical API. InMemory reuses the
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

## Discovery

Collect a bounded page of owned keys and revisions in the short writer.
End the mapped visitor **before** point reads or mutations. Reload and
validate the exact ID, projected deadline, row revision, delivery eligibility
and the existing domain fences. A contradictory candidate aborts the turn;
empty results never trigger a canonical scan. Apply both the caller's claim
limit and the examination limit, including quarantines and rejected targets.
Share the physical transaction budget across scans.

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
integer encoding. The key itself remains byte-ordered. It is not a trusted
input, receipt, lock or cross-worker coordination mechanism. Only resume a
cursor produced for the same database. Discard it on clock rollback and
start another pass. A legacy `OBC1` cursor is not interchangeable. The
physical scan budget can shorten a pass even before the examination cap;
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
