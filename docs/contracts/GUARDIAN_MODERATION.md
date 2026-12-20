# Guardian moderation contract

**Owner:** optional moderation module. **Status:** Draft B, offline.
See [ADR 0016](../adr/0016-guardian-domain-outbox.md). Enable
`IMTG_BUILD_MODERATION` and `IMTG_BUILD_TELEGRAM`; use
`<imtg/moderation.hpp>` and `imtg::moderation` (installed component
`moderation`). No HTTP client or storage engine is required to link it.

## Storage schema

The caller supplies a schema-validated IStorageBackend. GM1 uses versioned,
bounded private records under existing logical namespaces. No new DBIs,
schema migration, IMR1/IMS1 changes or user/chat-specific tables. Every
identity includes the trusted numeric bot and moderated chat. A private
contact chat is a separate signed value, never the moderation namespace.

| Namespace | Key suffix in one scope | Data and invariant |
|---|---|---|
| event_journal | policy | ModerationPolicyRecord; CAS revision, modes, limits and bypass policy |
| event_journal | active | Bounded map from user to challenge ID; the same CAS enforces capacity and uniqueness |
| event_journal | challenge / id | NewcomerChallengeRecord; source update, user, policy revision, decision, deadlines, exact message origin, sequence, layout, progress, attempts and previous permissions |
| event_journal | trust / user | NewcomerTrustRecord; grant/revocation, expiry, reason, preset and revision |
| event_journal | window / user | Fixed-window admission counter |
| event_journal | seen / update / subject | Durable processing marker for replayable events; service messages can contain several subjects |
| event_journal | journal / sequence | ModerationJournalRecord; ordered reason, actor, time, challenge and operation; no message history |
| outbox | work / id | One challenge slot or callback answer; kind, owner revision, lifecycle, attempt, token, lease and next due time |

The journal sequence is scoped. A cursor bounds returned rows, not native
tombstone examinations. Challenge history, journal and deduplication markers
need a deployment retention policy before production; a capacity bound on
active work is not a bound on lifetime disk usage.

A second source for an already active subject also commits a processing
marker. Replaying that update after an administrator cancels the challenge
must not create a new reservation. The marker is per subject, not per
message: other members listed in the same service message remain eligible.

## State transitions

```text
ordinary request -> ChallengePlanned -> KeyboardPlanned -> AwaitingInput
  correct nonfinal choice -> KeyboardPlanned -> AwaitingInput
  pass -> ApprovalPlanned -> Approved
  failure/timeout -> DeclinePlanned -> Declined

supergroup join -> RestrictionPlanned -> ChallengePlanned -> KeyboardPlanned
  -> AwaitingInput -> pass -> ReleasePlanned -> Trusted
  failure/timeout -> SanctionPlanned -> Banned [-> UnbanPlanned -> Removed]
  cancelled/undeliverable after restriction -> ReleasePlanned -> Restored

pending -> claimed -> admitted -> confirmed, definitely rejected, or unknown
  expired pre-dispatch claim -> higher token
  expired admission / lost response -> UnknownOutcome -> manual inspection
```

- Join requests need invite rights. A pending request can be processed by
  another administrator; a rejection is not approval. The private window is
  measured from the request date and never extended during recovery.
- Fallback requires a supergroup, bot restriction rights and a fresh subject
  snapshot. Do not restrict administrators. Preserve every independent flag
  and previous deadline. Lifting a normal member's individual restriction
  restores chat defaults. Never shorten a prior sanction or translate a
  near-expiry restriction into an indefinite one. The local deadline is
  independent of the longer server safety deadline.
- Store one permutation, selected preset, decoys and goal at creation.
  Re-rendering does not consume entropy. Each nonfinal correct click changes
  the layout even if the shuffle returned its input. Word choices come only
  from bounded, NFC, single-alphabet literals; no free-form dictionary input.
- Authenticate the version, random 96-bit challenge ID, keyboard generation,
  choice position and bot/chat/user/message/contact/expiry context with
  HMAC-SHA-256 (128-bit tag). Use constant-time tag comparison. Identity is
  numeric, never derived from a displayed name. Reject stale, expired,
  malformed or foreign clicks without changing progress. Plan a short answer
  for each query, including rejected ones. The signing key must survive restart.
- Challenge writes check expected revision, including expiry and administrative
  override. Read current policy before admission; disabled or dry-run policy
  cannot authorize a new destructive operation. A trust grant or authenticated
  pass does not prove a Telegram operation succeeded.
- Claim and admission require separate confirmed commits before I/O.
  Bind each ticket to the scope, operation, slot, storage revision and claim
  token. A fresh remote observation of changed membership or permissions can
  supersede a live pre-dispatch claim without granting trust. Policy changes
  invalidate unadmitted work except necessary restoration or conditional
  unban after a confirmed operation. A compensating restore is not a pass.
  A policy change before confirmation suppresses an automatic trust grant
  even if an admitted approval or restore succeeds. A trust command cannot
  silently turn a pending conditional unban into a permanent ban.
  No remote action is rolled back by CAS.
  An ambiguous commit never authorizes a call. A stale completion is rejected.
  Only definite non-acceptance permits bounded retry; expired admissions and
  ambiguous delivery require review, never a repeated sanction. No exactly-once
  or process-crash guarantee follows from an in-memory test or clean MDBX reopen.

Claim and admission leases are 30 seconds; five claims exhaust an operation.
A temporary membership lookup failure can defer a still-live claim before
admission. It consumes an attempt, fences the old ticket and schedules the
same bounded backoff as proven non-acceptance. An admitted request cannot
be deferred this way.
Known non-acceptance backs off by powers of two seconds, honoring any longer
server delay. A maintenance turn checks at most 256 active users and one
bounded page each of answers and deletion work. Answers expire after 12
seconds; prompt cleanup is best effort. A lost edit is quarantined, not
reinterpreted as a failed human challenge. Indefinite pre-existing restrictions
are restored as indefinite; a prior expiry less than 60 seconds away is
allowed to elapse before removing the temporary restriction.
