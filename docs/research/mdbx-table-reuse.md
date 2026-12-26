# D2: using the existing MDBX tables

## Revised provider qualification

The experimental gitlink is `b0c5aa0baab5291cef8fbe67cc7e47f93b316033`.
The pinned native provider is unchanged (`5315e9905b525a0a183b76fc787317c51076f944`).
The following inventory distinguishes this snapshot from the original D2 below.

| API (under `include/mdbx_containers`) | Scope and constraint |
| --- | --- |
| `common/Connection.ipp`: inspect_environment, inspect_table | Inspect catalog, flags, effective limits and geometry in a local transaction. Flag equality alone is not comparator evidence. |
| `detail/KeyValueAccess.ipp`: create_only, open_existing | Seed IMS1 in a single setup writer; attach committed tables with a separate reader. Strict-first bindings need no ordinary constructor or sync capture. |
| Same: with_bytes, store_bytes | The encoded string key is already available. Prefer physical access to find_bounded (owning decode) or with_value_view (typed serialization); do not retain mapped bytes. |
| Same: scan_prefix, scan_from; `detail/bounded_read.hpp` | Share a physical budget within the operation; exclusive suffix seeks need an explicit namespace check. LimitExceeded is not EOF. |
| `guides/table-api-guide.md`, sharing a committed table | Concurrent strict string access is qualified for the above byte operations, not general erase. Use separate thread-bound guards. Retire wrappers before disconnect. |

This follows the single-environment ownership in
[agent-memory-cpp](https://github.com/LimiNode/agent-memory-cpp/tree/1682c0be6d183244401bb4eb4c32e19796cb8b0d/src/agent_memory/infrastructure/mdbx):
its content store and importer share a context, and its registry routes
placements. imtg already has an owner in the backend; repositories borrow
its transactions. No workspace registry, second connection or new context API
is needed here.

## Historical D2 at 1694fbf (superseded provider)

Baseline: `src/imtg/storage/mdbx_storage.cpp` at
`14db35ab78f936de97519841d1586bd26afd1722`. Dependency paths below are
under `external/mdbx-containers/include/mdbx_containers` at
`4ab32b5eab3cdfce95d1a6c0f05f566019793ec4`. No dependency change.

| Baseline line(s) | Old operation | Pinned API and limit | Decision and check |
| --- | --- | --- | --- |
| 364 | DBI open/create | `detail/BaseTable.hpp:44` starts its own transaction | Preopen six tables without CREATE. Only bootstrap can create, in one transaction. Reject orphan tables, missing schema, and unprefixed draft. |
| 372, 375, 777 | schema, legacy and data get | `KeyValueTable.hpp:1145`, find returns owning bytes | Explicit transaction; compare IMS1 and prefixed IMR1, embedded NUL, missing key and malformed tombstone. |
| 389 | initial schema put | No existing-transaction constructor for a table that has yet to be published | Bootstrap only: create schema with NOOVERWRITE together with all DBIs. Reopen read-only without schema writes. |
| 793 | data put | `KeyValueTable.hpp:1052`, insert_or_assign is not CAS | Check revisions in the single writer; verify staged visibility, generation, rollback and reopen. |
| 802 | virgin undo delete | `KeyValueTable.hpp:1357`, erase reports absence | Require success. Restore prior tombstones with their original generation instead of deleting. |
| 489–492, 500, 504, 522 | cursor open, close, SET_RANGE and NEXT | `KeyValueTable.hpp:398`, for_each_range includes endpoints | Exclude exact continuation and upper boundary, stop on the visible limit. Check binary suffixes, prefix isolation and sparse pages. |
| 544–545, 565–675, 770, 836–837 | pending value and dependency maps | Native snapshot and exclusive writer; no deferred optimistic publication | Keep original visibility and generation only per changed physical key. Verify repeated create/erase, stale watches, snapshot isolation and multi-table rollback. |

The remaining native facilities outside bootstrap are diagnostic text and the
environment-specific maximum key size. See [ADR 0006](../adr/0006-m2d-mdbx-storage-adapter.md)
for lifetime, fencing and ownership. No implicit transactions during intake.
VersionedKeyValueTable and SyncEngine would change the record contract.

## Offline evidence

The table-bytes fixture ran against the old implementation first. Two local
process sequences also exercised actual files in both directions: old create,
new update, old read and the reverse. Both preserved the same schema, binary
key and value, revision advance and cross-table deletion. These are orderly
reopens, not process-kill or power-loss evidence.

With 256 tombstones before one live entry, the measured table traversal saw
257 physical records to return one visible item. A visible-page limit is not
a physical-work bound. The corruption fixture rejects a malformed tombstone
and rolls back a previously staged outbox write. A separate local build with
`MDBXC_TEST_INJECT_TRANSACTION_COMMIT_FAILURE` checks that an injected native
commit failure remains Unknown; its test seam aborts, and is not a simulation
of lost acknowledgement after a real durable commit.

Run `imtg_mdbx_storage_tests --measure` in a Release build. To compare, compile
the same measurement loop against the baseline. This is a local Windows
MinGW comparison, not a performance threshold. Each of six transactions
creates, rewrites, watches and reads 256 keys with 8 KiB payloads, then rolls
back outside the timed interval. Excluding the first pass:

| Adapter | Median of five (microseconds) | C++ allocation calls/pass | Requested bytes/pass |
| --- | ---: | ---: | ---: |
| Baseline | 4152 | 2560 | 16853504 |
| Table adapter | 2187 | 2816 | 10566912 |

The new adapter made more calls, despite fewer requested bytes. The counter
covers the test thread's replaceable allocation functions, not native MDBX
pages, peak RSS or disk use. The old map retained 2 MiB of staged payloads
plus keys and watch metadata for this loop. The new map retains keys and
original state only. The wrapper still materializes values on reads. Timing
depends on allocator, compiler and machine load.
