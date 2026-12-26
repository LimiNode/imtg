# Guardian moderation contract

**Owner:** optional moderation module. **Status:** Draft B, offline.
See [ADR 0016](../adr/0016-guardian-domain-outbox.md). Enable
`IMTG_BUILD_MODERATION` and `IMTG_BUILD_TELEGRAM`; use
`<imtg/moderation.hpp>` and `imtg::moderation` (installed component
`moderation`). No HTTP client or storage engine is required to link it.

## Corrective boundaries

A ban for **Remove** is always finite, for a supergroup only. Freeze an
absolute five-minute deadline when planning it. Never send it with less
than 60 seconds remaining. Telegram treats periods shorter than 30 seconds or
longer than 366 days as permanent. The margin assumes a synchronized host and
bounded transport, not remote conditional mutation. Permanent Ban requires a
separate explicit policy. A failed Ban does not remove a confirmed restriction.
Do not escalate an existing administrator restriction into a ban.

Unban uses only_if_banned. Recheck the subject and rights immediately before
dispatch. A different or indefinite ban, loss of bot rights, a lost reply,
permanent rejection or exhausted compensation budget must not become an
implicit release. A matching timestamp alone is not authorship. Require a
matching actor observation or explicit external verification before lifting
a ban. Uncertain actions and failed cleanup reserve the subject until an
auditable operator decision. A policy change alone never proves cleanup.

Count the response interval from the first confirmed keyboard edit, never from
creation, claim, preflight or Send. Sign the immutable delivery/contact bound
and configured interval before the edit; check the resulting response deadline
on every callback. A later generation never renews it. Stop without a negative
verdict if delivery fails, the deadline is missed, a required follow-up edit
is not visible, or the full interval no longer fits. Restore any confirmed
temporary restriction. The private contact ends five minutes after the request;
this is an upper bound, not a guarantee of reachability.

New service and member updates for the same observed join coalesce. A
departure, later application or fresh entry invalidates old interactive and
sanction work. Keep admitted or uncertain work for manual verification;
never apply a delayed sanction to a later generation. No Telegram request
ID or remote compare-and-set is inferred from local observation.

Record a per-update, per-subject decision before ACK, including skips and
overload. Keep a bounded replay window rather than writing one new key for
every rejected newcomer. Only an observed decision is a duplicate. Missing
evidence outside the horizon cannot authorize a fresh action. Saturation
counts unprotected arrivals and may escalate to manual review; neither
mode implements an automatic raid ban.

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
| event_journal | window / user | Fixed-window admission counter, paired notice fence after observed request acceptance |
| event_journal | replay, group / slot | GR1 big-endian ledger: high ID, activity, epoch, 2048 primary subjects (zero = gap); additional subjects for the same ID in a bounded slot |
| event_journal | journal / slot | Last 4096 sequence-numbered events; actor, challenge, operation and operator evidence reference, never chat history |
| event_journal | counters, queue / kind, prune / kind, prune:next | Saturating totals, round-robin auxiliary slots, exclusive retention cursors and next kind after a budget stop |
| outbox | work / id | One challenge-owned operation, with revision, lifecycle, attempt, token, lease and next due time |
| outbox | slot / kind / index | 256 reusable answer slots and 256 cleanup slots; full admission increments a loss counter |

GM1 is an unreleased private draft. Use a fresh test database. Pre-corrective
policy and challenge tuples lack safety evidence and fail closed; they must not
be silently upgraded or discarded with outstanding remote effects. IMR1, IMS1
and the underlying storage profile have not changed.

The replay horizon is the last 2048 update IDs per scope. The service records
each subject independently, including coalesced arrivals, denials, stale events,
dry runs and saturation. A lower ID inside a gap is eligible, not a duplicate.
Outside the horizon return ExpiredAction for owner inspection, not implicit ACK.
After seven days without new scoped decisions a new epoch is allowed; Telegram
retains updates for at most a day. This is not deduplication for unbounded
historical imports. See [getUpdates and Update](https://core.telegram.org/bots/api#update).
Transient lookup or commit failure is not an intentional skip. The caller must
retry a failed transaction; after Unknown re-read authoritative evidence first.
Never authorize HTTP from an unconfirmed admission.

Use `processed(update, user, now)` before mutable or expensive rights checks.
This read-only probe never reserves a slot. The service rechecks the same
identity in the transaction that commits the decision. The ledger proves
processing of an identity, not its original Disposition. Missing evidence
outside the replay horizon is an `ExpiredAction` barrier: stop the ordered
polling prefix for inspection rather than retrying forever or acknowledging.
For a group message
track up to 100 subjects independently. If the owner cannot start more
lookups within its intake budget, `Arrival::preflight_limited` records
AtCapacity for otherwise eligible arrivals before any permissions are used.
It cannot authorize a sanction, grant trust or claim a successful lookup.

ObserveOnly counts AtCapacity/RateLimited and unprotected post-join arrivals.
ManualReview also journals the subject for the operator. Neither denies a
pending application nor claims a participant was restricted atomically.
A second post-join notice with the same Telegram timestamp coalesces while
the reservation is live. When a join retires a pending application (e.g.
manual approval), retain that observation in the existing admission window
for at least the maximum delivery time (240 s). A confirmed Guardian approval
also stores the request date and ID plus a pending confirmation timestamp
(an optional sixth window field). The next join in that interval consumes
it, recording the observed date for the paired notice. This works even with
zero trust TTL and across service restarts. A new request or observed subsequent
departure clears it, even in the same second. This is not a permanent
membership registry. A distinct request ID means a distinct **update** ID
only. The source update and random challenge identify the observed attempt;
keyboard generation, work token and storage revision have independent roles.

Maintenance rotates answer and cleanup positions independently of active users.
A turn examines at most eight returned rows each for terminal history, trust
and admission windows (or the smaller caller limit). Terminal challenges and
their work are collectible after one day, never while active, admitted,
uncertain, under review or referenced by cleanup. Expired grants, revocations
and elapsed admission windows are collectible. MDBX charges physical records
(including tombstones), bytes and probes across the entire transaction.
Retention requires `scan_range_page`. For each scoped kind, seek strictly
after its saved key (initially the kind prefix) through that prefix plus
one byte FF, inclusive. All valid suffixes start with an ASCII hexadecimal
or decimal digit. An adjacent kind, bot or chat cannot consume the range's
row or byte allowance. The boundary check still consumes a probe.
On a physical stop, persist the last examined key in scope even when no
record was returned. Start the next turn with the next kind. If the remaining
budget cannot start a later kind, resume that kind first next time. Refusal
on the first kind without cursor progress is an error, never end of range.
This does not bound file size or elapsed time. Track storage and export the
audit trail before rollover.

## Offline recovery

Inspect `recovery()` with the correct authenticated bot and target chat. The
static `NewcomerVerificationService::resolve` accepts this repository directly;
offline operators do not need a token, callback signing key, renderer or RNG.
The snapshot includes subject, challenge, last confirmed operation, token, work
revision and challenge revision. Inspection and resolution both check
the active owner, the stored cross-row revision and recovery lifecycle.
Inconsistent evidence is a storage error, not permission to repair.
Journal entries are ordered, not proof of
remote success. An application must separately authorize the local operator,
verify current membership and provenance, and supply a nonzero audit reference.
The owner must stop intake and drain every external operation before offline
resolution. All live services in a scope must share one repository. Its local
admission registry rejects resolution for that challenge even if a concurrent
retirement or lease timeout already marked it Unknown. Call complete only
after the physical request ends, including cancellation or a lost reply.
An exact, late completion clears local ownership but cannot undo retirement.
An abandoned ticket requires a fully drained restart. Neither another
repository nor a second process observes this local fence. Never open either
as an alternative to draining the owner. After an ambiguous commit,
inspect again; do not assume the previous fence is valid.

VerifiedObsolete retires work without declaring success or granting trust.
VerifiedRestriction and VerifiedRemoval only plan a compensating Restore or
Unban for the same non-obsolete subject generation. Each requires a new
claim, fresh permission and target checks and a committed admission. Never
repeat an ambiguous Send, Ban, Decline or Approve. Nor can a guessed timestamp,
new policy or operator shortcut grant trust. If external evidence is unclear,
retain the reservation for review.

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
  rejected / exhausted compensation -> ReviewRequired -> verified operator decision
  undelivered challenge -> Undelivered or ReleasePlanned, never a failed human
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
  choice or reset position, bot/chat/user/message, source update, delivery
  bound and response interval with
  HMAC-SHA-256 (128-bit tag). Use constant-time tag comparison. Identity is
  numeric, never derived from a displayed name. Reject stale, expired,
  malformed or foreign clicks without changing progress. A reset changes the
  keyboard generation but not attempts, visibility or expiry. Answer even
  rejected queries subject to the capacity bound. Keep the signing key across restarts.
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

Claim and admission leases are 30 seconds. A claim reserves one of five
attempts. An expired pre-dispatch lease renews that reservation with a higher
token; expiration after dispatch still quarantines the effect. A turn ending
without an external attempt releases the reservation via `yield_claim`, fences
the old ticket and delays eligibility by one second. After admission only
the owner that never invoked the transport may report `NotStarted`. Neither
local cancellation nor scheduler yield proves non-acceptance after I/O.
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
