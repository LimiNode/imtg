# M2 implementation plan

M2 starts only after D0 and the corrected M1 stack are independently approved and merged in order. M2a introduces the backend-neutral protocol and deterministic in-memory semantic baseline; durable repositories, delivery claims, and MDBX remain deferred to later M2 slices.

## M2a — backend-neutral storage protocol

Define `IStorageBackend`, `ITransaction`, `UnitOfWork`, typed storage errors, and `CommitOutcome` (`Committed`, `RejectedConflict`, `Failed`, `Unknown`). Transactions are thread-bound, own rollback state, expose read-your-writes, and validate expected revisions/CAS at commit. Schema metadata and migration records are part of the protocol. The in-memory backend is the reference implementation and supplies a reusable conformance suite.

Implemented in `imtg::core`: `IStorageBackend`, `ITransaction`, move-only `UnitOfWork`, typed storage errors, schema gates, expected-revision CAS, stable snapshots, read-your-writes, monotonic tombstone generations, and atomic in-memory publication. The fixture-based conformance executable covers read-your-writes, rollback/ownership, stable snapshots, duplicate create, repeated writes with one committed increment, delete/recreate ABA rejection, unknown commit recovery, thread ownership, read-only rejection, schema intake, and atomic multi-record transitions. Fixtures declare whether multiple active writers are supported so a future single-writer MDBX backend can reuse the portable cases. The in-memory backend is a semantic baseline, not a durability guarantee.

## M2b — typed sessions, FSM, and update deduplication

Implemented on the in-memory semantic baseline: typed, schema-versioned session records with bounded
binary-safe encoding; guarded deterministic FSM transitions; pending-input/deadline fields; cancellation,
timeout, and terminal-state handling; optimistic session revisions; processed-update deduplication; and
minimal stable render intents. `AtomicUpdateProcessor` receives one `UnitOfWork` and commits the
processed marker, session transition, and optional render intent atomically. Repository reconstruction
against the same backend proves backend-lifetime recovery only; physical process-crash durability and
explicit migration execution remain deferred to the durable adapter.

## M2c — render-intent processing and durable outbox

The proposed protocol and failure-injection matrix are defined in
[ADR 0005](adr/0005-m2c-render-intent-reconciliation.md). M2c-a claims/fencing
and the M2c-b reconciliation/outbox slice are implemented on the
backend-neutral in-memory baseline. Publishable TX2 plans require complete
intent/conversation/session/generation/target/applied and original-claim
context; borrowed staging is fail-closed; canonical target scoping is
conversation-bound; and Unknown recovery must attribute the exact immutable
effect to the original attempt. The merged M2c-a/b baseline does not claim
delivery acknowledgements; merged M2c-c adds those logical semantics without
physical process-crash durability or a Telegram adapter.

Use the two-transaction protocol:

```text
TX1: ProcessedUpdate + Session/FSM transition + RenderIntent -> Commit
post-commit: render desired UI and reconcile
TX2: OutboxEffect + Complete/Supersede RenderIntent -> Commit
delivery: claim effect, execute external operation, record fenced outcome
```

Records have stable identities. Claims use leases and monotonically increasing fencing tokens. Recovery defines retry eligibility, supersession, `UnknownOutcome`, expected-revision checks, bounded pagination, and crash behavior between every phase. A failure-injection matrix is required before implementation.

M2c-c adds the backend-neutral delivery-acknowledgement boundary. The reference
implementation preserves M2c-b logical slot/effect identity while adding
bounded effect scans, fenced delivery-state transitions, the durable
pre-dispatch marker, explicit UnknownOutcome recovery, and atomic applied-target
acknowledgements. It remains an in-memory semantic baseline: actual Telegram
calls, provider policy, commerce fulfillment and moderation actions remain
M3–M5 adapter/module work. Headless routing is a M3 gateway contract and must
not be implemented by manufacturing UI render intents.

## M2d — MDBX adapter

**M2d-a (merged):** `imtg_mdbx` is an optional CMake target backed by
pinned `mdbx-containers` and `libmdbx` submodules. MDBX types stay out of public
core headers. The adapter defines connection ownership, thread-bound
transactions, schema metadata, bytewise ordered keys, snapshot/read-your-writes
semantics, tombstone generations, bounded scans and explicit commit-outcome
mapping. The fixed runtime profile is `meta`, `sessions`, `processed_updates`,
`render_intents`, `outbox`, and `event_journal`; dispatch-target and applied-
target records share `outbox`, and no DBI is created per user or chat.

**M2d-b:** complete installed-package export without weakening the
backend-neutral contract.

## M2e — durable discovery, conformance and recovery integration

Follow [ADR 0017](adr/0017-durable-due-index.md) and the [due-index
contract](contracts/DUE_INDEX.md): storage primitives, outbox selection,
offline recovery and qualification. Do not activate render indexing before
outbox acceptance. This track does not gate the existing Guardian profile.

Run the same backend-neutral suite against InMemory and MDBX: schema compatibility, atomic multi-record commit, duplicate updates, revision conflicts, render-intent recovery, TX1/TX2 crash points, stale fencing rejection, uncertain commit, interrupted migration restart, bounded scans, and shutdown with pending work.

## Entry gates

- M1 exact-head CI is green in Debug and Release; ASan/UBSan is green where supported.
- Action registration generations, dispatcher lifetime/reentrancy, bounded admission, and runtime shutdown contracts are approved.
- The failure-injection matrix and transaction ownership rules are reviewed before any MDBX code is added.
