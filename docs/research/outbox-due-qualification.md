# Outbox due-index qualification

**Scope:** local synthetic MDBX measurements, not operational acceptance.

[Source revision](https://github.com/LimiNode/imtg/tree/4626855109515f38539a4d98d8639a84733731ae) `4626855109515f38539a4d98d8639a84733731ae`, tree `1cc463c2d296afaea5570919c9b79e7f562bcdd4`.
The qualification changes only tests and documentation on that base.
Pinned mdbx-containers `b0c5aa0baab5291cef8fbe67cc7e47f93b316033` is a development
snapshot, not a release. libmdbx: `5315e9905b525a0a183b76fc787317c51076f944`.
Repeat release qualification before deploying an application.

The [storage contract](../contracts/DUE_INDEX.md) and [ADR 0017](../adr/0017-durable-due-index.md)
own the semantics. This is separate from the [single-page feasibility
experiment](https://github.com/LimiNode/imtg/blob/6b7a92d5c9491558f1166ff4ee2ba398e5a84f37/docs/research/due-index-selection.md).

## What was measured

Both profiles run the real `OutboxRepository`, real transaction implementation
and the same projection, eligibility and fencing code selected by their
profile. The driver neither intercepts `scan_page` nor accesses a native DBI.
The ordinary build supplies the timings. A second build in the **test build
directory only** inserts counters at unique source anchors; configuration
fails unless stripping the probes reproduces the input. No scheduler, test
target, extra dependency, instrumentation macro or special source is added
to a normal imtg build.

- Windows x64, MinGW GCC 16.1, C++17 Release, Ninja. One local machine,
  shared load and warm caches; not a controlled disk or latency guarantee.
  Three fresh files per profile and size, alternating profile order.
  Default durable sync, 16 KiB pages, 32 MiB growth and an 8 GiB ceiling.
- One session, generation, render intent and target. Fixed-width position
  strings preserve order in the canonical OE IDs. Seven of every eight
  initial rows are terminal, one is pending 24 hours ahead. Synthetic setup
  changes only selected positions to ready and resets them between sparse
  trials. Fixture resets are not production state transitions.
- Examination budget 1,024; scan page and requested claim page at most 64.
  Stop at the requested number of confirmed claims, or complete the whole
  ID pass for zero. Measure every short writer through commit. This is local
  claiming only, **not** dispatching several effects to the same target.
  There is no network or callback execution.
- Scenarios: empty turn, ten ready at the head, tail or equally spaced
  midpoint of each decile, 257 ready across the table, 1,000 successive
  renewals, 1,000 retry/reschedule plus reclaims. Then rewrite the whole
  population as ready, claim 256, race four writers for another 256
  distinct effects, close/reopen and claim the next 64. Finally convert
  D2 or rebuild IMS2 to a newer epoch with 1,024-row turns, verify both
  directions and reopen. Check the identities, counts and tokens throughout.
- `restart64` means connection reopen plus a claim within the same process.
  Process exit is tested separately by CTest, not a power-loss simulation.

### Interpreting the counters

The CSV has one row per phase, not per writer. `elapsed_ns` includes the
entire phase (including worker thread creation in the contention trial).
`first_staged_ns` is time to the first successful staged claim, not commit
or remote delivery. `writers`, `hold_ns` and `max_hold_ns` cover transaction
adapter writers from native acquisition to release after commit, excluding
waiting for the lock. Bootstrap, metadata-only admission and final close
are in total time but not these writer counters.

Cursor probes include misses and EOF. `scan_records` includes prefetched rows.
Point reads count actual provider budget probes and hits. `read_bytes` sums
the admitted key and value byte counts from both kinds of budget. It is
not device I/O; direct catalog reads and DBI statistics are excluded.
`effect_decodes` counts all OE decoder entries including projection validation.
Changes count staged canonical mutation calls and individual hint puts and
physical erases, not metadata bookkeeping or database pages.
`file_bytes` is the current data-file length including allocated headroom,
not live payload size. A 32 MiB expansion may occur at a different phase.
Only the counted build reports these internal metrics; blanks in stock rows
are intentional.

## Results

[Raw samples](outbox-due-samples.csv): 624 rows, 104 scenario/profile/size
groups, each with three repetitions of both builds. The tables report
medians, not best runs. Counts were identical across repetitions and both
builds agreed on claim and examination counts. The measurements do not
establish tail latency or a speedup factor for other workloads.

### Ten ready at the end

| Historical rows | IMS1 examined | IMS2 examined | IMS1 writers | IMS2 writers | IMS1 ms | IMS2 ms |
| :--- | ---: | ---: | ---: | ---: | ---: | ---: |
| 1,000 | 1,000 | 10 | 1 | 1 | 5.6707 | 0.9127 |
| 10,000 | 10,000 | 10 | 10 | 1 | 44.074 | 1.0911 |
| 100,000 | 100,000 | 10 | 98 | 1 | 465.7118 | 1.0879 |
| 1,000,000 | 1,000,000 | 10 | 977 | 1 | 4,679.9596 | 2.2832 |

IMS1 makes bounded progress, but exhausts the intervening history. IMS2
examines exactly the ten due candidates in one short writer at each size.
The number of unrelated rows no longer sets the number of decoded effects
in this case. Seek cost, tree depth, scattering of writes, sync latency and
cache pressure can still change with file size.

### One million rows

Pairs below are **IMS1 / IMS2**, except the last column in the first table,
which shows only IMS2 maintenance. The offline row compares different work:
conversion from IMS1 versus clearing and rebuilding the existing IMS2
projection. Both end with a verified IMS2 file. All times are milliseconds.

| Phase | IMS1 ms | IMS2 ms | Examined | Writers | Hint puts / erases (IMS2) |
| :--- | ---: | ---: | ---: | ---: | ---: |
| seed | 26,211.598 | 32,865.6867 | 0 / 0 | 977 / 977 | 125,000 / 0 |
| zero | 5,170.3611 | 0.0465 | 1,000,000 / 0 | 977 / 1 | 0 / 0 |
| head10 | 1.7776 | 2.3847 | 10 / 10 | 1 / 1 | 10 / 10 |
| tail10 | 4,679.9596 | 2.2832 | 1,000,000 / 10 | 977 / 1 | 10 / 10 |
| uniform10 | 4,497.6732 | 7.7859 | 950,001 / 10 | 928 / 1 | 10 / 10 |
| multi257 | 5,115.1587 | 138.4945 | 996,109 / 257 | 973 / 5 | 257 / 257 |
| renew_1000 | 1,328.9015 | 2,281.6271 | 0 / 0 | 1,000 / 1,000 | 1,000 / 1,000 |
| retry_1000 | 2,214.7554 | 4,264.7403 | 1,000 / 1,000 | 2,000 / 2,000 | 2,000 / 2,000 |
| reschedule_dense | 20,037.3058 | 38,023.4782 | 0 / 0 | 977 / 977 | 1,000,000 / 125,000 |
| dense256 | 14.3822 | 23.0342 | 256 / 256 | 4 / 4 | 256 / 256 |
| four_writers | 21.6077 | 23.2452 | 1,664 / 256 | 4 / 4 | 256 / 256 |
| restart64 | 117.71 | 158.3277 | 576 / 64 | 1 / 1 | 64 / 64 |
| offline | 29,164.4643 | 29,668.8241 | 0 / 0 | 2,931 / 3,908 | 1,000,000 / 1,000,000 |

A small early batch or a dense queue leaves little irrelevant history for
the index to skip. Claiming then incurs extra lookups and writes, and can be
slower. A moving lease adds one physical erase and one put, even when only
one task is active. The 1,000 retries move the deadline twice each: once on
reschedule, once on reclaim. Neither case retains a chain of hint tombstones.

### What the counted build did

| Phase | Cursor probes | Rows read | Point probes | Point hits | OE decodes | Accounted bytes |
| :--- | ---: | ---: | ---: | ---: | ---: | ---: |
| zero | 1,000,001 / 1 | 1,000,000 / 0 | 0 / 0 | 0 / 0 | 1,000,000 / 0 | 716,000,000 / 0 |
| head10 | 64 / 10 | 64 / 10 | 50 / 80 | 10 / 30 | 10 / 30 | 52,984 / 19,520 |
| tail10 | 1,000,000 / 10 | 1,000,000 / 10 | 50 / 80 | 10 / 30 | 1,000,000 / 30 | 716,007,160 / 19,520 |
| uniform10 | 950,016 / 10 | 950,016 / 10 | 50 / 80 | 10 / 30 | 950,001 / 30 | 680,218,616 / 19,520 |
| multi257 | 996,160 / 257 | 996,160 / 257 | 1,285 / 2,056 | 257 / 771 | 996,109 / 771 | 713,434,572 / 501,664 |
| dense256 | 256 / 256 | 256 / 256 | 1,280 / 2,048 | 256 / 768 | 256 / 768 | 366,592 / 499,712 |
| four_writers | 1,664 / 256 | 1,664 / 256 | 1,280 / 2,048 | 256 / 768 | 1,664 / 768 | 1,374,720 / 499,712 |
| renew_1000 | 0 / 0 | 0 / 0 | 4,000 / 6,000 | 2,000 / 3,000 | 1,000 / 3,000 | 1,432,000 / 1,692,000 |
| retry_1000 | 64,000 / 1,000 | 64,000 / 1,000 | 9,000 / 14,000 | 3,000 / 6,000 | 2,000 / 6,000 | 47,972,000 / 3,644,000 |
| offline | 3,000,003 / 4,000,004 | 3,000,000 / 4,000,000 | 3,000,000 / 3,000,000 | 2,000,000 / 2,000,000 | 3,000,000 / 3,000,000 | 2,668,000,000 / 2,928,000,000 |

Prefetch explains why the legacy head case reads 64 records but examines
only ten. An indexed empty turn still has to seek. For the ten tail claims
IMS2 trades more point reads and projection work per selected effect for
a reduction from 1,000,000 to 30 OE decodes. Presence of an index entry
alone never authorizes a claim.

| Phase | Total hold ms | Max per writer ms | First staged claim ms |
| :--- | ---: | ---: | ---: |
| zero | 5,091.8181 / 0.0262 | 9.7992 / 0.0262 | – / – |
| head10 | 0.8602 / 1.1778 | 0.8602 / 1.1778 | 0.1183 / 0.162 |
| tail10 | 4,559.8592 / 1.1174 | 5.8865 / 1.1174 | 4,564.0624 / 0.1759 |
| uniform10 | 4,449.6344 / 2.3618 | 5.675 / 2.3618 | 230.3207 / 0.1168 |
| multi257 | 4,818.0675 / 41.7706 | 8.1929 / 10.8089 | 0.1739 / 0.2156 |
| dense256 | 8.0913 / 14.1306 | 2.0649 / 3.7159 | 0.1121 / 0.1614 |
| four_writers | 15.2164 / 14.3903 | 4.7001 / 3.8926 | 1.7817 / 0.573 |
| renew_1000 | 536.9463 / 680.5397 | 1.9747 / 2.1414 | – / – |
| retry_1000 | 1,150.1366 / 1,347.3054 | 4.6033 / 2.1476 | 0.6305 / 0.7335 |
| offline | 25,352.1112 / 23,065.1389 | 177.9558 / 16.9195 | – / – |

These are medians of **per-trial totals**, **per-trial maxima** and first
staged times from separate instrumented executions. Comparing a total
against a single writer or subtracting a counted time from a stock time
would be misleading. A dash means no claim in that phase. In particular,
a full sparse legacy pass is not one long exclusive transaction.

### Allocation and recovery

| Phase | IMS1 MiB | IMS2 MiB |
| :--- | ---: | ---: |
| seed | 736 | 768 |
| reschedule_dense | 736 | 1,024 |
| offline | 992 | 1,024 |

Offline work scales with the data, not just ready tasks. Conversion walks
canonical rows to populate the projection and verifies it in both directions;
rebuilding additionally clears the previous projection. Allow for a verified
backup, space for copy-on-write and a stopped application for the entire
operation. A full map is an error, not permission to serve a partial index.

## Correctness controls

- [Claim tests](../../tests/due_claim_tests.cpp) compare both backends
  against an independent time/identity ordering oracle with changing
  deadlines, binary slot data, ties and small pages. They exercise contention,
  takeover, stale evidence, quarantine and repeated renewals.
- [Recovery tests](../../tests/due_recovery_tests.cpp) cover corruption,
  missing hints, tombstones, interrupted conversion, expired cursors and
  map exhaustion after progress. Conversion or rebuild between admission
  and acknowledgement preserves the delivery evidence; reopening after a
  second rebuild preserves the confirmed outcome.
- [Process tests](../../tests/due_process_tests.cmake) exercise abrupt exits
  at commit and rebuild boundaries. They do not simulate device or power loss.
- The [delivery](../../tests/outbox_delivery_tests.cpp) and
  [reconciliation](../../tests/reconciliation_tests.cpp) suites also run
  indexed paths for commit ambiguity, rollback and supersession. The
  [installed consumer](../../tests/install_consumer/main.cpp) exercises
  both reference-backend profiles; MDBX is still a source-build module.

## Reproduce

From the repository root, initialize the direct submodules, not recursive
copies. The driver requires a C++17 toolchain, Ninja, a 64-bit address
space and free space for the temporary database (8 GiB map ceiling).
Node.js is needed only for the independent CSV checks. The extra CMake
project is opt-in. The output directories for individual trials must not
exist; use a new build profile for another series.

```sh
git submodule update --init -- external/log-it-cpp external/time-shield-cpp external/mdbx-containers external/libmdbx
cmake -S tests/due_qualification -B build/stock -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_CXX_STANDARD=17 -DCMAKE_CXX_STANDARD_REQUIRED=ON -DFETCHCONTENT_FULLY_DISCONNECTED=ON -DIMTG_DUE_COUNTERS=OFF
cmake --build build/stock --target qualify_due --parallel 3
cmake -S tests/due_qualification -B build/counted -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_CXX_STANDARD=17 -DCMAKE_CXX_STANDARD_REQUIRED=ON -DFETCHCONTENT_FULLY_DISCONNECTED=ON -DIMTG_DUE_COUNTERS=ON
cmake --build build/counted --target qualify_due --parallel 3
for b in counted stock; do
    for n in 1000 10000 100000 1000000; do
        "./build/$b/bin/qualify_due" "build/$b/series-$n" "$n" 3 || exit 1
    done
done
node tests/due_qualification/verify.mjs build
```

On Windows use the corresponding `qualify_due.exe` paths. For a shorter
run, perform only the two 1,000-row runs and pass `build 1000` to the verifier.
To inspect the published evidence without generating databases:

```sh
node tests/due_qualification/verify.mjs docs/research/outbox-due-samples.csv
```

The [verifier](../../tests/due_qualification/verify.mjs) checks the schema,
unique keys, completeness, phase-specific counts, identical operations over
repetitions, and matching externally visible results of the two builds.
It prints the median elapsed microseconds from the unmodified build, the
median total hold and time to first staged claim from the counted build,
file length and the deterministic counters. No wall-clock threshold is used.
The [driver](../../tests/due_qualification/main.cpp) also checks selected
identities, tokens, uniqueness and the post-conversion result.
