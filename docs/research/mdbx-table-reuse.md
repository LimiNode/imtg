# D2: using the existing MDBX tables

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
