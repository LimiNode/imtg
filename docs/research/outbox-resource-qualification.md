# Outbox: aggregate claim limits and payload cost (R70-01, R70-02)

**Scope:** local synthetic MDBX research, not live traffic or an SLA.
Three independent, instrumented builds at the same development provider
`b0c5aa0baab5291cef8fbe67cc7e47f93b316033` with libmdbx
`5315e9905b525a0a183b76fc787317c51076f944`:

| Variant | Exact checkout | Raw samples |
| --- | --- | --- |
| #69 prior shipping code, test driver added | `035e1a63b90051beefb3b74596a26c252d5cc7c7` | [baseline](outbox-resources-baseline.csv) |
| Candidate budget only | `ac132f1e64d75f927dbd54a6bdd159cb46cf4f99` | [bounded](outbox-resources-bounded.csv) |
| Same budget, shared validated decoder and fewer copies | `e41c38306be11052bd0c3b3fd49bbe7f8c9b77ce` | [optimized](outbox-resources-optimized.csv) |

## R70-01: reproduced, not an OOM test

In the original indexed profile, a scan of small deadline hints was
bounded but each large canonical lookup received a new point budget.
With 1,024 ready 1 MiB effects and a claim limit of 1,024, the original
IMS2 returned **1 GiB of payloads in one page** with either 128 MiB or
4 MiB scan settings. This is a material resource regression, not evidence
of an actual allocation failure. Each pass returned every expected ID
exactly once in same-deadline order.

| Profile | Scan MiB | Max effects | Writer turns | Longest writer (ms) | Peak working set (MiB) | C++ requested bytes over pass |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| IMS1 baseline | 128 | 127 | 9 | 1752 | 1320 | 9,676,479,922 |
| IMS2 baseline | 128 | 1024 | 2 | 20330 | 3116 | 15,052,828,363 |
| IMS2 bounded | 128 | 127 | 9 | 2427 | 1290 | 15,052,842,793 |
| IMS2 optimized | 128 | 127 | 9 | 1743 | 1289 | 7,532,866,345 |
| IMS2 optimized | 4 | 3 | 342 | 41 | 1045 | 7,536,785,506 |

The old second turn was an EOF check, not another claim. The configured
128 MiB admits 127 whole records after identity, envelope and physical
overhead. At 4 MiB both final profiles returned at most three. For
1,024 effects of 64 KiB with a 4 MiB cap, IMS2 now returns at most 63,
not 1,024. Full-pass canonical OE bytes for all 1 MiB cases above were
2,148,399,104: discovery and a second old-row read during update. The
budget is **not** a global I/O, allocation or resident memory limit.

Use the existing provider ReadBudget for indexed canonical candidates,
in addition to the scan budget for hints. Both are transaction-scoped and
use the configured physical limits. No allowance resets on an internal
page. Only validated, consumed rows advance the cursor. A first row that
does not fit is a typed failure, not EOF. Ordinary point reads remain
independent. See [the discovery contract](../contracts/DUE_INDEX.md#discovery)
and `candidate_budget` in the claim tests for short pages, no progress,
unrelated writes, rollback and explicit maintenance reads.

## R70-02: retain validation, remove payload copies

The measured cost is in payload ownership and hashing, not deadline
arithmetic. IMS2 still decodes three records per claim (discovery, old
projection, new projection); IMS1 decodes one. In the 1 MiB IMS2 case:

| Work | Baseline per operation | Optimized per operation |
| --- | ---: | ---: |
| OE1 full decode, inclusive | 2.50 ms / 2,100,140 bytes | 1.92 ms / 1,051,207 bytes |
| OE2 full decode, inclusive | 2.53 ms / 2,100,140 bytes | 1.92 ms / 1,051,207 bytes |
| Renewal, both projections | 5.14 ms / 4,200,778 bytes | 3.06 ms / 5,758 bytes |
| Renewal, all digest checks | 7.68 ms | 6.08 ms |
| Renewal, deadline/ID keys | 1.86 µs | 1.33 µs |
| Retry, both projections | 5.11 ms / 4,200,778 bytes | 3.09 ms / 5,758 bytes |
| Terminal failure, both projections | 5.13 ms / 4,200,529 bytes | 3.10 ms / 5,509 bytes |

Times **overlap**: validation calls digest, projection calls validation
and key derivation. Do not sum them or subtract across runs as an exact
copy-time estimate. Requested bytes include temporary allocations, not
just live bytes. Key construction reuses the fully checked identity;
it is not a partial independent parse. All variants keep the old and new
projection checks for every raw mutation. The optimized encoder still
validates each output, removing only the immediately duplicated validation
in its caller. The single OE parser now hashes the payload view, copies it
only for the owning result, and moves results into the page.

Mapped access was reviewed at the pinned provider's `KeyValueTable.hpp`
and `detail/bounded_read.hpp`. Existing `with_bytes` and range visitors
already reject oversize reads before the callback. Borrowed mapped bytes
expire on return; reentry and mutation there are prohibited. The new
view is local to decoding **owned** OE bytes. No mapped data escapes, no
new provider wrapper, cache or second codec was added. Keep independent
raw-write validation even at three decodes. Neither format nor digest,
revision, lease, reservation, rollback or Unknown rules changed.

## Reproduction and limits

Windows x64, GCC 16.1 MinGW UCRT, Ninja, C++17 Release. Check out each
listed revision with its direct pins and choose a new output directory.
Example from the root of one checkout:

```sh
cmake -S tests/due_qualification -B build/resources -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_CXX_STANDARD=17 -DIMTG_DUE_COUNTERS=ON -DIMTG_DUE_RESOURCES=ON
cmake --build build/resources --target due_resources --parallel 4
node tests/due_qualification/resources.mjs build/resources/bin/due_resources.exe build/resources/full full
```

Verify the three saved aggregates on this review head:

```sh
node tests/due_qualification/verify-resources.mjs docs/research/outbox-resources-baseline.csv docs/research/outbox-resources-bounded.csv docs/research/outbox-resources-optimized.csv
```

Each variant has 144 dense claims (2 profiles × 3 populations × 4
payload sizes × 3 limits × 2 budgets) plus 40 focused rows. Internal
pages are 32; examination cap 1,024; claims 8, 64 or 1,024; budgets
4 or 128 MiB. A fresh process and database per claim sample; the five
focused phases share one fresh process per profile/size. OE1/OE2 and
renewal use 16 records, retry and terminal eight each. Default durable
sync, 8 GiB geometry ceiling, 32 MiB growth. Synthetic data only.
The optional counted build does not substitute a transaction or intercept
selection. One pass per case on a shared machine with concurrent builds;
absolute timing and observed peaks are illustrative, not benchmarks for
capacity planning.

- `canonical_bytes` counts OE value lengths observed on scans and points,
  including the mutation reread. `physical_bytes` adds provider-visible
  keys, envelopes, fences and index reads. `points` includes misses and
  refused probes. `max_*` values are maxima per claim turn, not pass totals.
- `payload` counts returned payload bytes. `max_returned` estimates the
  largest owning page as element sizes plus logical string lengths,
  excluding vector slack, string capacity and allocator overhead.
- `allocs` and `allocated` count requests to ordinary C++ new/new[] on
  the instrumented thread. They exclude C heap, aligned allocation and
  mapped pages. Static MinGW libstdc++ and a minimum decode allocation
  check prevent the earlier DLL undercount. Peak is the process high
  water mark including mapped pages and setup, with `seed_peak` recorded
  just before the measured phase. It is not private heap usage.
- Writer times span native acquisition through transaction release.
  All times are nanoseconds in CSV. Per-stage counters are inclusive.
  The original [sparse selection study](outbox-due-qualification.md)
  remains evidence on its own historical revision.
