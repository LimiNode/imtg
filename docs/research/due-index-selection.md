# Where to use a due index: historical feasibility study

**Scope:** the [#60 experiment](https://github.com/LimiNode/imtg/pull/60) at
`6b7a92d5c9491558f1166ff4ee2ba398e5a84f37`. This archive preserves its inventory and
400 phase measurements. The candidate design below describes that experiment,
not the current storage contract. Source links point to the revisions studied.
The [separate outbox qualification](https://github.com/LimiNode/imtg/blob/86b6a1168e3f7152b25cc24ba5ee8bcb14ec15ec/docs/research/outbox-due-qualification.md)
uses different fixtures, counters and code. Do not combine the two datasets.

**Research, not a schema decision.** Baseline [#55 at 1457c9e8](https://github.com/LimiNode/imtg/tree/1457c9e82404e6b05c0c195fac8e0b46b0386f6b),
tree `2a50c1a1e6b23034773283a52965d4f63f51d0ae`, on #54 `12a48bf6` and
#57 `b2c186f5`. No production format, pin, scheduler or readiness claim
changes here. Keep the existing six DBIs and IMR1/IMS1 in D2.

Prioritize secondary indexes for **generic effect and render-intent claims**,
not for every scan. A cap on one transaction bounds interference with other
writers. It does not bound the number of transactions before the first hit.
Keep offline admission as a scan. Bound Guardian retention by its application
key range; only consider separate expiry indexes if measured maintenance lag
justifies them.

## Inventory

Search the baseline in `src`, `examples` and `tests` for
`\bscan(_page)?\s*\(` in C++ sources and headers. Four domain call sites:

| Caller | Selection and lifecycle | Cost and action |
| --- | --- | --- |
| [Outbox claims](https://github.com/LimiNode/imtg/blob/1457c9e82404e6b05c0c195fac8e0b46b0386f6b/src/imtg/reconciliation/outbox.cpp#L659) | `outbox_effects`, ID order. Decode OE2, verify identity, evaluate due time and lease, inspect target and write eligible transitions. | Can decode every effect before finding work. Index possible claims **and** admission recovery. |
| [Render claims](https://github.com/LimiNode/imtg/blob/1457c9e82404e6b05c0c195fac8e0b46b0386f6b/src/imtg/sessions/render_intents.cpp#L401) | `render_intents`, ID order. Each visible ID triggers a base read, a second via `load`, generation lookup and side-state lookup before filtering. | Four point probes per valid base even when not due. Index by effective deadline. Keep the generation and base watches. |
| [Legacy admission](https://github.com/LimiNode/imtg/blob/1457c9e82404e6b05c0c195fac8e0b46b0386f6b/src/imtg/sessions/render_intents.cpp#L364) | Offline M2b migration only. Complete pages via strict `scan`; reload each base and ensure its generation. At the examination cap, probe one more row. | A complete pass plus point work. On overflow, corruption or physical stop, roll back **all** marker writes. No steady-state worker or per-poll rebuild. |
| [Guardian retention](https://github.com/LimiNode/imtg/blob/1457c9e82404e6b05c0c195fac8e0b46b0386f6b/src/imtg/moderation/detail/Database.cpp#L735) | [Maintenance](https://github.com/LimiNode/imtg/blob/1457c9e82404e6b05c0c195fac8e0b46b0386f6b/src/imtg/moderation/delivery.cpp#L465) scans scoped challenge, window and trust prefixes in `event_journal`. At most eight visible rows per kind per turn, possibly fewer. | Repeated passes cost the scoped history, including tombstones. Persist progress and rotate kinds. Fix the upper bound separately, not by indexing the whole journal. |

Both generic claim APIs are library paths exercised by tests, not the
Guardian polling loop. Guardian uses its [own headless records](https://github.com/LimiNode/imtg/blob/1457c9e82404e6b05c0c195fac8e0b46b0386f6b/docs/adr/0016-guardian-domain-outbox.md)
in `outbox`, an active set and auxiliary slots; its journal reader uses
sequence-keyed point reads. Known IDs, policies, sessions and revisions do
not require discovery. No other domain call on this tree filters an
application prefix after scanning a shared logical namespace.

The remaining matches are the [transaction interface and fallback](https://github.com/LimiNode/imtg/blob/1457c9e82404e6b05c0c195fac8e0b46b0386f6b/src/imtg/storage/storage.hpp#L132),
[reference scan](https://github.com/LimiNode/imtg/blob/1457c9e82404e6b05c0c195fac8e0b46b0386f6b/src/imtg/storage/storage.cpp#L106), [MDBX scan and delegation](https://github.com/LimiNode/imtg/blob/1457c9e82404e6b05c0c195fac8e0b46b0386f6b/src/imtg/storage/mdbx_storage.cpp#L631),
header comments, conformance and failure fixtures (`storage_tests.cpp`,
`mdbx_storage_tests.cpp`, `mdbx_lifecycle_tests.cpp`,
`mdbx_repository_workload.hpp`, `outbox_delivery_tests.cpp`). They do not
represent additional workers.

For a DBI of N rows, P pages, K visited physical keys, V visible records and
Q point probes, budget for roughly P tree seeks + K cursor steps + Q point
lookups, plus bytes copied and decoded. One contiguous MDBX page is roughly
O(log N + K); a pass is not a single seek. Point reads typically cost
O(log N) each. Hidden generations consume physical work even with V = 0.
The reference backend first clones its O(N) snapshot. It merges two ordered
ranges and looks up visibility again for each key (logarithmic in snapshot
and pending writes); its timings are not a model for MDBX.

Both claim repositories default to 64 visible rows/page and 1,024 examined
rows/call; the requested claim limit is a separate bound. Storage pages
allow up to 4,096 visible rows. MDBX defaults to 16,384 physical rows,
128 MiB and 32,768 probes **across the whole transaction**, with separate
point budgets. Resume after an explicitly reported hidden key only if the
entire visible page was consumed. Otherwise use the last consumed key. No
progress is an error, not EOF. A new transaction takes a new snapshot.

## Application boundary

The D2 namespace fix excludes the next physical key prefix. That does not
exclude the next *application* key. On unmodified #55, with an empty
`GM1:91:-77:challenge:` interval and a 128-byte value limit, a 256-byte
value at the legal adjacent key `GM1:91:-77:challenge;` caused
`maintain()` to fail with `MDBX physical scan limit exceeded`. A bare
successor is **not** safe as an inclusive upper bound here.

[Separate corrective #59](https://github.com/LimiNode/imtg/pull/59) passes
the application ceiling to the provider before admission. It also checks
resume, true in-range refusal and actual tombstones after reopen. Creating
and erasing a fresh row in one transaction is a net no-op. Use two commits
when testing hidden-row progress. Neither change is part of the benchmark.

## What was measured

[Standalone CMake project](https://github.com/LimiNode/imtg/blob/6b7a92d5c9491558f1166ff4ee2ba398e5a84f37/tests/due_index/CMakeLists.txt), Windows
11 Pro x64, Xeon E5-2696 v4, MinGW GCC 16.1, Ninja 1.13.2, CMake 4.3.3,
C++17 Release. Direct `mdbx-containers` development snapshot
`b0c5aa0baab5291cef8fbe67cc7e47f93b316033`, libmdbx 0.13.12
`5315e9905b525a0a183b76fc787317c51076f944`. No overlay in the timing run.

The [driver](https://github.com/LimiNode/imtg/blob/6b7a92d5c9491558f1166ff4ee2ba398e5a84f37/tests/due_index/main.cpp) creates fresh disposable files,
one long-lived connection per open, durable sync, 16 KiB pages and an 8 GiB
mapping ceiling. The instrumented translation units exist only in the
experimental build. Both arms attach eight tables at startup; the ID-scan
arm leaves the two additional tables empty. Only the indexed arm writes
them. No production target links this code. Never use a real database.

- Four repetitions per pair, alternating which arm goes first. IDs use
  distinct fixed-width decimal chat numbers and are checked to be strictly
  increasing. Exactly ten are eligible at the same instant, at the end of
  ID order (also at the beginning for the 100k control). Other rows alternate
  between one hour in the future and terminal. No tombstones in timed runs.
- Synthetic, encoded OE2 rows use a 128-byte payload, retryable or failed
  state and no applied target. No HTTP, rendering or external ACK. Render
  fixtures use repository append, one generation per conversation and a
  real encoded Pending or Completed side row. The load phase constructs a
  snapshot of history, not the transitions that created it.
- Read-only discovery uses the same page and examination bounds with
  domain-specific inspection of this fixture. The write phases call the
  actual claim methods, first with rollback then commit. Both methods
  must return exactly the expected IDs, token 2, revision 2 and a 30 s
  lease. Index selection supplies a single bounded page of canonical rows
  by point lookup, after leaving the provider visitor. The time fence
  precedes admission. No ID cursor is repurposed as a due cursor.
- The test updates old/new index keys in the same writer as each domain
  change. It reopens after seeding, rollback and commit, checking both
  the old and new index locations and authoritative records. The last
  phase renews ten known leases in each of 50 commits, testing pure
  maintenance cost and cardinality without discovery.
- `cursor_*` and `point_*` are provider ReadBudget usage. Probes include
  misses and end checks; bytes are admitted physical keys plus values,
  including IMR1 where present, **not** disk traffic. Point totals include
  watches and write-side reads. Metadata calls and internal B-tree work
  inside puts/deletes are not read probes. `domain_decodes` counts stored
  effects, or intent + generation + side-state, not IMR1 checks, index
  parsing or validation of a just-encoded write. `index_bytes` counts
  inserted key + value and erased key input, not space amplification.
- Durations use steady-clock nanoseconds. `total_ns` sums transaction
  durations (begin through commit or rollback); median, nearest-rank p95
  and max are per transaction within each run. `wall_ns` also includes
  loop overhead. `first_ns` runs from phase start through the first
  positive inspection or staged claim, **not** publication or delivery.
  Times include instrumentation; no forced eviction, cold-disk or
  contention claim. Each miss-only writer still takes the single-writer slot.

## Observations

[Raw samples](due-index-samples.csv): 400 phase rows = two domains × five
size/placement cases × four repetitions × two methods × five phases.
Each cell below is **ID scan / index**, milliseconds, median of four runs
(mean of the middle two). Read and claim are whole-phase wall times,
not per-call latency. The last column is the median of each run's p95
writer duration; for a single transaction it is that one duration.

| Domain | Rows, ready position | Read pass | First claim | Claim + commit pass | Per-writer p95 |
| --- | --- | ---: | ---: | ---: | ---: |
| outbox | 1,000 tail | 5.044 / 0.151 | 5.380 / 0.150 | 7.355 / 2.985 | 7.352 / 2.979 |
| outbox | 10,000 tail | 48.898 / 0.156 | 54.165 / 0.110 | 55.773 / 2.811 | 5.940 / 2.807 |
| outbox | 100,000 tail | 500.458 / 0.183 | 555.061 / 0.082 | 557.242 / 2.929 | 6.150 / 2.925 |
| outbox | 1,000,000 tail | 5148.258 / 0.184 | 5628.492 / 0.121 | 5630.253 / 2.783 | 5.963 / 2.779 |
| outbox | 100,000 front | 0.178 / 0.148 | 0.150 / 0.117 | 2.069 / 2.807 | 2.064 / 2.800 |
| render | 1,000 tail | 4.686 / 0.172 | 4.984 / 0.107 | 7.327 / 2.698 | 7.324 / 2.695 |
| render | 10,000 tail | 48.615 / 0.135 | 50.189 / 0.080 | 51.809 / 2.217 | 5.491 / 2.211 |
| render | 100,000 tail | 500.229 / 0.187 | 514.432 / 0.080 | 517.980 / 2.069 | 5.571 / 2.064 |
| render | 1,000,000 tail | 5169.087 / 0.173 | 5299.263 / 0.099 | 5300.900 / 2.524 | 5.740 / 2.521 |
| render | 100,000 front | 0.225 / 0.165 | 0.070 / 0.076 | 1.495 / 1.925 | 1.483 / 1.920 |

Tail passes used 1, 10, 98 and 977 transactions respectively, versus one
for this ten-hit indexed workload. At one million, the bounded writer
still held the slot for only a few milliseconds per transaction; **977
separate acquisitions** made discovery expensive. Exact commit-phase
counts, including point reads used by the writes:

| Domain, method | Cursor probes / admitted | Point probes / admitted | Total admitted bytes | Domain decodes |
| --- | ---: | ---: | ---: | ---: |
| Outbox, ID | 1,000,000 / 1,000,000 | 50 / 10 | 780,007,800 | 1,000,000 |
| Outbox, due | 11 / 10 | 60 / 20 | 17,960 | 10 |
| Render, ID | 1,000,000 / 1,000,000 | 4,000,020 / 4,000,020 | 381,001,580 | 3,000,000 |
| Render, due | 11 / 10 | 70 / 70 | 5,830 | 30 |

The million-row scan fills its last page exactly. The other tail sizes
spend one end probe; the index always spends a probe past ten entries.
The front control fetches 64 by ID but examines just ten. Both arms then
need just one writer and **the indexed commit is slower**. This is a
sparse-discovery result, not a universal throughput multiplier.

Each claim adds one physical index erase and one put, in addition to
one canonical write. At one million rows the initial index has 500,005
entries. Median seeding time rose from 31.44 to 35.42 s for effects and
23.62 to 25.63 s for intents. For 500 known-ID renewals in 50 transactions,
the median sum of writer durations rose from 75.71 to 126.41 ms (effects)
and 58.82 to 95.90 ms (intents). Those renewals add 500 erases and 500
puts, 232,000 and 40,000 key/value input bytes respectively. No growth
in index cardinality was observed. This trade-off warrants a due-index
stage for sparse queues, not a blanket index on every expiring record.

## Candidate design for a separate migration review

The [ADR 0005 ordering](https://github.com/LimiNode/imtg/blob/1457c9e82404e6b05c0c195fac8e0b46b0386f6b/docs/adr/0005-m2c-render-intent-reconciliation.md)
needs a versioned **effective** deadline for lease recovery. Propose
`(sortable_ms, stable_id)` in two derived, bytewise DBIs, with an observed
row revision as a hint. Convert the stored signed, upward-rounded
millisecond value to 64 bits, flip the sign bit and write big endian.
Append the complete canonical ID. Check native key limits including the
extra eight bytes **before** accepting a schema or mutation; do not silently
truncate, hash away equality or omit an oversized legacy key. The trial's
inclusive `time || FF` fence depends on the known ASCII first ID byte.

| Authoritative state | One derived deadline, or none |
| --- | --- |
| Newly admitted render base without a side row | Immediately eligible after marker admission; specify a stable immediate sentinel in the migration, not the current scan time |
| Pending render, Pending or RetryableFailure effect | Stored next eligibility |
| Claimed render or ClaimedBeforeDispatch effect | Later of next eligibility and lease end |
| DispatchAdmitted | Lease end for **quarantine**, even if next eligibility is later. Preserve target ownership. |
| UnknownOutcome, terminal effect, Planned, Completed or Superseded render | None. Only explicit allowed resolution/retry may reintroduce work. |

These are candidates, never authority. In a short writer, collect a bounded
range up to now, leave the mapped callback, then re-read the canonical state
and re-evaluate identity, generation, eligibility, target watches, attempt
limits and CAS. Increment the token only on a real claim. A stale target or
exhausted effect must still transition to Failed. Don't turn a rolled-back
claim, a stale index entry, or a renewal into permission to send. Keep
dispatch admission and its session/intent watches separate from discovery.

For every append, admission, claim, renewal, release, retry, quarantine,
resolution, completion, supersession and deletion, derive both keys from the
actual old and persisted new state. Remove the old key and insert/update
the new one **in that transaction**, including when only the revision
changes. Use provider erasure for derived keys: retaining an IMR1 tombstone
on each reschedule would recreate a growing historical prefix. Never remove
authoritative generations that way. Roll back the entire writer on failure.
On an ambiguous commit inspect fresh authoritative state, token, revision
and transition evidence before any retry; compare/reconcile derived state.
Contradictory or overwritten evidence remains inconclusive. An uncertain
external outcome is a different condition; lease expiry cannot resolve it.

Keep the existing worker. Bound candidates, not only successful claims.
Version the exclusive cursor with domain, schema/index epoch and complete
last examined tuple, validate malformed or wrong-domain cursors and restart
at the head after a pass. Renewals can move entries and new insertions can
land before a cursor. Do not promise snapshot continuity across writers.
Revalidate stale hits; an absent secondary key is invisible to an index
scan and needs a separate integrity check. Do not fall back silently to
unbounded work.

### DBI and migration trade-offs

Two dedicated DBIs make prefix isolation, statistics, derived-key erasure
and offline rebuilding straightforward. Both remain in the same environment
and native transaction. Against that, the default eight named slots leave
no spare capacity after six plus two. Budget for metadata, future/shadow
indexes, extra B-tree pages, longer writers, map growth and the actual
provider's reserved slots before adopting this layout. A shared DBI with
distinct index prefixes saves slots but complicates independent validation,
range termination and clearing. Splitting large existing namespaces
(effects, targets, claims, journal) can isolate stats or maintenance; it
does not order them by time. No DBI per user, chat or tenant. Keep one
connection, prepare and attach every table at startup, and never wait for
HTTP while holding the writer.

Prefer an explicit offline rebuild for a first rollout. Require a backup,
exclusive ownership and a schema version that old writers reject. Mark
building before populating fresh derived tables. Block admission on any
missing/misflagged table, unknown format or unfinished epoch. Rebuild
in bounded transactions from canonical records and persist progress with
each batch. Validate marker admission, both directions, cardinality, exact
deadlines and observed revisions. Atomically publish the validated epoch
and schema before accepting traffic. On interruption resume a verified
epoch or discard only its derived contents and rebuild. On ambiguous
publish inspect the schema first. Downgrade needs a tested migration or
restoration under exclusive ownership, never an old writer against a new
file. An online rebuild would additionally need dual-write/catch-up and a
fenced cutover; not justified by these data.

The experiment is **not** a production index implementation. It handles a
single due page, one writer, a known old deadline in timed transitions and
orderly reopen in timed trials, plus the separate exit checks below.
It does not repair missing entries, test arbitrary ID
widths, qualify power loss, simulate an ambiguous native commit or measure
contention. Require cross-backend transition tests, multi-page fairness,
concurrent claim races, fault injection between each write, interrupted
rebuilds, map-full recovery and independent review before changing the
[M2d-b/M2e contract](https://github.com/LimiNode/imtg/blob/1457c9e82404e6b05c0c195fac8e0b46b0386f6b/docs/ROADMAP.md). No second scheduler or generic queue.

## Reproduction and dependency gate

The archived CSV has SHA-256
`de0302dcfd83c81c8afd2401623bba127a05acdc707c1d98dec2b9505a66a330`
with LF line endings. The standalone driver and the range probe belong to
[the original research revision](https://github.com/LimiNode/imtg/tree/6b7a92d5c9491558f1166ff4ee2ba398e5a84f37/tests/due_index).

The historical driver is intentionally not part of this archive. Start from
a fresh, dedicated checkout of the experiment, not the current working tree.
Initialize only the direct submodules there:

```sh
git fetch origin refs/pull/60/head
git switch --detach 6b7a92d5c9491558f1166ff4ee2ba398e5a84f37
git submodule update --init external/log-it-cpp external/time-shield-cpp external/libmdbx external/mdbx-containers
cmake -S tests/due_index -B build/due -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_CXX_STANDARD=17 -DCMAKE_CXX_STANDARD_REQUIRED=ON
cmake --build build/due --target due_experiment --parallel 5
ctest --test-dir build/due -R due_restart --no-tests=error --output-on-failure
build/due/bin/due_experiment build/due/measure 1000000 4
```

Use a fresh output directory under the build tree. On Windows append
`.exe` to the executable name. For a smoke test use `1000 1`. The process
fails on unexpected counts, ordering, identity, tokens, revisions, rollback
or reopen. An untimed control checks expired admission quarantine, expired
render lease takeover, stale token/revision rejection and early index hints
for an active lease and UnknownOutcome. This is separate from timed history.

The [restart test](https://github.com/LimiNode/imtg/blob/6b7a92d5c9491558f1166ff4ee2ba398e5a84f37/tests/due_index/restart.cmake) uses four separate
processes per domain. The first seeds and rolls back a claim. The second
reconstructs the expected IDs, verifies no change and exits with code 83
between erasing the old index key and inserting its replacement, without
rollback. The third verifies the original records and keys, claims and
commits, then exits with code 84 before database shutdown. The fourth
checks the new token, revision, state and index key and absence of the old
key. This passed on MinGW GCC 16.1 Debug/Release and MSVC 19.51 Release.
These are controlled process exits, not a power-loss or torn-write test.
The timing series predates the addition of that separate command mode;
the timed routines did not change.

The independent [range probe](https://github.com/LimiNode/imtg/blob/6b7a92d5c9491558f1166ff4ee2ba398e5a84f37/tests/due_index/range_probe.cpp) uses
only provider headers. In Debug on both the pinned development version
and upstream `579c4c763ef9734a6ed554e7b90ee3b7c9052ca3`, the first operation
on a named table in a fresh reader reaches `mdbx_assert_fail` in
`mdbx_cmp` (`mdbx.c:11258`, DBI_VALID) via `db_bounded_range`
(`KeyValueTable.hpp:1549`). With `count(reader)` first it returns exactly
one record. Keep the existing D2 workaround pending a **published** release.

```sh
cmake -S tests/due_index -B build/range -G Ninja -DCMAKE_BUILD_TYPE=Debug -DCMAKE_CXX_STANDARD=17
cmake --build build/range --target range_probe
build/range/bin/range_probe build/range/with-count.mdbx count
build/range/bin/range_probe build/range/first-access.mdbx cold
```

Run the last command separately on a fresh path: it can abort on the
development snapshots. For an isolated release check use a fresh build
with `-DIMTG_MDBX_CONTAINERS_SOURCE_DIR=<absolute release checkout>`.
Record the exact tag and SHA. If still reproducible on that release,
reference the [upstream reproducer](https://github.com/LimiNode/mdbx-containers/pull/370#issuecomment-8131318874); otherwise remove the metadata call
only after Debug namespace, application-range and lifecycle regressions
pass. Rebuild consumers from source, requalify direct pins independently,
then verify the joint composition. A newer branch commit is not a release.
