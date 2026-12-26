# ADR 0016: fenced headless moderation on existing storage

**Status:** proposed for guardian B. **Owners:** moderation and storage.
**Review trigger:** new action categories, multiple bots per process, new
Telegram permissions or a change to the storage profile.

A join has no UI session or render intent. The UI OutboxRepository admits
only session-fenced LT1 effects. Inventing an intent to authorize a ban or
adding arbitrary UI EffectKind values would defeat those invariants.
Use the [headless exception in ADR 0006](0006-headless-routing-and-application-composition.md):
a typed moderation adapter over the existing transactional outbox namespace,
OutboxEffectState and ClaimToken. No second scheduler or database. Publish
domain state, decision journal, deduplication and pending operation in one
UnitOfWork. Claims and dispatch admission commit separately. Render a
deterministic request from the fenced challenge snapshot; never persist
closures, credentials or callback signing keys. No network inside a transaction.

Use the independent `storage/delivery.hpp` for ClaimToken, OutboxEffectState
and lease eligibility. The UI outbox and moderation both reclaim an expired
preflight and quarantine an expired admission. They do not share reservation
identity, clocks, acknowledgement, retry proofs or policy checks. A shared
repository or callback runner would erase those distinctions. Moderation
headers cannot transitively import sessions, UI, runtime or HTTP.

Use an authenticated, position-only keyboard after the initial send returns
the physical message identity. This costs one edit but avoids signing tokens
before the destination is known. A fixed, precomposed NFC vocabulary avoids
accepting or normalizing arbitrary text at the trust boundary. OpenSSL supplies
CSPRNG and HMAC; the optional component alone needs the crypto library.

One operation per challenge may be live. A committed dispatch that loses its
response cannot be resubmitted merely because its lease expired. Keep the
subject reserved for explicit inspection. A later administrator may supersede
a pending decision, not retract an already admitted network call. The same
distinction applies to earlier remote administrator actions. See the
[storage and recovery contract](../contracts/GUARDIAN_MODERATION.md).

Local retirement is not proof of network completion. Reserve the exact
challenge admission in the shared scoped repository before commit and drop
it on admission failure or physical completion. A short local mutex protects
only the registry. Operator quiescence is still mandatory across restarts
and process boundaries. No lease extends remote authority.

Use an exact per-subject replay ring, not an update watermark: keyed handlers
can finish across a gap. Use reusable auxiliary slots with persisted rotating
cursors, not first-page retries or an additional scheduler. A generation
change never repurposes an admitted operation. Lack of a trusted Telegram
actor for a ban is a reason to wait for finite expiry or verified operator
evidence. The safety checks take priority over availability. Bound the work
per caller turn; report saturation rather than claiming automatic protection.
