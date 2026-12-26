# Guardian verification vertical slice

**Status:** staged M3 work, not a release or live acceptance. Base:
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

Each stage has a separate Draft PR, exact-head CI and independent review.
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
