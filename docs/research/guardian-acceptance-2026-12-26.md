# imtg · Guardian offline acceptance · 26 December 2026

**HOLD for upstream release qualification and independent review.** Runtime #56 is a merge candidate; protocol #53 can follow it independently. No PR was merged into main, no post-merge run exists for these changes, and there was no live Telegram trial, tag or release.

- Main at verification: [`14db35ab78f936de97519841d1586bd26afd1722`](https://github.com/LimiNode/imtg/commit/14db35ab78f936de97519841d1586bd26afd1722).
- [Review-only composition #58](https://github.com/LimiNode/imtg/pull/58): HEAD `27f1f8632bc9764a2076a1bf8098f559acd19596`, tree `0264dcfa8ea3eb3ae9b9b99c24a62f5c9deea6d0`. All five candidate heads are ancestors. Do not merge this rehearsal into #55 or substitute it for main.
- [Evidence ZIP](guardian-acceptance-2026-12-26.zip): exact commits and trees, seven checked red patches, logs, adapter probes, raw Windows measurements and provider audit. `red/README.md` explains the baseline controls. Test data are synthetic.
- ZIP SHA-256: `148375ac0bf6a91863afb7a7cbc50bd81093d0b3edef435396a6887a8f53629c`. The extracted payload contains 54 files and a checksum manifest.

## Findings

| ID | Control and observed correction |
|---|---|
| F-07 / #56 | Five old runtime/router cases timed out under MinGW. Rechecking the downloaded ZIP on clean MSVC Debug snapshots produced two timeouts and three termination diagnostics. All five and the join interleaving passed on #56 under both compilers. The self-join race was **not reproduced** on the old version. Capture retirement is outside locks with fail-stop visible first. No TSan claim. |
| R54-01 | Approved request in Both mode with trust TTL zero used to start a second challenge. Pairing now survives a service restart and replay. A departure or a new request ends the fence. Paired notices use the same observed join timestamp; this is not a permanent trust grant. |
| R54-02 | The old owner let recovery race a still-live dispatch. The same repository now fences it until matching physical completion. A forged revision cannot release the fence. Stop all owners before offline recovery; the local guard is not an interprocess lock. |
| R54-03 / R55-03 | Missing ledger evidence returned a retry. The typed handler blocks the first unconfirmed identity; no automatic skip or further polling. Only a scoped one-shot permit with a case reference permits the local offset change. The next request, not stderr, can acknowledge remotely. The ledger proves identity, not historical disposition. |
| R55-01 | Direct Ban previously replaced another administrator’s restriction. The fresh status, permissions and expiry must match. No remote CAS guarantee. |
| R55-02 | Slow successful lookups used to spend network retries. Local yield now releases an unused attempt with a delay, expired pre-dispatch leases require a new token, and 429 / transient failures retain backoff. Restore and Unban have a bounded 4.25 s start window; the five-start limit stays in force. |
| R57-01 | A second close used to report false success after final-flush failure. Active transactions refuse retirement; a busy disconnect allows retry without new intake; terminal failure stays observable. Old wrappers cannot be reused. |
| R57-02 | Native auto-sizing reproduced high private commit on Windows. The explicit profile is opt-in. The Guardian ceiling (`GUARDIAN_MDBX_MAX_MIB` on #58) is a creation constraint, not a resize command. A conflicting override is rejected. |
| Integration | A one-record physical budget previously stalled retention. Tombstone-only pages now advance a durable cursor and rotate classes. Debug libmdbx also caught overlapping reader slots: renew the reset setup guard rather than opening a second reader. |

## Hosted checks · 2026-12-26 03:50:39 UTC

Final for these exact heads. **288/288 successful**, 0 other completed, 0 pending. 240/240 successful on the five new heads and 48/48 retained on #56. 24/24 complete successful runs. Each cell links the main CI and adapter runs for that event. A PR run can exercise a synthesized merge; a push checks the actual tip. Neither is post-merge main CI.

GitHub cancelled 18 macOS jobs without assigning a runner (zero steps). 16 selective retries were requested at the same SHAs. Earlier successful jobs count once. See [attempts, job IDs, runner annotations, submitted reviews, source trees and selected CTest summaries](guardian-acceptance-2026-12-26-ci.json).

| Draft | HEAD | Push | Pull request |
|---|---|---|---|
| [#56](https://github.com/LimiNode/imtg/pull/56) | [`98d2b3d9`](https://github.com/LimiNode/imtg/commit/98d2b3d93c1b93e4377c00f9cde4464b0d52e429) | [17/17](https://github.com/LimiNode/imtg/actions/runs/50657388094) + [7/7](https://github.com/LimiNode/imtg/actions/runs/50657388097) | [17/17](https://github.com/LimiNode/imtg/actions/runs/50657397238) + [7/7](https://github.com/LimiNode/imtg/actions/runs/50657397050) |
| [#53](https://github.com/LimiNode/imtg/pull/53) | [`e2124c12`](https://github.com/LimiNode/imtg/commit/e2124c122d2fe944c5b00c53ed5175aa1847b9a2) | [17/17](https://github.com/LimiNode/imtg/actions/runs/51872612089) + [7/7](https://github.com/LimiNode/imtg/actions/runs/51872612067) | [17/17](https://github.com/LimiNode/imtg/actions/runs/51872639841) + [7/7](https://github.com/LimiNode/imtg/actions/runs/51872639793) |
| [#57](https://github.com/LimiNode/imtg/pull/57) | [`f5404a53`](https://github.com/LimiNode/imtg/commit/f5404a53688afc4c84505e5a05d0378e0d230b42) | [17/17](https://github.com/LimiNode/imtg/actions/runs/51874566530) + [7/7](https://github.com/LimiNode/imtg/actions/runs/51874566365) | [17/17](https://github.com/LimiNode/imtg/actions/runs/51874570174) + [7/7](https://github.com/LimiNode/imtg/actions/runs/51874570166) |
| [#54](https://github.com/LimiNode/imtg/pull/54) | [`398f2fe5`](https://github.com/LimiNode/imtg/commit/398f2fe5b9cdac640e7a207d6027bd38586ae6b5) | [17/17](https://github.com/LimiNode/imtg/actions/runs/51872634824) + [7/7](https://github.com/LimiNode/imtg/actions/runs/51872634826) | [17/17](https://github.com/LimiNode/imtg/actions/runs/51872637551) + [7/7](https://github.com/LimiNode/imtg/actions/runs/51872637564) |
| [#55](https://github.com/LimiNode/imtg/pull/55) | [`83c25327`](https://github.com/LimiNode/imtg/commit/83c25327ba22be04239820e07205716ecb2b84fe) | [17/17](https://github.com/LimiNode/imtg/actions/runs/51873573529) + [7/7](https://github.com/LimiNode/imtg/actions/runs/51873573516) | [17/17](https://github.com/LimiNode/imtg/actions/runs/51873576155) + [7/7](https://github.com/LimiNode/imtg/actions/runs/51873576048) |
| [#58](https://github.com/LimiNode/imtg/pull/58) | [`27f1f863`](https://github.com/LimiNode/imtg/commit/27f1f8632bc9764a2076a1bf8098f559acd19596) | [17/17](https://github.com/LimiNode/imtg/actions/runs/51874690278) + [7/7](https://github.com/LimiNode/imtg/actions/runs/51874690077) | [17/17](https://github.com/LimiNode/imtg/actions/runs/51874765750) + [7/7](https://github.com/LimiNode/imtg/actions/runs/51874765741) |

## Verification

On #58 the Ubuntu combined Debug and Release runs passed 54/54 each plus installed consumers. ASan/UBSan passed 50/50 in the core/MDBX profile and 43/43 in the Kurlyk adapter profile; the sanitizer profiles are not a live Guardian test. MDBX passed 39/39 plus the installed core smoke test in both Windows push configurations and in macOS Debug and Release for both push and PR. These are source-built adapters, not an installed imtg MDBX target.

MinGW C++17 (GCC 16.1) Debug and Release: **54/54 each**, including real CLI without credentials, loopback transport, process-exit tests, topology/negative fixtures, parent projects and flat gitlink audit. The installed manifest, standalone compilation, separate core, commerce, moderation and transport consumers, license check and Release Doxygen also passed.

MSVC 19.51 x64, offline HTTP + real MDBX (no concrete Kurlyk/CLI): **50/50 each**. First Debug run: 49/50, parent MDBX build exceeded the 600 s watchdog. Incremental full rerun passed unchanged in 200 s; not a second cold build. A fresh MSVC Debug **MDBX-only** profile then passed all 39 cases: the cold parent check ran alone in 562.14 s under the same 600 s limit, followed by 38/38. The original timeout is retained in the archive. Both diagnostic executables returned the expected 77, including the original index-four control.

The independent #56 + #53 simulation (tree `1335678ab68fa559db9f9af62c435dad8623ada8`) required only the status introduction to be reconciled. MinGW Release 40/40 applicable tests, Doxygen, 37 installed headers and two consumers passed. Gitlink testing belongs to real worktrees, not the extracted snapshot. See `pair/`.

[Additional local data](guardian-acceptance-2026-12-26-local.json): 48/48 repeats of the dual-initializer / process-exit check and 10/10 each for six callback-lifetime cases and moderation on the joint MinGW Release build. These are scheduling samples, not a proof of race freedom.

The include graph covers all 80 library units and the example with its shared test header. Of 56 library headers, 51 are public, 4 private and 1 source-only. The installed set is closed over project includes. GCC 16.1 `-H` confirmed the literal transitive graph for the three affected entry points. Comparing [pre-narrowing Guardian](https://github.com/LimiNode/imtg/commit/6b9ceadaf5701b8dc694262c22ef81563a7b9b8b) with #58: TelegramBotApi 21 → 6 headers, LongPoller 22 → 20 and NewcomerVerificationService 19 → 15, counting each entry point. Median single-header syntax-check times (six alternating runs per configuration) were 1173 → 941, 1332 → 1267 and 1229 → 1026 ms. These are not whole-build speedups.

## D2 and deployment

[Provider inventory](https://github.com/LimiNode/imtg/blob/f5404a53688afc4c84505e5a05d0378e0d230b42/docs/research/mdbx-table-reuse.md) · [Storage contract](https://github.com/LimiNode/imtg/blob/27f1f8632bc9764a2076a1bf8098f559acd19596/docs/contracts/STORAGE.md) · [Guardian runbook](https://github.com/LimiNode/imtg/blob/27f1f8632bc9764a2076a1bf8098f559acd19596/examples/guardian-bot/README.md).

- Experimental mdbx-containers `b0c5aa0baab5291cef8fbe67cc7e47f93b316033`, unchanged libmdbx `5315e9905b525a0a183b76fc787317c51076f944`. [Development CI](https://github.com/LimiNode/mdbx-containers/actions/runs/51802341707) 19/19. No release with the required API; the latest tag observed was `v1.0.1`. Native data operations, DBI bootstrap and manual cursors were removed. The read-only native pre-open probe prevents implicit changes to existing geometry. No sync module, alternate storage framework or per-request reconnect.
- One environment, one bootstrap, six creates, six attachments and one schema validation for **10,080 transactions**, including 10,000 sequential reads, simultaneous readers and a writer, sessions, reconciliation, outbox and 61 Guardian transactions. A deliberate second open trips the control.
- 18 A/B/C compatibility processes and another 12 using the joint library passed, preserving binary keys, values, revisions and tombstones. Atomic setup, orphan/corrupt stores, lost commit status, rollback, read-only reopen, concurrent creation and process exit before/after grouped commit are covered. Not a power-loss or kill-during-commit guarantee. Installed provider passed with an imported target for the actual native static library. imtg MDBX remains source-only.
- A = native `14db35ab`, B = original D2 `1694fbf9`, C = revised D2 `f5404a53`. The provider inventory above reports an earlier exploratory C (`9931260`); the ZIP keeps those samples separate. Medians of seven rotated Windows runs on the final variants: A/B/C 4 KiB reads 2559/2433/2562 ns, single writes 462/460/452 µs, grouped writes 520/510/513 µs. Read allocations 10/9/6, write allocations 15/12/7. No throughput claim. The 352 GiB map coexisted with 707 MiB private commit, 7.38 MiB working set and a 1 MiB file. The 64 and 512 MiB caps used 1.65 and 2.52 MiB private commit respectively in single supplementary trials, not production defaults. See `measurements/` for system commit, growth, individual phases and raw data.

## Acceptance order

1. Confirm #56 with the owner, check its actual main merge and CI, then refresh #53 against that main. Do not treat COMMENTED reviews as GitHub approvals.
2. Keep #57 experimental until a released dependency with the required primitives has been checked for API, native pin, CI, C++ layout and fresh consumer builds. Recheck #54 and #55 independently, then reapply the two integration-only changes [retention](https://github.com/LimiNode/imtg/commit/cb4cff76a4a5dbae495a1975d2f5dc644252fbd0) and [mapping ceiling](https://github.com/LimiNode/imtg/commit/3f6076fdb1ecefe63c04096393d19e22815c8050) on the accepted bases. An offline reordering with the final #57 first produced #58’s identical tree without further changes. Repeat joint and post-merge gates on the real SHAs.
3. No live acceptance yet. Use a dedicated test bot and chat only after authorization. Separate work: M2d-b installed export, M2e recovery, E3 internal codec split, E5 legacy commerce includes; notification and counter/menu examples follow Guardian.
