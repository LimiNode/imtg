# Corrective recomposition — 2026-11-30

**Status:** candidate; not merged or independently accepted.
**Owner:** architecture remediation batch and Telegram admission boundary.

## Sources and scope

- Merged main base: `bb461d62c0f24bf50cc688820844a04b09f064ce` (#36 included).
- Previous Draft #51: `587220781dab18f2c2e1e343e22997abdc04ea87`.
- Recomposition merge: `58b084a`; both parents remain reachable.
- The original recomposition did not change a direct dependency pin. This
  follow-up advances `external/kurlyk` to released `v1.2.0` at
  `509a5fc25139d98e19ccfc8024dfaa8e6cfdcf3d`; incoming HTTP/webhooks, MDBX formats,
  transaction ownership and new upstream CAS/binding APIs are outside this fix.

## Corrections and distinguishing checks

| Finding | Correction | Distinguishing check |
| --- | --- | --- |
| R1 stranded update reservation | An owned reservation is armed immediately after insertion; callback-scope completion survives diagnostic exceptions; a never-invoked task releases its reservation | Inject worker-side diagnostic `bad_alloc`, require Duplicate, complete another update in a one-entry ring, then require the first ID can be accepted again |
| R2 validation allocation escapes admission | Validation and command parsing execute inside the outer admission exception boundary | Inject allocation failure on a long addressed command; require Rejected and successful corrected retry |
| Fail-stop ambiguity | Accepted means runtime admission, not guaranteed execution; discarded tasks do not call the outcome sink or enter completed history | Force ready-requeue failure with one queued update; require one discard, failed shutdown and Closed rather than Duplicate on repeat intake |
| Contradictory status claims | Historical publication, current candidate and merged main are separate | Documentation consistency check plus a deliberately contradictory status fixture |

## Acceptance gates

The new PR must record its own exact HEAD, base and check URLs. Results from
Draft #51 or sibling PRs are historical evidence only. Required checks are:

- Combined explicit-C++17 Debug/Release with all optional modules.
- Installed consumers, public headers and parent-owned MDBX providers.
- Windows/MSVC and hosted ASan/UBSan for the new candidate.
- Strict Doxygen, documentation consistency and exact flat gitlink audit.
- A submitted independent review and resolution of review threads.

No check is implied by this gate list. Current results belong in the candidate
PR's compact evidence table. No merge, tag or release is authorized by local
validation. The original root worktree's unfinished rebase remains untouched.

The ordinary MSVC Debug gateway allocation sweep excludes allocations at or
below the iterator-debug proxy size because the standard library performs those
allocations inside a `noexcept` string move before `UpdateRouter::receive()` is
entered; injecting there terminates instead of producing an admission outcome.
The diagnostic `--diagnose-allocations` path remains unrestricted and records
that terminate boundary. GNU profiles retain unrestricted injection. This is a
test-harness boundary, not a production exception-safety relaxation.
