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
| Same: scan_prefix; `KeyValueTable.hpp`: for_each_range_view; `detail/bounded_read.hpp` | One physical budget per transaction. Bound a continuation at the next namespace before row admission. LimitExceeded is not EOF. |
| `guides/table-api-guide.md`, sharing a committed table | Concurrent strict string access is qualified for byte operations, not range_view or general erase. Use separate thread-bound guards. Retire wrappers before disconnect. |

This follows the single-environment ownership in
[agent-memory-cpp](https://github.com/LimiNode/agent-memory-cpp/tree/1682c0be6d183244401bb4eb4c32e19796cb8b0d/src/agent_memory/infrastructure/mdbx):
its content store and importer share a context, and its registry routes
placements. imtg already has an owner in the backend; repositories borrow
its transactions. No workspace registry, second connection or new context API
is needed here.

## Revised D2 qualification

Removed direct DBI opens, gets, puts, deletes and cursor management.
Native calls remaining in production: error strings and read-only pre-open
geometry inspection (see [ADR 0006](../adr/0006-m2d-mdbx-storage-adapter.md)).
The latter is necessary before a sole writable open; Connection inspection
is authoritative once opened. No new upstream API or SyncEngine is required.

The lifecycle executable uses the repository chain from the persistence test
without its deliberate reopen boundaries, then grouped writes, 10,000 reads
and four pinned snapshots with a concurrent writer. Setup checkpoints count
one connection, one bootstrap, six creates, six attachments and one schema
validation. An intentional second open invalidates the single-owner assertion.
The separate process test requires one creator, two usable clients, and
distinct exit codes before and after a paired commit.

### Continuation qualification (R57-03)

At `f5404a53`, an exclusive seek after the final outbox effect charged the
first dispatch target in the same DBI and failed a 36-byte scan instead
of reporting end. The storage test now requires that this check leave
enough bytes for both effects but consume one of three probes. It also
covers NUL extensions, a missing cursor key and the native maximum.

On the experimental pin the first range in a new transaction can assert
`DBI_VALID` in libmdbx Debug: `db_bounded_range` compares its two bounds
before opening the cursor. Reproduce with `test_table_bytes`, making the
continuation the first access to the table. Use `count(txn)` to load table
metadata in the same guard, without a row read or implicit transaction.
Recheck on the release: retire this metadata call when the provider handles
first-use ranges itself. A prefix-bounded exclusive seek would also avoid
the synthetic lower bound. Neither requires a second cursor implementation.

### Geometry qualification (R57-04)

The two-process fixture starts both creators with the same explicit 64 MiB
ceiling and 4 MiB step. Each observes the empty catalog; only one publishes
the schema. With one connection still open and both writers finished, the
other process tries a 32 MiB ceiling. Expect a schema error, no additional
connection, unchanged file length, and a separate read-only process able
to read both records with all six sizing parameters intact.

The lifecycle fixture also grows a 32 KiB-page store, observes it read-only
first and checks rejection, implicit and explicit writable reopen, file
length and payload. This qualifies the [coordinated startup model](../adr/0006-m2d-mdbx-storage-adapter.md),
not arbitrary concurrent changes. If uncoordinated creation or resizing is
needed, the provider should support preserving existing geometry at open
without first applying creation hints to an existing file. Another pre-open
check would not make those operations atomic.

### Windows comparison

Seven interleaved runs per variant, MinGW GCC 16.1 x64, C++17 -O3, durable
commits, same native library, 4 KiB values. Medians, not CI thresholds.
A = main 14db35a, B = 1694fbf, C = 9931260. Each run used a new file.
Startup probes mark boundaries in otherwise identical copies of the adapters.

| Measurement | A | B | C |
|---|---:|---:|---:|
| Fresh open through readiness, ms | 12.27 | 13.29 | 12.77 |
| Connection phase including configuration, ms | 10.68 | 11.62 | 11.50 |
| Schema setup, ms | combined | 1.48 | 1.31 |
| Attach, microseconds | 150 | 60 | 43 |
| Validation, microseconds | 1364 incl. seed and commit | 53 | 9 |
| Reopen through readiness, ms | 11.80 | 10.51 | 12.76 |
| Read, microseconds/op (10,000) | 2.55 | 2.70 | 2.50 |
| Write, microseconds/op (500) | 451 | 453 | 455 |
| Two-table write, microseconds/op (500) | 507 | 497 | 500 |
| Four readers + one writer, total ms | 128 | 133 | 132 |
| Read allocations / requested bytes per op | 10 / 8546 | 9 / 4409 | 6 / 4417 |
| Write allocations / requested bytes per op | 15 / 12908 | 12 / 8649 | 7 / 4518 |
| Group allocations / requested bytes per op | 24 / 25526 | 18 / 17056 | 10 / 8748 |

Mixed runs combine 10,000 reads and 250 two-table commits. Counts cover
replaceable non-aligned C++ new, not native allocations. The original combines
schema creation and validation. B includes the failed first attach in setup;
only C has a strict binding phase. Medians need not sum. Lower allocation
counts do not establish a general wall-time improvement.

At fresh open the automatic profile mapped 352 GiB here. The process used
about 707 MiB private commit but only 7.3 MiB working set with a 1 MiB file.
Separate fresh 64 and 512 MiB maps yielded about 1.6 and 2.6 MiB private
commit. With both, a 20 MiB write grew the file to 32 MiB; reopening kept
that size. System commit includes other processes; virtual extent, private
commit, resident pages and file length are not interchangeable. The large
map is not a storage format requirement. Choose a ceiling per deployment.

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
