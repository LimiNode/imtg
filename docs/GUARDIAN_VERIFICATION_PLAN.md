# Guardian verification vertical slice

**Status:** protocol merged; storage, moderation and application under
qualification. No release or live acceptance. Original base:
[main via #52](https://github.com/LimiNode/imtg/commit/14db35ab78f936de97519841d1586bd26afd1722),
Kurlyk v1.2.0 at 509a5fc25139d98e19ccfc8024dfaa8e6cfdcf3d.
Post-merge [general](https://github.com/LimiNode/imtg/actions/runs/50616964053)
and [adapter](https://github.com/LimiNode/imtg/actions/runs/50616964267)
workflows passed 17/17 and 7/7 respectively. These runs cover the base only.

The runtime prerequisite [#56](https://github.com/LimiNode/imtg/pull/56)
merged at [d9d85436](https://github.com/LimiNode/imtg/commit/d9d854367ea41f66b6883d3bde33868698b99e82).
Its post-merge [general](https://github.com/LimiNode/imtg/actions/runs/51935019090)
and [adapter](https://github.com/LimiNode/imtg/actions/runs/51935019017)
checks passed 17/17 and 7/7. This does not cover the polling changes.

The polling protocol [#53](https://github.com/LimiNode/imtg/pull/53)
merged at [b4111a6a](https://github.com/LimiNode/imtg/commit/b4111a6aaf7d3ce4b73b5b416e2a23a7d3ae5d47).
Its post-merge [general](https://github.com/LimiNode/imtg/actions/runs/51940898693)
and [adapter](https://github.com/LimiNode/imtg/actions/runs/51940898720)
checks cover neither the D2 candidate nor the example.

## Delivery order

1. **A — protocol and polling.** Typed, owned Telegram data, private bounded
   codec, Bot API requests and explicit results; one polling coordinator
   submits to the existing keyed runtime. Validate the [delivery contract](contracts/TELEGRAM_DELIVERY.md)
   with fake exchanges, installed consumers, malformed data, overload,
   cancellation, replay and rate-limit tests. No bot credentials.
2. **B — optional moderation.** Transactional policies, challenge, trust,
   journal, deduplication and typed outbox on the existing storage protocol.
   Use bounded expiry, revision-fenced admission and acknowledgement, and
   conservative recovery. Exercise both presets, callback authentication,
   races, uncertain outcomes and MDBX close/reopen.
3. **C — guardian-bot.** One reference application with explicit chat scope,
   environment-only secrets, permission checks, administrator commands,
   polling, delivery and shutdown. Test offline before any separately
   authorized live test with a dedicated bot and isolated chat.

Remaining order: D2 (#57) on a qualified release of mdbx-containers, then B
(#54) and C (#55). Require independent review and exact-head CI. After each
merge verify main and its CI, then update the next base and check ancestry,
scoped diff and CI again. The earlier #58 tree is historical evidence only.
Retention belongs to B and the creation ceiling to C. A joint build does not
replace those gates or authorize the [isolated trial](../examples/guardian-bot/README.md#isolated-live-acceptance-checklist-not-yet-authorized).
No tag, release, webhook, new scheduler, generic CAPTCHA framework, database
engine, AI moderation, GUI or additional payment functionality. D2, remaining
E work and TimeShield integration are separate tracks.

## Acceptance boundaries

- A higher polling offset acknowledges only a completed prefix. RAM admission
  is not persistence. Idempotent domain decisions must tolerate replay.
- Ordinary join requests use a private challenge within Telegram's five-minute
  contact window. A different administrator can resolve the request first.
  Post-join fallback is for supergroups with restriction rights only.
- Publish a prompt before attaching its keyboard so authentication can bind
  the confirmed message identity. Plan a callback answer even on rejection.
  Persist the permutation and change it on every successful step. A puzzle
  slows fixed-position scripts; it cannot establish that the account is human.
- No HTTP in a transaction. The outbox admits only committed decisions.
  Unknown external outcomes are not evidence of success or permission to retry.
  A challenge timeout is not the remote restriction deadline.
- One active challenge per bot/chat/user. Trust, expiry and admin decisions
  must be scoped and fenced. Test both deterministic replay and contention,
  including loss of an edit response and stale sanction work.
- Release tests use active checks. CI must cover platform builds, sanitizer
  runs and package boundaries. Reopening durable records does not prove
  power-loss safety, exactly-once Telegram delivery or production readiness.

## Offline acceptance map

Review the [protocol projection](contracts/GUARDIAN_PROTOCOL.md), [schema,
state diagrams and invariants](contracts/GUARDIAN_MODERATION.md) and
[application instructions](../examples/guardian-bot/README.md) together.
The test groups below name executable checks, not a claim about a live chat.
P = [protocol](../tests/guardian_protocol_tests.cpp), M =
[moderation](../tests/moderation_tests.cpp), C =
[application](../examples/guardian-bot/offline_tests.cpp).

| Gate | Evidence and negative control |
|---|---|
| 1–2. Duplicate / concurrent identities | M callbacks_and_trust, C fallback: replay the same event, then report the subject again by another source; keep one reservation. |
| 3–5. Foreign, stale or modified click | M callbacks_and_trust: check the response slot and unchanged revision, including different origin, bot, scope and expiration. |
| 6. Reopen | M reopen and C resume_pending_keyboard (MDBX): compare progress, layout, expiry and signed button, replay a committed click, resume the pending edit and separately strand an admission across a close. |
| 7. Last click vs expiry | M last_click_versus_expiry: one winner and one decision; stale revision cannot apply again. |
| 8–9. Lost response | M unknown_and_retries, storage_faults; C negative_controls: no guessed success, repeated edit or follow-up sanction. |
| 10. Override | M sanction_and_fences, changed_policy_and_close_deadline, external_override and C conditional_unban: deny the old claim, preserve cleanup without fabricating trust and retain a changed ban. |
| 11–12. Trust and bot policy | M callbacks_and_trust, rights_bounds_and_admin; C commands: trusted return, ignore/reject real bots, refuse unauthorized commands. |
| 13. Flood | M rights_bounds_and_admin, intake_budget, backlog and C intake_saturation, expiry_backlog: bounded decision slots, 100 subjects in a message, 64/256 expirations. Physical work is not bounded by visible results. |
| 14. Isolation and overload | P polling, overload: inject failed admission and fail-stop, keep another key progressing, retain the incomplete suffix. |
| 15–16. Deterministic output | M callbacks_and_trust, permissions_and_word: repeated render without entropy and same seed in independent stores. |
| 17. Release checks | [CHECK](../tests/test_support.hpp) throws independently of NDEBUG. |
| 18. Hosted matrix | [CI](../.github/workflows/ci.yml): Debug/Release on Linux, Windows and macOS, Linux ASan/UBSan, and Linux combined builds with the actual executable. Check runs for each exact HEAD. |

C requests and fallback use the real typed codec, keyed runtime, service and
outbox against synthetic exchanges. M preflight_retry and C negative_controls
cover rate limiting before and after a claim. No credentials, real bot traffic,
screenshots or live acceptance are implied by any offline result.

## Corrective acceptance

- P blocked_reads, earlier_gap: malformed and unsupported barriers, halved
  receive batch, no implicit skip, retry only after backoff, completed prefix,
  allocation failure. C blocked_poll: one-use, scope-checked operator decision;
  no guessed ID even when a single response is too large.
- M replay_decisions, replay_window_and_capacity; C replay_disabled,
  replay_denied, replay_command: persist the first decision before ACK,
  including mutable authorization denials and saturation.
- M membership_generations and C new_generation: recognize paired notices,
  manual acceptance, replacement, departure, rejoin and stale controls.
- M own_approval, delayed_completion and scheduler_yield: zero-TTL admission,
  live ownership after retirement, fenced lease renewal and attempt accounting.
- C direct_ban_override, repeated_yield and domain_barrier: direct ban preflight,
  compensation under slow successful lookups, and one-shot scoped recovery
  for an unprovable old update. A local permit does not prove a Telegram ACK.
- M delayed_display, reset_and_expiry and C slow_network, coordinator_budget:
  no deadline renewal on reset, no decline on missing display, a direct
  callback answer attempt, five HTTP starts at most per maintenance turn,
  local expiry during pauses. Report measured time, not an end-to-end SLA.
- M rejected_compensation, inconsistent_recovery and C conditional_unban,
  compensation: verify scope, provenance and finite deadline, retain
  uncertainty and failed cleanup, reject inconsistent row pairs.
- C operator_commands and the [executable test](../examples/guardian-bot/offline_cli.cmake):
  inspect a normally reopened file, reject forged or stale inputs, journal
  a verified decision without loading credentials. Follow the [runbook](../examples/guardian-bot/README.md)
  only after separate authorization for a controlled Telegram trial.

## Parallel trial and application track

The [owner-run trial](../examples/guardian-bot/TRIAL.md) uses IMS1 and a
released Kurlyk, independently of M2e. The pinned development MDBX snapshot
permits isolated research only. Operator approval for L0/L1 and separate L2
authorization are required. The provider release and independent review
remain mandatory for integration and operational acceptance.

1. Echo adds inbound handling and the existing completion barrier.
2. A counter/menu exercises actual immediate-mode UI, registered actions,
   FSM, reconciliation and delivery. Guardian's headless puzzle renderer
   is not evidence that the interactive UI is ready.
3. A notification bot exercises outgoing delivery, scheduling and rate limits.
4. A payment-link profile follows durable delivery acceptance and tests
   PayWeaver, idempotency, urgent pre-checkout and fulfillment.

Reuse the transport, completion, clock, lease and storage boundaries. Do not
copy the Guardian coordinator, generalize moderation policy or add a scheduler.
MDBX export, crash testing, remaining E work and TimeShield remain independent.
