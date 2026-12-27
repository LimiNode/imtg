# Header architecture and dependency audit

The private `storage/detail/outbox_due.hpp` declares only the shared change
plan used by the storage implementations after their storage entry point.
It is not installed. The OE projector is bound by the reconciliation
repository when creating a profile; storage does not include reconciliation.

**Status:** normative hybrid profile; root-umbrella migration implemented in this slice,
pending independent review.
**Scope:** `core`, `actions`, `storage`, `sessions`, `reconciliation`, `ui`,
`runtime`, the optional `commerce` addendum, the optional `telegram` gateway
boundary, the optional `telegram_transport` boundary, and its standalone
optional kurlyk adapter. The optional moderation target is separate from all HTTP components.

This guide records the current include topology and the selected hybrid
profile: domain umbrellas plus standalone public components and optional modules
([ADR 0011](../adr/0011-hybrid-public-header-profile.md)). It is a
dependency contract, not permission to perform a repository-wide mechanical
rename. Structural migrations are delivered as small, independently tested
implementation PRs.

## Rules

1. A complete domain owns one public umbrella at
   `src/imtg/<domain>.hpp`. Domain implementation headers and non-template
   sources live under `src/imtg/<domain>/`.
2. An umbrella includes its lower-level domain entry points first and then its
   own public components in a deterministic order. It is the supported way to
   consume a domain as a unit.
3. The domain dependency graph is a DAG. A domain must not include an
   umbrella or leaf from a domain above it, and an umbrella must not include
   itself through any path.
4. A leaf never includes its own domain umbrella. A public standalone header is
   self-contained and may be included first in a translation unit.
5. A private leaf may rely on the context established by its umbrella only when
   that fact is explicitly documented. Private leaves are not installed or
   tested as standalone public API.
6. Cross-domain includes use an installed public entry point such as
   `<imtg/core.hpp>`. Intra-domain includes use local paths such as
   `"session.hpp"`; `..` relative includes are forbidden.
   Narrow data/contract components explicitly named in the public manifest are
   also valid cross-domain entry points; the full umbrella is not mandatory.
7. Public include paths describe contracts, not the physical implementation
   layout. The install manifest names the supported umbrellas and standalone
   headers explicitly; implementation-only headers are excluded.
8. A meaningful public type normally owns one `CamelCase.hpp` header. Related
   value types may remain together when splitting them would create artificial
   coupling or a DTO-only file explosion. Umbrellas and utility headers use
   the documented `snake_case.hpp` convention.
9. Template definitions belong in the owning header or an intentionally paired
   `.tpp`/`.ipp` file. Non-template `.cpp` files remain beside their owning
   header.

## Audit snapshots

### Implemented hybrid entry points

The migration now provides root umbrellas for `core`, `actions`, `storage`,
`sessions`, `reconciliation`, `ui`, `runtime`, optional `commerce`, the
optional `telegram` gateway boundary, and the optional `telegram_transport`
boundary. Each includes lower-level domain
umbrellas before its local public components. `telegram` depends on `core` and
`runtime`, but remains outside `imtg_core` and is installed only when its
optional target is enabled. `telegram_transport` depends on `telegram` and is
installed only with `IMTG_BUILD_TELEGRAM_TRANSPORT=ON`.
Public leaves remain self-contained. Normal implementation units start with
their domain umbrella; no runtime algorithm or public declaration is changed.

`cmake/ImtgPublicHeaders.cmake` explicitly enumerates 29 core-package headers,
seven optional commerce headers, five optional Telegram gateway headers, and
three optional generic Telegram transport headers. The nested `telegram/data.hpp`
entry includes only protocol values and requests, with no runtime, router,
HTTP or JSON dependency. The standalone client imports only this data boundary;
`LongPoller.hpp` explicitly includes runtime. The private transport `detail/guardian_codec.hpp`
requires the transport umbrella first and is neither installed nor public. No
recursive source-header installation remains. Core-only installation excludes
optional modules; source-only MDBX is not in the public manifest. The
installed-header fixture compares the complete real header inventory to the
manifest and compiles every entry first. Optional fixtures link their headers
to the corresponding `imtg::commerce`, `imtg::telegram`, or
`imtg::telegram_transport` target.

The five optional moderation entries are `imtg/moderation.hpp` and the
standalone `records.hpp`, `challenge.hpp`, `VerificationRepository.hpp` and
`NewcomerVerificationService.hpp` under `imtg/moderation/`. Their target is
`imtg::moderation` (installed component `moderation`), depending on the public
core, storage (including standalone `storage/delivery.hpp`) and Telegram data contracts. Private
`moderation/detail/` headers use the moderation umbrella context; `transitions.hpp`
also requires Database. No vendor symbols are exposed.

`<imtg/telegram_transport/KurlykHttpTransport.hpp>` is a separate standalone
optional component. It is installed only with
`IMTG_BUILD_TELEGRAM_KURLYK=ON` and links through `imtg::telegram_kurlyk`.
Its implementation starts with that header, not the generic transport umbrella.
The public header depends only on the generic imtg transport contract; vendor
headers stay implementation-only. Neither `telegram_transport.hpp` nor any core
umbrella includes this adapter. Its manifest entry, topology exception,
installed first-include check and independent consumer cover this boundary.

The nested `core/core.hpp`, `actions/actions.hpp`, `actions/registry.hpp`,
`ui/ui.hpp`, and `runtime/runtime.hpp` paths remain forwarding compatibility
headers. Removal requires a declared compatibility-breaking release and migration
note. All old component paths remain supported.

The manifest names primary-type headers explicitly. Other leaves, collections
and umbrellas use snake_case, except three already installed commerce groups
(`PaymentTypes.hpp`, `PaymentRecords.hpp`, `PaymentServices.hpp`). Retain
these paths until a versioned migration, not as precedent. PaymentPolicy,
PaymentProvider and PaymentTransaction keep their main type and supporting
contracts together. The checker verifies this declared responsibility, not
C++ semantics. It checks transitive protocol and adapter exclusions, and
requires explicit review of non-project includes in installed headers.

`cmake/CheckHeaderTopology.cmake` checks the declared domain DAG, include spelling,
owning-umbrella implementation entry, public manifest, and missing local headers.
Source-only MDBX headers are explicitly classified outside the installed public
manifest and audited with their implementation. Their implementation starts
with its local standalone header. There is no file-level audit bypass.
The audit resolves quoted local paths, recognizes spaced directives, verifies
domain edges and local include cycles, and rejects installed dependencies on
uninstalled headers. Positive/negative fixtures exercise these decisions.

The following historical snapshots explain the original migration; references
to absent umbrellas or recursive installation below describe those snapshots,
not the implemented state above. The current reconciliation dependency set is
`core`, `storage`, and `sessions`; commerce uses the root core/storage umbrellas.

### Hybrid boundary

Domain umbrellas are convenience entry points, not mandatory includes for
every consumer. All currently installed component headers remain standalone.
Optional modules have their own documented entry points and CMake targets;
their headers and targets are installed only when the module's package boundary
supports that configuration. No core umbrella may include an optional module,
backend, payment-provider SDK, GUI, or transport merely for completeness.
Provider-neutral commerce remains separate from future provider adapters.

Normal domain implementation units include their owning umbrella first after
that domain migrates. An independently usable component or optional adapter may
instead include its own self-contained header first. This does not authorize
private leaves as cross-domain entry points. Record optional/standalone boundaries
in this inventory and their header Doxygen; verify each promised first-include
and installed-consumer path. The hybrid profile introduces no dynamic plugin ABI
or module loader.

The base-domain inventory below is measured against the immutable PR #19 merge
`6a0814c8107a14d60cafcbdf44f1711eec446b2c`. The commerce addendum is measured
against the restacked PR #17 source snapshot `574c448` (the same commerce
source that was reviewed at `fb5754d1a081ad8a4bc184a4bd26043137126c39`). The
Actions implementation addendum is measured against source snapshot
`5dca4977adcbe82d1d897f95fae793c058c9322c`; this snapshot includes the
standalone validation and registration publication-order correctives. These
snapshots are explicit so the audit does not silently change with a future
`main`.

## Audit of the current tree

The PR #19 base snapshot predates the umbrella migration. The existing nested
`<imtg>/<domain>/...` paths are installed and therefore are current public
paths. No path is removed by this documentation change.

| Domain | Current umbrella | Current public component headers | Direct domain dependencies |
| --- | --- | --- | --- |
| `core` | `imtg/core/core.hpp` | `clock.hpp`, `identifiers.hpp`, `result.hpp` | none |
| `actions` | `imtg/actions/actions.hpp` | `registry.hpp`, `token.hpp` | `core` |
| `storage` | none | `delivery.hpp`, `storage.hpp`, `time_encoding.hpp` | `core` |
| `sessions` | none | `fsm.hpp`, `session.hpp`, `render_intents.hpp` | `core`, `storage` |
| `reconciliation` | none | `outbox.hpp` | `core`, `sessions` |
| `ui` | `imtg/ui/ui.hpp` | `tree.hpp` | `core`, `actions` |
| `runtime` | `imtg/runtime/runtime.hpp` | `reference_runtime.hpp` | `core`, `actions`, `ui` |

The current graph, where an arrow means “depends on”, is:

```text
actions ───────▶ core
storage ───────▶ core
sessions ──────▶ storage ─────▶ core
reconciliation ▶ sessions
ui ────────────▶ actions
runtime ───────▶ ui ───────────▶ actions ─────▶ core
```

`reconciliation` also uses core directly. `sessions/render_intents.hpp` uses
the session contract within the same domain; this is not a cross-domain cycle.
The observed cross-domain graph is acyclic, but its public entry points are
inconsistent and several domains have no umbrella at all.

The current CMake install recursively installs every `.hpp`, `.tpp`, and
`.ipp` below `src/imtg`. Consequently, every current header is effectively a
public installed header; there is no private-header install boundary today.
`tests/public_headers` compiles each installed header first, which catches
missing direct includes but does not yet verify umbrella ordering or the
absence of private headers from the package.

There are therefore no classified private header leaves in the current tree:
the `.cpp` files are implementation units, while every `.hpp` is installed.
Future implementation PRs must classify a leaf as public standalone or private
before changing the explicit install manifest.

### Commerce addendum

At the commerce snapshot, the optional domain has the following public
surface:

| Domain | Current umbrella | Current public component headers | Direct domain dependencies |
| --- | --- | --- | --- |
| `commerce` | `imtg/commerce.hpp` (optional) | `PaymentTypes.hpp`, `PaymentPolicy.hpp`, `PaymentRecords.hpp`, `PaymentTransaction.hpp`, `PaymentProvider.hpp`, `PaymentServices.hpp` | `core`, `storage` |

The six component headers are ordered by the umbrella as value types, policy,
records, transaction, provider, and services. `payments.cpp` is an
implementation unit and is not installed. The concrete include edges are:

```text
commerce/PaymentTypes.hpp       -> core component headers
commerce/PaymentTransaction.hpp -> storage/storage.hpp
```

Until `core.hpp` and `storage.hpp` exist, these direct includes of the
standalone lower-level headers are an explicitly allowed transitional
dependency. A later core/storage migration must replace them with the root
entry points and re-run the commerce boundary tests.

The commerce install boundary is configuration-dependent: a core-only install
excludes `imtg/commerce.hpp` and `imtg/commerce/`; a commerce-enabled install
adds the umbrella and the six documented component headers. The removed
`imtg/commerce/payments.hpp` is not a compatibility API.

### Actions implementation addendum

The Actions migration now provides the root umbrella `imtg/actions.hpp` and
these standalone public contracts:

| Header | Ownership |
| --- | --- |
| `imtg/actions/ActionCommand.hpp` | command value emitted by handlers |
| `imtg/actions/ActionContext.hpp` | invocation-scoped dispatch capability |
| `imtg/actions/PayloadCodec.hpp` | typed payload encode/decode contract |
| `imtg/actions/ActionHandle.hpp` | generation-bound typed capability |
| `imtg/actions/ActionRegistry.hpp` | registration, validation, token creation, invocation |
| `imtg/actions/token.hpp` | external token identities and codecs |

The split is by responsibility rather than by every DTO. Registration,
generation fencing, stale-handle behavior, callback lifetime, route validation,
and synchronization are unchanged. `ActionRegistry.cpp` is beside its owning
header. The root umbrella still includes the existing
`<imtg/core/core.hpp>` transitional lower-level umbrella because
`<imtg/core.hpp>` does not exist yet.

The installed nested paths `imtg/actions/actions.hpp` and
`imtg/actions/registry.hpp` remain thin compatibility shims for consumers of
the current package. They are not additional API surfaces; removal requires a
declared compatibility-breaking release and migration note, so the shims are
not an indefinite parallel implementation.

## Target topology

The target entry points are root-level umbrellas:

```text
src/imtg/
├── core.hpp
├── actions.hpp
├── storage.hpp
├── sessions.hpp
├── reconciliation.hpp
├── ui.hpp
├── runtime.hpp
├── telegram.hpp       # optional transport-neutral gateway
├── telegram_transport.hpp # optional bounded Bot API transport
├── core/             # owned leaves and .cpp files
├── actions/
├── storage/
├── sessions/
├── reconciliation/
├── ui/
├── runtime/
├── telegram/
└── telegram_transport/
```

The intended topological order is:

```text
core
  ├── actions
  │     └── ui
  │           └── runtime
  └── storage
        └── sessions
              └── reconciliation
telegram ────────┘ (optional; depends on core and runtime)
telegram_transport → telegram/data + runtime (poller only; optional)
moderation → core, storage, telegram/data (optional)
```

This is a partial order, not a requirement that all domains be merged into one
header. A target umbrella may include only the lower-level umbrellas and its
own declared public components. The proposed include sets are:

| Target umbrella | Lower-level umbrella includes | Own component includes |
| --- | --- | --- |
| `core.hpp` | none | `core/clock.hpp`, `core/identifiers.hpp`, `core/result.hpp` |
| `actions.hpp` | `<imtg/core.hpp>` | `actions/token.hpp`, `ActionCommand.hpp`, `ActionContext.hpp`, `PayloadCodec.hpp`, `ActionHandle.hpp`, `ActionRegistry.hpp` under `actions/` |
| `storage.hpp` | `<imtg/core.hpp>` | `storage/delivery.hpp`, `storage/time_encoding.hpp`, `storage/storage.hpp` |
| `sessions.hpp` | `<imtg/core.hpp>`, `<imtg/storage.hpp>` | `sessions/fsm.hpp`, `sessions/session.hpp`, `sessions/render_intents.hpp` |
| `reconciliation.hpp` | `<imtg/core.hpp>`, `<imtg/storage.hpp>`, `<imtg/sessions.hpp>` | `reconciliation/outbox.hpp` |
| `ui.hpp` | `<imtg/core.hpp>`, `<imtg/actions.hpp>` | `ui/tree.hpp` |
| `runtime.hpp` | `<imtg/core.hpp>`, `<imtg/actions.hpp>`, `<imtg/ui.hpp>` | `runtime/reference_runtime.hpp` |
| `commerce.hpp` (optional) | `<imtg/core.hpp>`, `<imtg/storage.hpp>` after those umbrellas land | `commerce/PaymentTypes.hpp`, `PaymentPolicy.hpp`, `PaymentRecords.hpp`, `PaymentTransaction.hpp`, `PaymentProvider.hpp`, `PaymentServices.hpp` |
| `telegram.hpp` (optional) | `<imtg/core.hpp>`, `<imtg/runtime.hpp>` | `telegram/data.hpp` (types, requests), `telegram/UpdateRouter.hpp` |
| `telegram_transport.hpp` (optional) | `<imtg/telegram/data.hpp>`, `<imtg/runtime.hpp>` for polling | `telegram_transport/TelegramBotApi.hpp`, `LongPoller.hpp` |

The exact component order is part of each implementation PR and must be stable,
acyclic, and tested. A component that is intentionally standalone may include
the lower-level public headers it needs directly; it must not rely on an
unrelated consumer having included an umbrella first.

## Public entry points and migration

The intended mapping is:

| Current installed path | Target entry point | Migration note |
| --- | --- | --- |
| `imtg/core/core.hpp` | `imtg/core.hpp` | relocate umbrella after dependency audit |
| `imtg/actions/actions.hpp` | `imtg/actions.hpp` | root umbrella implemented; nested path is a compatibility shim |
| no domain umbrella | `imtg/storage.hpp` | add only if storage remains a meaningful public boundary |
| no domain umbrella | `imtg/sessions.hpp` | add after session/render-intent ownership is confirmed |
| no domain umbrella | `imtg/reconciliation.hpp` | add after outbox boundary is confirmed |
| `imtg/ui/ui.hpp` | `imtg/ui.hpp` | relocate umbrella |
| `imtg/runtime/runtime.hpp` | `imtg/runtime.hpp` | relocate umbrella |
| `imtg/commerce.hpp` (optional) | `imtg/commerce.hpp` | already at the target root; keep excluded from core-only installs |
| `imtg/telegram.hpp` (optional) | `imtg/telegram.hpp` | typed gateway boundary; installed only with `IMTG_BUILD_TELEGRAM=ON` |

Component leaf paths such as `imtg/core/identifiers.hpp` and
`imtg/sessions/session.hpp` remain the owning public paths in the target model;
the migration changes domain entry points, not the location of a leaf unless a
separate ownership review explicitly says otherwise.

The old nested paths remain available until an implementation PR makes an
explicit compatibility decision. That PR must identify which paths were
promised to consumers, choose a versioned removal or a time-bounded forwarding
shim, update the installed-header tests, and document the migration. Forwarding
headers are not an indefinite second API.

The actions registry is intentionally not split by this audit. `registry.hpp`
currently contains several related public contracts; any split into
`ActionRegistry.hpp`, `ActionContext.hpp`, or codec/handle headers requires a
separate dependency and API review that preserves lifetime, generation fencing,
stale-handle, route-validation, and synchronization semantics.

The optional `commerce` domain has already adopted its root umbrella in the
payment-contract change. It is not part of the Actions/core migration, and its
transitional lower-level includes remain explicitly documented above until the
corresponding core/storage umbrellas land.

## Verification contract

Each structural implementation PR must update the install manifest and prove:

- every documented umbrella compiles as the first include in a clean
  translation unit;
- every documented standalone public header does the same;
- examples use explicit primary type names (`guardian-bot/Application`),
  with collective header and implementation stems in snake_case, audited
  separately from the installed inventory;
- deterministic include ordering does not create a cycle or upward dependency;
- installed packages contain no private leaves;
- compatibility paths, if retained, are covered by an explicit migration test;
- core-only and optional-domain configurations preserve their dependency
  boundaries.

The original audit was documentation-only. The implemented entry-point addendum
above is verified by topology CTest, standalone installed-header builds,
independent consumers, core-only/commerce builds, and Doxygen. Report the actual
results per reviewed HEAD; this guide alone is not evidence of a passing CI run.
