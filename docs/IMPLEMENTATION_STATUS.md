# Implementation status

The [Guardian trial](../examples/guardian-bot/TRIAL.md) adds an opt-in
launcher, mandatory read-only preflight, level-bound IMS1 stores and
process-level restrictions. Poll reports time local batch dispatch only.
L0, L1, L2, operational and release acceptance remain separate and unverified.

The [polling profile](contracts/GUARDIAN_PROTOCOL.md) adds two bounded
read-only probes: exact numeric chat lookup and webhook presence. They do
not implement a webhook or establish that a bot is live accepted.

The reference outbox and TX2 staging roll back the entire active borrowed
transaction if an exception escapes a mutation. This hardening is independent
of indexed discovery. See [the delivery contract](contracts/TELEGRAM_DELIVERY.md).

PR #56 merged into `main` at `d9d854367ea41f66b6883d3bde33868698b99e82`.
The F-07 corrective retires rejected and discarded runtime callbacks outside
the mailbox lock, isolates worker self-join detection from coordinator joins,
and freezes the Telegram middleware list without copying user targets under
the registration lock. Isolated CTest cases cover ready rollback, fail-stop,
concurrent shutdown, route growth and middleware copy/destruction. This is a
local lifecycle guarantee, not a durable delivery receipt.

PR #52 merged into `main` at `14db35ab78f936de97519841d1586bd26afd1722`.
Its tree matches reviewed HEAD `5fa9d55ebee9d4bc8c7a48dcdd78cd4c8d4413f8`.
The [guardian plan](GUARDIAN_VERIFICATION_PLAN.md) records post-merge CI
and separates the new protocol, optional moderation and application gates.

The 2026-11-24 corrective composition is historical: #51 was integrated via #52,
not merged separately.
It assembles B1–B6, D1 and E1 with exact source/provenance recorded in the
[composition note](research/CORRECTIVE_COMPOSITION_2026_11_24.md).
Historical combined-tree results are tracked by exact HEAD in #51;
that validated publication HEAD is `587220781dab18f2c2e1e343e22997abdc04ea87`
on the old integration base. Its local explicit-C++17 combined Debug and
Release passed 37/37 each, plus six installed consumers and strict Doxygen.
These results are not evidence for the later recomposition.

The 2026-11-30 candidate is recomposed on merged main
`bb461d62c0f24bf50cc688820844a04b09f064ce` (including #36), preserving the
previous composition history. It adds RAII update reservations, exception-safe
validation admission, and explicit fail-stop semantics. A callback-scope guard
records invoked callbacks in completed history even when diagnostic allocation
throws. Tasks discarded before invocation release only their own reservation;
they do not fabricate semantic completion. The
[recomposition gates](research/CORRECTIVE_RECOMPOSITION_2026_11_30.md) separate
the recomposition checks from historical publication evidence. The submitted
review on #52 was a comment, not a GitHub approval.
D2, E2–E5, F, incoming
server/webhook work and releases are not part of this corrective.

The MinGW MDBX allocation-injection executable links a static C++ runtime so
out-of-line STL allocations enter its replacement global new. Explicit C++17
Release exposed the dynamic-DLL interception gap; same-object relinking restored
the complete sweep. This is test-only, not a production runtime requirement.

The B2 allocation harness now distinguishes unrecoverable MSVC Debug STL proxy
allocation from propagating mutation exceptions. Iterator diagnostics stay at
their normal Debug setting. Only in that STL profile, allocations no larger than
`std::_Container_proxy` are outside the recoverable sweep; this also excludes any
other tiny allocation of that size, not just proxies. Other toolchains retain
the full sweep. ST-1 rollback assertions and ST-2 revision/watch cases remain.
The unfiltered diagnostic and standalone string probe are retained separately;
their expected terminate exit is not evidence of successful rollback.

The isolated B3 corrective shares render-intent semantic validation across writes
and persisted reads and rejects malformed metadata patches before deduplication.
The common storage conformance suite exercises failed-update rollback, corrected
retries, zero-revision persisted intents and claim admission on InMemory and,
when enabled, MDBX. It preserves existing record bytes and fencing.

The isolated B4 corrective makes node/scope mutation exceptions terminal for
that render. Allocation sweeps cover root, child and nested-scope growth;
`finish()` cannot publish a partially built tree. Duplicate-ID and scope-lifetime
semantics remain unchanged.

The isolated B6 corrective makes provider identity a lifetime-bound const
reference. Registry lookup and identity comparison do not allocate; the public
interface, fake implementation and callers use the same contract. This is an
interface change for provider implementations, not a provider/payment-policy
change. Concrete external payment adapters remain unimplemented.

The isolated B5 corrective checks token-expiry conversion and ManualClock
addition, and compares conversation keys numerically without encoding or
allocation. Storage rounding and wire bytes are unchanged. The pinned TimeShield
`DeadlineTimer::start` uses steady-clock duration_cast and saturation, not the
required checked wall-clock conversion/rejection contract; it is not substituted.
The local integral conversion helper is limited to supported whole-factor clock
periods. Full TimeShield integration (F) remains separately planned.

The isolated E1 corrective audits the actual include DAG, including source-only
MDBX, local paths and spaced include directives. The manifest distinguishes
public, private and source-only headers; narrow public contracts remain valid
cross-domain entry points. Positive and negative fixtures cover boundary and
cycle violations without new blanket exclusions or file moves.

The [architecture remediation plan](ARCHITECTURE_REMEDIATION_PLAN.md) orders
the 2026-11-21 audit work before further Telegram/webhook expansion. The
integration publication preserves original composition `467f6f46`; a dedicated
Linux Debug/Release CI job enables all modules simultaneously and checks the
flat boundary before configure. See [source and local evidence](research/M3_COMPOSITION_EVIDENCE_2026_11_21.md).
This does not mark the behavioral or structural remediation as complete.

The isolated callback-lifetime corrective detaches notification and action
entries under their mutexes and destroys captures after unlocking. Notification
quiescence also counts detached capture cleanup, with allocation-free rejection
of capture-cleanup self-wait. Timeout-isolated regressions cover reset, close,
unregister, reentrant destruction, and concurrent close waiting for cleanup;
entry/vector allocation-failure regressions also cover subscription cleanup.
Registration additionally retains local entry ownership across throwing map
insertion and prepares encoder-bearing handles before locking. A bounded
allocation sweep covers failed publication, reentrant handler/encoder cleanup,
route reuse and duplicate registration; existing in-flight tests remain active.
This does not move the notification types or alter callback delivery policy.

Local integration validation combines outgoing #41 with mandatory logging #38.
The implementation uses LogIt++ privately in core/router, preserves semantic
error hooks and application logger ownership, and retains optional Telegram
modules. This note describes the isolated validation tree, not merged `main`.

The optional M3a router and M3b-a transport including the Kurlyk adapter
were integrated via #52. Integration is not a release or live acceptance.
PR #53 merged the Guardian protocol into `main` at
`b4111a6aaf7d3ce4b73b5b416e2a23a7d3ae5d47`. It adds bounded long polling
and typed headless updates; see the [coverage table](contracts/GUARDIAN_PROTOCOL.md).
Its F-08 corrective isolates unsupported or malformed records without implicit
ACK, halves oversized batches down to one and requires explicit owner recovery.
Topic selection, departure messages and finite ban timestamps are supported.
The poller can surface a permanent application barrier at the first unconfirmed
identity without treating a transient handler error as authorization to skip.
There is no general payment decoder, durable polling cursor or live acceptance.

Draft #54 shares [delivery lease eligibility](adr/0016-guardian-domain-outbox.md)
without importing sessions into the headless service. It adds
[optional newcomer verification](contracts/GUARDIAN_MODERATION.md),
including transactional moderation, authenticated keyboards and a fenced
preflight retry before dispatch. A local yield or expired pre-dispatch lease
does not spend an external retry. A compensating restore is distinct from a
trust grant. This is not the general M5 service or a live anti-spam deployment.
The moderation corrective records bounded replay evidence, distinguishes
undelivered prompts from human timeouts, requires finite Remove and preserves
uncertain work for audited offline resolution without bot credentials.
Read-only replay probes precede lookups; intake-budget overflow is a durable
per-subject overload decision. Confirmed approval pairs one join independently
of trust TTL. Live dispatch ownership fences offline resolution after local
retirement. Arrival generations are local
observations only; a remote conditional ban or approval is not available.
The GM1 application records remain an unreleased draft; old incomplete tuples
are rejected, not migrated. See [retention and operator requirements](contracts/GUARDIAN_MODERATION.md).

Draft #55, the [guardian-bot example](../examples/guardian-bot/README.md), combines
the merged protocol with moderation, Kurlyk and source-built MDBX. It bounds lookup and delivery
starts, processes departures, records intentional skips, handles explicit
polling barriers, and includes a scoped offline inspection and resolution CLI.
Direct Ban rechecks the original subject snapshot. Maintenance distinguishes
local yields from external failures, with extra time only for compensation.
The first-poll recovery permit covers explicit replay-horizon barriers.
The experimental D2 composition uses physical scan continuations and
`ITransaction::scan_range_page` for all three retention classes. Both
reference storage and MDBX implement the inclusive application bound;
other backends must implement it to support Guardian maintenance.
The composition checks a single environment across repository,
concurrent reader/writer and Guardian workloads. The optional Guardian map
ceiling is a creation profile, not a resize command. This branch is not
evidence of a merge or of qualification against a released dependency.
The [verification plan](GUARDIAN_VERIFICATION_PLAN.md) separates synthetic
HTTP, local operator checks, integrated storage, and the still unauthorized
live Telegram trial. There is no hard callback latency guarantee.

Flat dependency wiring is owned by `external/CMakeLists.txt` for MDBX and
`cmake/ImtgKurlykDependency.cmake` for the optional outgoing HTTP adapter.
Direct pinned siblings or parent-owned targets are used without recursive
initialization or configure-time downloads. The Git inventory check includes
the network profile; see [dependency boundary](../external/README.md). This
pins Kurlyk `v1.2.1` at `8998ca6f167f7bfc6e34742149cbeafc2900eb7c` for the
outgoing adapter. This does not complete M2d-b installed export or M2e crash
recovery.

M2c-a, M2c-b, and M2c-c are merged in `main`. M2d-a MDBX source-build
foundation and the flat dependency boundary are merged in PRs #24 and #26.
M2d-b and M2e remain planned until installed export and cross-backend recovery
evidence are independently reviewed.

The M2d-a corrective adds explicit logical namespace routing into the six DBIs,
versioned binary key prefixes, isolated internal schema metadata, native-key
size admission and real M2b/M2c repository integration/reopen tests. Both the
MDBX target and header remain source-build-only. The D2 candidate adds transaction-wide
physical scan limits and explicit progress across hidden records. Continuation
seeks charge a boundary probe but no rows of the adjacent namespace. It exposes
validated creation geometry, effective startup sizing and explicit shutdown
semantics for refused, busy and terminal closes. The merged source-build slice does not
establish process-crash durability. D2 tests cover concurrent same-profile
creation, incompatible requests against a stable file and preservation of
grown geometry on read-only and writable reopen. Pre-open metadata is not
a lock against replacement or concurrent resizing.

The [D2 table reuse change](research/mdbx-table-reuse.md) moves ordinary
CRUD, scans and atomic schema setup to the pinned `mdbx-containers` tables.
Only a pristine catalog is initialized. Original generation metadata replaces a second
copy of pending values. The byte format, package boundary and recovery gates
are unchanged; independent review and integrated Guardian verification remain
separate from the storage tests.

The MDBX transaction-safety corrective adds rollback before propagating C++
write-operation exceptions and preserves the original absent/tombstone generation
for create-then-erase net-no-ops. Deterministic allocation-failure regressions
cover partial local staging and earlier unrelated writes; the shared InMemory/MDBX
conformance case covers repeated net-no-ops and compare-only watches. Persistent
record/schema formats and uncertain native commit behavior are unchanged.

On Windows Debug, CI run `44919903577` built successfully and passed tests 1-13,
but `imtg_mdbx_storage_tests` started at 15:44:00 UTC and did not finish before
job cancellation at 16:02:52 UTC. That historical run is not passing evidence.
The subsequent exact hosted diagnostic at `dec41c12` resolves original
`create_absent/index=4` to allocation of a Debug STL proxy inside the noexcept
default string constructor; both standalone and mutation probes terminate with
exit 77. Matching MAP/PDB, compiler flags and installed STL excerpts are recorded
in the [diagnosis](research/MSVC_ALLOCATION_HARNESS_2026_11_24.md).
The ordinary harness now sweeps recoverable sizes with iterator diagnostics
enabled; successful corrected hosted execution is a separate acceptance gate.
No production MDBX workaround or longer timeout is used as a fix.

The MDBX provider corrective reuses existing targets, including explicitly loaded
local/system packages, before inspecting explicit or pinned source paths. It
performs no implicit package lookup. Defaults no longer overwrite
parent normal/cache dependency choices, and unresolved native providers fail
before the containers source can enter a nested/download fallback. The
`imtg_mdbx_Embedding` fixture builds and executes source/imported/package parent
consumers and verifies unused-path bypass, option preservation and absent-provider
failure. This does not complete the installed MDBX adapter package boundary.

The Sovetwave header-topology audit is documented in
[header-architecture.md](guides/header-architecture.md), ADR 0009, and the
accepted hybrid profile in [ADR 0011](adr/0011-hybrid-public-header-profile.md).
The main domains expose root-level umbrellas, with Telegram modules remaining optional.
All old installed leaf paths remain; the nested umbrellas forward to the root
entry points. The explicit manifest contains 29 core-package, seven optional
commerce, five optional Telegram, three generic Bot API transport, five
moderation and one standalone Kurlyk adapter entry points. Core does not include
optional adapters, commerce, or Telegram. Installed-header tests check each
enabled package inventory and every supported header as a first include.

Integration provenance for the current `main` is explicit: PR #24 merged as
`8abda4c`, PR #26 as `9e66a04`, PR #29 as `b03c778`, and PR #30 as `a1436bb`.
PR #25 and PR #28 were superseded and closed without direct merge commits.

**As of main merge `a1436bb` (PR #30):** the repository contains the complete
Telegram-free M1 foundation, the M2a backend-neutral storage protocol, the M2b
typed session/FSM semantic baseline, and the M2c-a claims/fencing plus M2c-b
reconciliation/outbox slices. M2c-c adds the merged reference delivery
lifecycle and acknowledgement boundary. M2d-a adds the optional source-build
MDBX persistence slice and pinned direct dependencies; process-crash recovery,
package export and transport remain planned for later milestones.

M1 acceptance gates are complete: deterministic rendering, typed/versioned actions, stale-handle rejection, per-conversation ordering, bounded admission and shutdown, observable worker failure, and dispatcher quiescence are covered by the offline test suite and the Debug/Release plus sanitizer CI matrix. M2a adds snapshot/optimistic transaction semantics, schema metadata, commit outcomes, and reusable conformance tests. M2b adds typed sessions, deterministic FSM transitions, processed-update deduplication, and atomic minimal render-intent publication. M2c-a claims/fencing and the M2c-b reconciliation/outbox slice are implemented; canonical `LT1` target scoping, applied-target desired-revision fencing, bounded physical identities, mandatory TX2 context/fencing, fail-closed staging, injected-repository recovery, and deterministic Unknown/interleaving tests are now covered. M2c-c adds the merged storage-only acknowledgement baseline, target reservations, a finite claim budget, typed `UnknownOutcome` success resolution, desired-state fencing at delivery admission, monotonic lease renewal, and deterministic late-success/TX1→TX2→TX1 regressions. Durable adapters and complete cross-backend recovery conformance remain open.

The opt-in [Echo trial](../examples/echo-bot/README.md) exercises the private
text path without a database. It stops on an uncertain reply; it is not
durable delivery or live acceptance.
The [Counter / Menu trial](../examples/counter-bot/README.md) connects
typed UI actions, per-user IMS1 state, session/FSM, intents and the
reconciliation outbox to send and edit. It is a single-poller example
with offline coverage, not an installed renderer or a throughput claim.
The polling projection retains the accessible callback message author,
distinct from the clicking user, for physical-origin checks.
The [Notification trial](../examples/notification-bot/README.md) persists
local events, deferred delivery, retries and uncertainty without UI records.
It rounds per-event retry deadlines up to whole seconds before persistence.
It is a private single-owner queue, not a general durable job scheduler.
Typed gateway routing and headless-handler admission are implemented in the
optional transport-neutral boundary; payment-priority handling, forms/tickets,
commerce runtime, broader moderation, durable jobs and the full M5 reference applications
are not implemented; they are dependency-gated M3–M6 work described in the
research profiles and roadmap. The optional `imtg_commerce` target now contains
only the provider-neutral payment contract baseline; it does not process live
payments or provide a production adapter. The current corrective also makes
provider selection account- and allowlist-scoped, validates exact fiat/crypto
asset scales, binds authenticated evidence to payment identities, and exposes
an atomic payment/event transaction boundary. These are contract and test
baselines, not durable storage or live provider integration.

The optional `imtg-admin` operator console is also documentation-only. Its
ImGuiX-based UI and the GUI-shell ideas referenced from `mgc-platform` are not
dependencies of `imtg_core`; an authenticated operator API, authorization and
audit contract must be accepted before a separate GUI target is implemented.

| Area | Status | Evidence / next proof |
|---|---|---|
| Architecture and contracts | `contract-only` | Markdown documents in `docs/`; review links and invariants |
| Header topology | `implemented` | [Header architecture guide](guides/header-architecture.md), [ADR 0011](adr/0011-hybrid-public-header-profile.md); domain umbrellas and independently enabled optional components, explicit manifest, compatibility shims, topology CTest and installed first-include tests |
| CMake `imtg_core` target and C++17 baseline | `implemented` | Root CMake target configures/builds; CTest executes offline core tests |
| Typed identities and deterministic clock | `implemented` | `src/imtg/core/`; M1a equality/encoding/hash tests |
| Immediate-Mode UI tree | `partial` | M1b implements immutable tree nodes, stable paths, RAII scopes, duplicate detection, and offline tests; components remain intentionally small |
| Callback actions and typed events | `partial` | M1c implements typed versioned action registry, plain injectable codec boundary, scoped context, restart reconstruction, and offline tests; Telegram authentication remains M3 |
| Controllers and application model | `partial` | M1d reference runtime provides render/command callbacks; richer controller composition remains planned |
| Conversation scheduler and reference runtime | `partial` | M1d bounded worker pool with per-key serial mailboxes, transactional admission rollback, bounded queues, synchronous commands, fake reconciler, allocation-safe observable fail-stop status, bounded publication/shutdown and notification tests |
| FSM and sessions | `implemented` | [SESSIONS_AND_FSM.md](contracts/SESSIONS_AND_FSM.md); `src/imtg/sessions/`; `imtg_session_tests` covers encoding, transitions, deduplication, conflicts, and atomic TX1 |
| Storage protocol and in-memory backend | `implemented` | [STORAGE.md](contracts/STORAGE.md); `src/imtg/storage/storage.hpp`; fixture-based `imtg_storage_tests` conformance suite with revision, ABA, schema-gate, ownership, and commit-outcome coverage |
| Durable repositories and MDBX backend | `partial` | M2d-a optional source-build `imtg_mdbx` target, pinned `mdbx-containers`/`libmdbx`, six-DBI profile, shared conformance and persistence/reopen tests; package export and crash proof remain M2d-b/M2e |
| Telegram gateway / transport | `partial` | Optional `imtg::telegram` typed update boundary, generic `imtg::telegram_transport` request/result validation, and standalone `imtg::telegram_kurlyk` outgoing HTTP adapter over released Kurlyk `v1.2.1`; its positive request-body bound cannot exceed `LONG_MAX`. Fake and real loopback tests cover limits, malformed/lost responses, cancellation, no retry and isolated request groups; installed consumer, parent-target reuse and headers are checked. General worker/outbox orchestration, incoming webhook, durable inbox and live Telegram remain unimplemented |
| Newcomer verification | `partial` | [Guardian](GUARDIAN_VERIFICATION_PLAN.md): bounded polling merged; scoped moderation, authenticated keyboards, domain outbox, MDBX reopen, local recovery and a source-only application under review. No live acceptance or crash guarantee. |
| Payment provider contracts and capability audit | `partial` | [PAYMENTS.md](contracts/PAYMENTS.md), [PAYMENT_PROVIDER_CAPABILITY_AUDIT.md](research/PAYMENT_PROVIDER_CAPABILITY_AUDIT.md), optional `imtg_commerce` identities, account-scoped eligibility, exact asset-scale validation, evidence binding, shared `CommitResult` payment transactions, explicit refund policies and `imtg_payment_contract_tests`; provider adapters, durable persistence, webhooks and onboarding remain future work |
| Render intents, reconciliation, and outbox | `partial` | M2c-a claims/fencing, M2c-b canonical `LT1` target scoping, and M2c-c bounded delivery claims, dispatch admission, fenced acknowledgements, monotonic applied-target evidence, retry/Unknown policy, and supersession are merged; durable adapters and full cross-backend recovery remain future work |
| Localization | `planned` | M4 catalog, fallback, and pluralization tests |
| Users, chats, history, access control, jobs | `planned` | M4/M5 service and retention tests |
| Build targets, releases, CI | `implemented` | CMake install/export package, Debug/Release CTest, and CI matrix |
| Operator console (`imtg-admin`) | `planned` | [Operator console contract](contracts/OPERATOR_CONSOLE.md) and [ADR 0008](adr/0008-operator-admin-console.md); no GUI source, transport, or dependency is present |

README sketches and this design do not imply a working build. This table must be updated whenever a later PR changes implementation coverage.
