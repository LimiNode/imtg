# Storage contract

**Semantic owner:** persistence maintainers. **Status:** M2a protocol and deterministic in-memory reference backend are implemented in `src/imtg/storage/storage.hpp`; M2b adds typed session, processed-update, and minimal render-intent repositories; M2c-a adds claims/fencing, M2c-b adds reconciliation/outbox publication, and merged M2c-c adds the backend-neutral delivery lifecycle and acknowledgement boundary. Complete recovery conformance and MDBX remain planned.

## Core interfaces

```cpp
// M2a/M2b API excerpt; M2c claim/delivery interfaces live under
// src/imtg/sessions/ and src/imtg/reconciliation/.
enum class CommitOutcome { Committed, RejectedConflict, Failed, Unknown };
struct CommitResult {
    CommitOutcome outcome;
    std::optional<Error> error;
};

class ITransaction;

class IStorageBackend {
public:
    virtual ~IStorageBackend() = default;
    virtual Result<std::unique_ptr<ITransaction>> begin_transaction(
        TransactionMode mode) = 0;
};

class ITransaction {
public:
    virtual ~ITransaction() = default;
    virtual CommitResult commit() = 0;
    virtual void rollback() noexcept = 0;
};

class UnitOfWork {
public:
    static Result<UnitOfWork> begin(IStorageBackend&, TransactionMode);
    CommitResult commit();
};

class ISessionRepository {
public:
    virtual ~ISessionRepository() = default;
    virtual Result<std::optional<SessionRecord>> load(
        const ConversationKey&, ITransaction&) = 0;
    virtual Result<SessionRecord> create(SessionRecord, ITransaction&) = 0;
    virtual Result<SessionRecord> save(
        SessionRecord, StorageRevision expected, ITransaction&) = 0;
    virtual Result<void> erase(
        const ConversationKey&, StorageRevision expected, ITransaction&) = 0;
};

class IProcessedUpdateStore {
public:
    virtual ~IProcessedUpdateStore() = default;
    virtual Result<bool> record_if_new(UpdateIdentity, ITransaction&) = 0;
};

class IRenderIntentStore {
public:
    virtual ~IRenderIntentStore() = default;
    virtual Result<RenderIntentId> append(const RenderIntent&, ITransaction&) = 0;
    virtual Result<std::optional<RenderIntent>> load(
        const RenderIntentId&, ITransaction&) = 0;
};

// M2c claim, fencing, reconciliation and outbox interfaces live under
// src/imtg/sessions/ and src/imtg/reconciliation/.
```

`UnitOfWork::begin()` returns a move-only owner of one transaction. The transaction borrows its
backend, so the backend must outlive the `UnitOfWork` and every repository call using it. A
transaction is owned by the thread that created it; cross-thread access is rejected. Its snapshot
is stable, reads include pending writes, and all writes in one commit are published atomically.
`create_if_absent`, `write`, and `erase` use expected revisions. Revision zero is reserved for a
key with no generation. Each changed key advances exactly once per successful transaction;
repeated writes expose the same candidate committed revision, and a fresh transaction observes
that exact revision after commit.
Creating and then erasing a key that was absent at transaction start is a net
no-op: the original absence or tombstone generation is restored, even after
repeated create/write/erase cycles. If the key was initially visible, its final
deletion still advances its generation once.
`ITransaction::watch(namespace, key, expected_revision)` registers a compare-only read dependency;
the in-memory backend validates it under the publication lock, so strict session revision checks also
fence self-transitions that have no session write. Backends without this capability fail closed when
the strict processor policy requests it. A watch-only commit validates dependencies without copying or
publishing the record map and does not consume publication failure injection. If the watched key has a
pending write in the same transaction, the dependency observes that transaction-visible generation and
is fenced against the pending write's original backend generation; the normal write-set CAS remains
authoritative. This makes watch-before-write and watch-after-write equivalent without masking concurrent
changes.
The destructor rolls back only a definitely active transaction. After `Unknown`, the transaction
is terminal: callers must recover by reading authoritative state in a new transaction and must not
retry or roll back the original operation.

Names and value layouts may change during implementation, but these semantics are normative. `CommitResult` always carries one outcome and may carry diagnostic error data: `Committed` is visible, `RejectedConflict` and `Failed` are known not committed, and `Unknown` may be committed. A transaction belongs to one worker/thread. Repository calls borrow it and never commit independently. `UnitOfWork` rolls back on destruction only while the transaction is definitely uncommitted. After `CommitOutcome::Unknown`, it enters an indeterminate terminal state: it must not call rollback, replay writes, or report failure as if no commit occurred. Recovery identifies the operation using durable update/intent IDs and reads authoritative storage state in a new transaction.

The in-memory reference backend uses snapshot/optimistic semantics: a transaction reads a stable snapshot, sees its own writes, validates expected revisions at commit, and atomically publishes its write set. It supports multiple active optimistic writers. A backend fixture may declare that it supports only one active writer; portable conformance cases do not require parallel writers, while conflict-at-commit cases run only for capable backends. `record_if_new` returns `true` only for a new identity. Render-intent and outbox `claim_batch` return each row with an opaque, monotonically fenced `ClaimToken` and lease expiry. `complete`/`acknowledge` succeed only for the currently active token; an expired or superseded worker receives `StaleClaim` and cannot overwrite a newer owner's result.

The M2c render-intent, claim, fencing, applied-target and transactional outbox
design is specified in [ADR 0005](../adr/0005-m2c-render-intent-reconciliation.md).
The reference implementation writes schema version `OE2` for outbox effects and
continues to decode legacy `OE1` rows. It uses
`LES1` for logical slots, `LT1` for canonical logical target identities, and
`AT1` for applied targets. Internal `DT1` rows in `outbox_dispatch_targets`
reserve a canonical target for an admitted attempt; acquisition/release and
effect transitions are one transaction. These are logical outbox metadata,
not an additional per-chat DBI. `LT1` is a versioned, length-prefixed identity that
binds the complete canonical `ConversationKey` to a stable logical slot. Every
outbox and applied-target row must use this canonical identity; a raw slot or
legacy unscoped identity is rejected rather than silently reused. The optional
`physical_identity` field in `AppliedTargetState` remains separate and is only
populated after transport confirms the mapping. The logical namespaces
are `outbox_effects`, `applied_targets`, and the existing
`render_intent_claims`/`render_intent_generations` side state. A future MDBX
adapter maps them to the planned `outbox`/metadata profile without creating
per-conversation DBIs without changing logical identities; this in-memory
mapping makes no durability claim. Encoders cap individual fields at 1 MiB,
logical slot and physical-key identities at 4096 bytes, and complete records at
4 MiB. Payload digests use the standard FNV-1a 64-bit algorithm with its
versioned `fnv1a64:` label; they detect accidental mismatch and are not
authentication or authorization primitives.

The M2c-c delivery repository claims bounded pages with a monotonic token and
lease, stages `DispatchAdmitted` for confirmed commit before an external call,
and rejects stale renewal or acknowledgement attempts. Admission re-reads and
watches the existing render intent, session, and desired-generation marker; an
effect whose session revision is no longer current cannot reach the external
call. A confirmed success updates the effect and `AppliedTargetState` in one
caller-owned transaction; desired and confirmed applied revisions never
decrease, and a physical transport identity is written only with that
confirmation. `UnknownOutcome` is not claimable by default: it can return to
retryable work only when the caller supplies an explicit safe-repeat proof, or
reach `Succeeded` through the typed `resolve_unknown_success()` path with
exact effect/token/effect-row/applied-row-revision/LT1 evidence and a
still-matching DT1 owner. A
same-revision independent `Always` intent remains eligible; a state-change
effect cannot overwrite another confirmed effect at that revision. Lease
renewal is monotonic and rejects a shorter expiry. This reference behavior is
logical in-memory semantics, not process-crash durability. The normative
state/commit/retry rules and reference failure-injection evidence are in
[TELEGRAM_DELIVERY.md](TELEGRAM_DELIVERY.md).

## Revisions, errors, and migration

`save` requires the caller's expected revision. A mismatch returns a typed conflict and leaves the record unchanged. Storage errors distinguish not-found, invalid input, conflict, stale claim, unavailable/timeout, serialization/schema failure, permission failure, revision exhaustion, and unknown commit outcome. Reads use a consistent transaction snapshot where the backend supports it.

Deletion advances the key generation and retains a tombstone. Recreating the same logical key
advances from that tombstone, so a transaction holding an older generation cannot overwrite the
new record (ABA protection). The in-memory baseline retains tombstones for the backend lifetime.
A durable adapter may compact them only with an equivalent generation registry or a proven safe
epoch policy that cannot admit a stale transaction; cleanup policy is adapter-specific and must be
covered by its conformance tests.

Schema versions are explicit per logical table/profile. Applications validate the expected schema
before serving traffic. The M2a reference backend rejects both validation and transaction intake
while metadata is `Migrating` or `RecoveryRequired`; only `Stable` accepts transactions.
Migrations are ordered, idempotent or resumable, recorded transactionally where possible, and
recovery states what happens after a crash during migration or commit.

## Recoverable command-to-delivery chain

Required state changes use synchronous `ctx.dispatch()` command handling inside the per-conversation serialization boundary. Asynchronous EventBus notifications may observe committed work, but cannot be the sole carrier of a required transition or outgoing effect.

Transaction 1 processes an update:

```text
begin UnitOfWork
  record_if_new(update_identity)
  load current session at revision r
  validate authorization/action against current state
  apply FSM transition and save with expected revision r
  append durable RenderIntent(conversation_key, new_revision)
commit
```

After commit, a renderer worker claims the intent, loads committed state, builds desired UI, and reconciles it against applied UI. Transaction 2 persists the result:

```text
begin UnitOfWork
  append planned OutboxEffect(desired_revision, operation)
  complete or supersede RenderIntent at expected intent revision
commit
```

The publishable TX2 plan must carry the immutable intent/conversation identity,
session revision, desired-generation value and marker revision, logical target
and operation identity, applied-target row and confirmed-applied revision,
render policy, and the original claim token and claim-row revision. TX2 loads
and watches the authoritative session, generation marker, applied target,
claim, and outbox identity before staging any effect or claim transition.
The authoritative applied-target `desired_revision` must not be newer than the
plan being published; an `Always` plan also rejects a confirmed-applied
revision newer than its desired revision. Applied-target physical identities
are bounded to 4096 bytes in the reference format and are validated on both
write and decode.
`AtomicReconciliation::stage()` is fail-closed for borrowed transactions: an
error or exception escaping the call rolls the entire transaction back,
including staged effects and derived hints from injected repositories.
Exceptions propagate. The owner must not commit after failure. Recovery
after `Unknown` compares the original attempt's claim, exact immutable effect
payload, and all fencing evidence; changed or insufficient evidence is
`Inconclusive`, not success. No-op recovery requires `Completed` evidence, not
merely `Planned`.

A crash after transaction 1 leaves the render intent recoverable. A crash before transaction 2 commits leaves no visible effect and keeps the intent eligible. A crash after transaction 2 leaves a durable outbox row. Telegram HTTP is outside both transactions and may become `UnknownOutcome`. Independent physical databases have no cross-database atomicity guarantee.

## Mandatory versus optional services

The [guardian domain](GUARDIAN_MODERATION.md) uses scoped GM1 records in
event_journal and the existing outbox namespace. It adds no DBI and does not
reinterpret the UI session, effect or applied-target codecs.

Mandatory runtime persistence is `meta/schema`, sessions, processed updates, render intents, outbox, and technical event journal. User, chat, settings, permissions, jobs, and message history are optional application modules; M4/M5 may provide implementations. Message content is opt-in, retention-bound, and deletable.

## Initial MDBX profile

MDBX uses a calculated DBI budget. The M2d-a profile requires **6 physical DBIs**: `meta`, `sessions`, `processed_updates`, `render_intents`, `outbox`, and `event_journal`. The `outbox` DBI also stores dispatch-target metadata and applied-target state under reserved key prefixes; this is one physical namespace, not a DBI per logical record category. Optional modules declare their DBIs and secondary-index DBIs (for example users `+1`, chats `+1`, history data `+1` plus each enabled lookup index). Configuration computes `required_dbs = runtime_dbs + module_dbs + index_dbs + reserved_headroom` and fails before opening the environment if `max_dbs` is insufficient. It never creates a DBI per user/chat. The current adapter reserves `max_dbs = 8` by default: six runtime DBIs plus two headroom slots.

Logical keys use composite encodings such as `(bot_id, conversation_scope, chat_id, thread_id, user_id)` where applicable. Byte ordering is fixed before implementation so range scans are deterministic. Pagination uses bounded ranges and continuation keys. Transactions are short-lived, single-owner, and never hold network calls or user callbacks. MDBX reader/writer limits, map-size errors, and retryable conflicts become typed errors.

**Verification:** the M2a fixture-based conformance suite currently covers schema compatibility and
intake gates, stable snapshots/read-your-writes, one-increment repeated CAS writes, revision
boundaries, delete/recreate ABA rejection, rollback-on-destruction and move-assignment, read-only
rejection, duplicate creates, optimistic conflicts, atomic multi-record publication, ownership,
allocation-free no-op commits, and deterministic known/unknown failure injection. Parallel-writer
cases are capability-gated for
future single-writer backends. M2b additionally covers typed session encoding/recovery within backend
lifetime, optimistic session saves, processed-update deduplication, and atomic TX1 publication of a
session transition plus minimal render intent. M2c-a/b cover bounded intent claims and TX2
reconciliation; merged M2c-c adds bounded delivery claims, lease fencing,
late-ack rejection, target ownership and acknowledgement failure injection. Migrations beyond
schema metadata, durable due-index queries, DBI-budget calculation and cross-backend recovery
remain M2d/M2e work. **M2d-a** adds `imtg_mdbx` behind `IMTG_BUILD_MDBX`,
using pinned `mdbx-containers` and `libmdbx` sources. The adapter and header are
source-build-only, not installed, until M2d-b. Its conformance executable
proves close/reopen persistence, snapshot consistency, read-your-writes, atomic
multi-record commit, CAS and ABA fencing, bounded scans, read-only rejection,
thread ownership, and schema migration-state admission. Native commit errors
remain conservatively `Unknown`; crash injection, due indexes, migration
execution and installed-package export remain M2d-b/M2e work. **Dependencies:**
none in core; the MDBX adapter is optional.

The opt-in M2e profile, distinct from D2, is specified in the
[due-index contract](DUE_INDEX.md). It does not change the default
catalog or permit derived evidence to replace a canonical read.

The MDBX adapter fails closed when a C++ exception escapes an owner-thread
`create_if_absent`, `write`, or `erase` after writable-state admission. It rolls
back the whole transaction, including earlier staged records, before propagating
the exception. The terminal transaction rejects reads, scans and commit; callers
must start a new transaction. Allocation failure is not converted into a newly
allocated diagnostic. This rule does not change uncertain native commit handling.

The fixed logical-namespace routing and version-1 binary physical key encoding
are specified in [the MDBX ADR](../adr/0006-m2d-mdbx-storage-adapter.md).
Public meta keys cannot reach internal schema metadata. Real session, processed
update, intent, generation, claim, effect, DT1 and applied-target repositories
are exercised together through TX1/TX2, rollback and normal close/reopen.
Use one long-lived connection per environment per process. Create all six
tables and IMS1 in a single transaction on an empty catalog only. On every
startup strictly attach all six and validate once before publishing the
backend. Reuse those wrappers for mapped reads and bounded scans, without
native CRUD or per-request DBI setup. Share the backend across repositories
and drain workers before releasing it. On reopen supply the exact
IMS1 schema, including migration state. A matching non-stable profile is
inspectable but cannot admit transactions. The lifecycle test counts opens,
table setup and transactions over 10,000 reads and concurrent snapshots.
The process test coordinates two would-be creators, then checks abrupt exit
before and after publication. This does not model power loss.

The optional `MdbxStorageConfig::geometry` sets byte-aligned creation parameters
and requires matching fixed parameters on reopen (not the initial size).
`opening_geometry()` reports the effective startup snapshot. A writable
opener inspects existing sizing before connecting. This check is not a
lock. Concurrent creators in separate processes must agree on creation
parameters. Serialize startup against replacement, resizing (including
growth by a writer) and changes of profile. An incompatible request for
an existing stable file fails before writable open. A read-only reopen
does not provision the file. Do not use a second environment owner for the
same file in one process.

Quiesce workers before closing. An active transaction refuses close without
retiring the backend. After retirement, `is_open()` stays false even on
disconnect failure. A busy native handle can be closed again after drain;
failure after release is terminal. A successful close is idempotent.

MDBX uses preopened KeyValueTable wrappers, one explicit native transaction
and native read-your-writes. A watch validates the current transaction view;
writer exclusion protects the original generation through publication. No
second copy of staged values or separate watch log is required. The optimistic
in-memory backend still checks its dependencies at publication.

MDBX shares one physical scan budget across the transaction's namespaces and
pages. It charges key/value bytes, records (including tombstones) and probes,
including failed seeks. The end probe on any page costs a probe, not the
record or bytes of the next logical namespace in the same DBI. Binary
continuations are exclusive even at the configured or native key limit.
Independent point reads permit saving progress.
IMS2 [indexed claims](DUE_INDEX.md#discovery) use a separate cumulative
canonical-candidate allowance, not a new point budget for each candidate.
`scan()` returns `StorageReadLimitExceeded` rather than a partial result.
`scan_page()` can instead return a non-empty `resume_after` key, even with no
visible rows. Consume the entire page before advancing strictly past that
key in a **new** transaction. If only a prefix was consumed, resume after the
last consumed visible key instead. Without `resume_after`, only a short page
means exhaustion. A new transaction does not preserve the old snapshot.
No progress under a physical limit is a typed error, not EOF; investigate
the configured limits and row size before retrying. Backends without
physical budgeting can implement just the complete-page `scan()` contract.

Use `scan_range_page(namespace, continuation, through, limit)` when the end
of an application range matters. The bytewise interval is **(continuation,
through]**. Empty lower and upper keys mean the beginning and the end of
the namespace respectively. Equal nonempty bounds contain no records;
reversed bounds are invalid. The same visibility, physical budget, progress
and restart rules apply. Both supplied bounds must fit the normal key cap.
A seek or end probe can spend a probe, never the records or bytes beyond
`through`. Filtering a wider page afterwards does not implement this
contract. The default implementation supports only an empty upper key and
otherwise returns `StorageUnavailable`. Rebuild consumers of `ITransaction`
when adopting this interface revision.
