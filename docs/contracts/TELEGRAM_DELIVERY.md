# Telegram delivery contract

**Semantic owner:** transport/delivery maintainers. **Status:** M2c-c implements
the merged storage-only reference delivery lifecycle. M3a adds the optional,
transport-neutral typed update boundary and routes accepted callbacks through
the existing keyed scheduler. M3b-a adds bounded request construction and
response interpretation through an injected HTTP boundary. PR #52 includes
the optional concrete kurlyk HTTP adapter; general worker/outbox
orchestration and method-specific retry evidence remain planned.

The [guardian protocol](GUARDIAN_PROTOCOL.md) extends these requests with
typed polling and moderation methods. Its external coordinator advances only
over completed work as specified in [ADR 0015](../adr/0015-guardian-polling.md).

The M3a boundary owns value-copied update DTOs, shape/size validation,
bot-scoped update deduplication, deterministic filters and middleware, and
explicit admission outcomes. It does not parse JSON, retain transport buffers,
call Telegram, create a second scheduler, or persist deduplication state.
Admission keeps a provisional in-flight reservation separate from bounded
completed history: a running update cannot be evicted by newer completions, and
failed runtime admission rolls back only its own reservation. A handler or
policy failure is observable but is not automatically retried by the router.
Authorization and stale-callback policies run inside the serialized callback
before the application handler. `Accepted` means that the callback was admitted
to the keyed runtime, not that authorization or handler execution succeeded.
`Headless` handlers receive no implicit UI or render work; interactive handlers
remain responsible for invoking the existing application/session contracts.

## Responsibilities

The pipeline has explicit boundaries:

1. **UpdateGateway** parses an inbound update, authenticates the bot boundary, validates size/shape, and normalizes Telegram identifiers.
2. **Conversation scheduler** serializes the derived `ConversationKey`; only stateless token syntax/integrity checks occur before it.
3. **ActionRouter/controller** loads current state inside the serialized boundary, validates expiry, conversation/message/user binding, revision policy and authorization, then transactionally applies the command.
4. **Render-intent store** commits the processed update, state transition, and durable need-to-render marker atomically.
5. **Renderer/Reconciler** consumes the committed intent, loads committed state, compares desired UI with the last applied revision, and plans transport-neutral effects; it does not execute handlers.
6. **Outbox** durably records planned effects in a second transaction and atomically marks or supersedes the render intent. A crash before this transaction leaves the intent eligible for reconciliation again.
7. **DeliveryWorker** executes Telegram HTTP requests, applies rate limits/backoff, and records outcomes with the current lease/fencing token.
8. **Acknowledgement/recovery** updates effect state and schedules review for uncertain results.

M3b-a adds an optional `imtg::telegram_transport` boundary with an injected
`IHttpTransport`. It constructs bounded authenticated form requests for
`sendMessage`, `editMessageText`, and `answerCallbackQuery`, classifies HTTP
client/server/429 responses, and exposes timeout/cancellation outcomes. The
boundary performs no storage work and does not retry a lost response. A
transport failure that may follow a sent request is `UnknownOutcome`.

An HTTP 2xx status is not success evidence by itself. The bounded JSON envelope
must have `ok=true` and the method-specific result: a positive `message_id` and
matching numeric `chat.id` for a send, the same chat/message identity for a
non-inline edit, or Boolean `true` for a callback answer. The confirmed message
identity is returned for send/edit acknowledgement. `ok=false` returns the
numeric `error_code` without exposing the untrusted description. Rate-limit
delay is read from `parameters.retry_after`, with a numeric `Retry-After` header
accepted only when coherent with it. Malformed, truncated, duplicate-key,
over-depth, wrong-scope, or contradictory evidence is `UnknownOutcome`.

The client accepts numeric chat identities and non-inline edits only; it does
not claim complete Bot API method coverage. Local byte limits are conservative
and distinct from Telegram's character limits. Form expansion is measured
before allocation. Tokens are restricted to a 1–20 digit, nonzero decimal bot
prefix, `:`, and a 1–256 byte ASCII alphanumeric/underscore/hyphen secret. This
local fail-closed URL grammar is not credential authentication. Unknown or
contradictory `HttpExchange` evidence never proves non-transmission; an adapter
may report `request_may_have_been_sent=false` only with positive evidence.

Applications must enforce response-body limits while receiving and bound their
HTTP adapter admission/cancellation lifecycle. This slice is synchronous and
does not add a worker, HTTP retry engine, or outbox state machine. The bounded
JSON parser uses a pinned private dependency; no JSON types or dependency
lookup escape into the installed public package.

`kurlyk` is an optional HTTP implementation dependency, not a core dependency.
Telegram's external API cannot provide exactly-once delivery without
corresponding guarantees, and arbitrary client idempotency keys must not be assumed.

### Optional outgoing kurlyk implementation

Enable `IMTG_BUILD_TELEGRAM`, `IMTG_BUILD_TELEGRAM_TRANSPORT` and
`IMTG_BUILD_TELEGRAM_KURLYK`. Include the standalone
`<imtg/telegram_transport/KurlykHttpTransport.hpp>` and link
`imtg::telegram_kurlyk`; an installed consumer requests the `telegram_kurlyk`
component. Neither the generic transport umbrella nor core includes this
implementation. Source integration uses the exact flat dependency pins in
[external](../../external/README.md). The pinned Kurlyk `v1.2.1` release
supplies the receive-memory bound, cancellation lifecycle and offline provider
resolution used by this adapter. Integration is not live HTTPS acceptance.

`KurlykHttpTransport` copies request data into an isolated kurlyk group and
always sets a positive `max_response_body_bytes`. It disables redirects,
automatic retry, streaming, verbose output and debug headers, while retaining
TLS verification. The body limit is enforced by kurlyk's libcurl write
callback before accumulation, not by truncating an already buffered response.
It does not bound kurlyk's header buffers or the entire process; the
application owns shared worker admission/concurrency policy. No second worker,
HTTP client implementation or logger interface is created.

The outgoing request-body bound defaults to 16 KiB and must be positive and
no greater than `LONG_MAX`. Construction rejects an unrepresentable bound:
the pinned kurlyk backend passes the body length to `CURLOPT_POSTFIELDSIZE`
as `long`. Every submitted body is checked against that bound before copying
or submission, so this conversion cannot truncate its size. Boundary tests
construct limits only; they do not allocate a `LONG_MAX`-sized payload.

The adapter translation unit disables kurlyk automatic initialization. The
application initializes the shared worker in asynchronous mode before calls,
keeps it progressing until all callers and pending cancellations finish, and
deinitializes it last. It may opt into kurlyk's own auto-initializer in its
application code instead; imtg neither installs one nor stops global networking.
Do not call this synchronous boundary from the kurlyk worker, or while holding
a storage transaction. Its callbacks capture owned completion state only.

Cancellation is checked before submission and during waiting. Cancellation or
deadline after admission queues cancellation of that call's group and returns
without waiting for worker quiescence. Late completion cannot access the
borrowed request/token or destroyed transport. Reclamation requires worker
progress; the timeout is not a promise to preempt another application's
blocking kurlyk callback. The upstream receive timeout is finite as well.
One call's cancellation cannot cancel another group's exchange.

Pre-cancellation, local rejection and explicit kurlyk admission rejection prove
non-transmission. Once submission starts, any exceptional/ambiguous failure
conservatively preserves `request_may_have_been_sent=true`. A lost response,
receive-limit abort or cancellation cannot undo a remote operation. HTTP 429
and other completed error statuses are returned as responses for the existing
Bot API interpreter; backend transport errors are typed failures without
backend text, URLs, tokens or payloads. The adapter never retries them.

On Windows the pinned kurlyk TLS implementation resolves an empty `ca_file`
to `curl-ca-bundle.crt` beside the executable. Provision and maintain an
appropriate PEM trust bundle there before enabling HTTPS. The pinned binary
siblings and imtg install do not supply it. Other platforms use the backend's
system trust configuration. Never disable peer/host verification as a
workaround. Current deterministic tests use plain HTTP loopback and establish
neither HTTPS trust deployment nor successful live Telegram delivery.

### Next-stage incoming webhook boundary

The optional general HTTP-server foundation is included in Kurlyk `v1.2.1`,
but it is not an imtg webhook implementation. Its bounded loopback listener and
abortive stop do not establish TLS/public deployment, durable intake or
Telegram update handling. A later imtg adapter must:

- authenticate `X-Telegram-Bot-Api-Secret-Token` before runtime admission;
- derive `bot_id` from trusted endpoint configuration, never incoming JSON;
- decode bounded JSON into the existing typed DTO/router and reuse the keyed
  runtime and deduplication, not create another scheduler;
- reject overload explicitly (for example HTTP 503), and ensure invalid
  secrets never reach runtime;
- make polling and webhook intake mutually exclusive for one bot;
- acknowledge with 2xx only after the declared responsibility boundary. A
  crash-surviving mode requires persisted inbox admission before the reply;
  successful RAM admission alone cannot promise survival after process loss.

Read-only `getWebhookInfo` is part of polling preflight, not a webhook
listener. Only validated webhook presence is returned, never the URL.
`setWebhook` and `deleteWebhook` remain deferred; no registration changes
or pending-update resets are implicit. Public HTTPS/TLS configuration belongs to the application
(direct TLS backend or reverse proxy). No durable inbox or webhook registration
is implemented in the current slice.

## Gateway and handler modes

The M3a gateway exposes one typed update router with filters, middleware,
deterministic priority and explicit admission outcomes. It currently supports
owned text messages, addressed or unaddressed bot commands, and callback
queries whose source chat/message and user identity are available. Inline
callback queries without an accessible chat/message are rejected as invalid;
edited messages, chat-member changes, join requests and payment updates are not
part of this boundary yet. The existing per-`ConversationKey` scheduler and
bounded queue remain the ownership boundary. A flood produces an observable
overload result (`QueueFull` or `Closed`) rather than unbounded memory growth.
The completed-history ring is allocated when the router is constructed;
completion reuses the admission node and performs no allocation. Failed
admission rolls back only a reservation owned by that call, never another
concurrent admission of the same identity.

For commands, `/start` is unaddressed and `/start@this_bot` is accepted only
when the router is configured with the trusted bot username. An addressed
command is rejected when the username is unavailable or does not match;
arbitrary `@mentions` are never silently stripped. Command tokens use the
lowercase ASCII alphabet, digits and underscore and are limited to Telegram's
32-character command boundary; target username tokens are validated separately
and bounded to the same maximum. Both are checked before routing. Exact callback-data routes
take precedence over wildcard callback routes, with registration order used for
ties.

Registration prepares callable owners before locking. Publication moves only
handles, including during vector growth. The first valid intake freezes the
shared middleware sequence; no policy target is copied when another is added.
Registration allocation failure may propagate, without publishing an entry or
destroying a user capture under the router mutex.

`UpdateRouter::close()` stops admission but does not join the runtime. Accepted
callbacks retain their bounded deduplication state and may finish after the
router object is destroyed; the owning application still must keep the runtime,
handler captures and outcome sink valid until `ReferenceRuntime::shutdown()`
completes. No callback is started after the runtime rejects admission. If the
runtime later enters fail-stop while an accepted callback is still queued, that
callback may be discarded without an outcome-sink completion: `Accepted` then
means admission to the runtime only, not execution or delivery. The router's
owned reservation token releases the in-flight identity when the discarded task
is destroyed, without fabricating a completed-history entry. The application
observes the corresponding `RuntimeFailure` from `shutdown()`/`failure_status()`
and is responsible for any recovery policy.

Handlers are either interactive or headless. Interactive handlers may use
session/FSM state and create a render intent. Headless handlers process
moderation, payment, background or administrative updates without creating a
screen, UI tree or `RenderIntent`. This avoids coupling anti-spam and payment
deadlines to UI work and does not introduce a second generic dispatcher.

Payment pre-checkout is an urgent typed update with an explicit deadline and
priority budget. It must not wait behind ordinary rendering work. The gateway
does not treat a user-supplied payload as payment proof; the commerce module
verifies the provider event and deduplicates the payment identity.

The M2c-b `OutboxEffect` remains the interaction-effect contract during this
migration. Moderation and commerce local state changes are transactional domain
writes, not new `EffectKind` values. A module may add a typed domain outbox or
adapter for its own external operation, but every category must specify its
own idempotency and `UnknownOutcome` proof without changing old logical slots.
The [guardian outbox adapter](GUARDIAN_MODERATION.md) uses this headless path;
its claim, admission and completion transactions never call the network.

Provider-neutral payment identities, webhook authentication, refunds,
`UnknownOutcome` recovery and merchant capability checks are defined in
[PAYMENTS.md](PAYMENTS.md). That contract is separate from Telegram update
authentication and does not make any provider adapter part of `imtg_core`.

## Effect state machine

The concrete states in `OutboxEffectState` are `Pending`,
`ClaimedBeforeDispatch`, `DispatchAdmitted`, `Succeeded`, `RetryableFailure`,
`UnknownOutcome`, `Failed`, and `Superseded`. The earlier design terms
`InFlight` and `Applied` mean the claimed/admitted states and `Succeeded`,
respectively; they are not a second state machine. Desired and confirmed
applied revisions remain separate.

`IOutboxRepository` borrows a read-write transaction for each mutation and
never commits it. Candidate rows are usable only after `Committed`. Every
delivery mutation returning an error rolls the borrowed transaction back;
allocation exceptions propagate. The owner must roll back any still-active
transaction during unwinding. The reference `OutboxRepository` also rolls
back on exceptions escaping any mutation, including effect creation and
result construction. This discards the entire transaction, not just the
last write. It does not cover argument construction before the call or
subsequent caller code. Do not assume that custom repositories provide
this extra protection.
Instances may be shared, but transactions stay on their owning thread.

The dispatch sequence is strict:

1. Claim an effect in a short transaction and confirm commit.
2. Stage `DispatchAdmitted` in a separate transaction and confirm commit.
3. Only then call the external adapter, outside storage.
4. Record its outcome in a new, fenced transaction.

`mark_dispatch_admitted()` also re-reads the existing render intent, session,
and desired-generation marker, watches those rows, and atomically acquires a
conversation-scoped target reservation. An effect whose session revision is no
longer current is rejected before admission. At most one effect can be
admitted for one `LT1` target.
An expired admitted claim becomes `UnknownOutcome`, not claimable work, and
keeps that reservation. A different effect cannot bypass it using another
intent, token, or effect ID. Confirmed success, proven non-acceptance, or an
explicit terminal/retry/supersession policy releases it atomically with the
effect transition. Explicitly abandoning an uncertain operation accepts the
risk of late remote execution; it does not cancel that operation.

All delivery writes watch authoritative applied-target state. Claims,
admission, renewal, and success reject obsolete desired/applied revisions;
unadmitted obsolete work found by a scan becomes `Failed` without dispatch.
Success atomically writes `Succeeded`, the monotonic applied revision,
last-confirmed effect, and any confirmed physical identity. Delete success
clears the physical mapping. TX2 planning does not advance applied state.
Duplicate success is unchanged only after a fresh read supplies the current
row revision and matching token; an old completion never overwrites new state.

The reference repository scans by stable effect ID with a nonzero page bound,
examination budget, and opaque exclusive continuation. A full pass follows
cursors and then restarts from the beginning. It defaults to eight claims per
effect; lease recovery consumes this budget even if no HTTP call occurred.
Definite non-acceptance at the budget limit, or exhausted unadmitted work,
becomes `Failed`. Unknown work never becomes retryable merely because a budget
or lease expired. Tokens and attempt counters cannot wrap. The durable adapter
will supply the due-index performance model; reference transaction creation
still copies an in-memory snapshot.

`resolve_unknown_success()` is the only success path for an expired or otherwise
`UnknownOutcome` effect. Its typed evidence must name the exact effect, claim
token, observed effect-row revision, observed applied-target row revision, and
LT1 target; the repository verifies the persisted DT1 owner and monotonic
`AppliedTargetState` before atomically
recording `Succeeded`. It never invokes the transport or treats a timeout,
lease expiry, or `DispatchAdmitted` marker as success. A same-revision
independent `Always` intent may update its own confirmed physical mapping, but
an ordinary state-change effect cannot overwrite another effect already
confirmed at that revision.

`retry_unknown_effect(..., safe_repeat_proof, ...)` requires the caller's
explicit assertion of method-specific idempotency or authoritative lookup
evidence. The repository cannot verify external proof. A lost response,
elapsed lease, or an HTTP timeout is not that proof. M3 must validate and audit
it; M2c-c does not invent universal idempotency for Telegram operations.

### Commit and shutdown recovery

`RejectedConflict` and `Failed` publish none of the staged records. Discard the
candidate revision and re-read before retrying. After `Unknown`, do not roll
back, replay a callback, or dispatch from the uncertain result. Read the
authoritative effect and target evidence in a fresh transaction, comparing
the exact immutable slot/payload/version/digest, token, revision and state.
Changed evidence is inconclusive. An observed admitted marker after Unknown
is conservatively uncertain even if the process may have stopped before HTTP.
An unchanged pre-marker row can be admitted only through a new confirmed
transaction while its claim is live; an expired pre-marker row can be reclaimed.
After an uncertain acknowledgement, `Succeeded` and matching applied-target
evidence establish storage publication, not permission for another remote call.

Shutdown of this storage-only slice performs no I/O and does not auto-release
claims. Pending effects remain pending; expired pre-dispatch claims can be
reclaimed; admitted effects preserve uncertainty. Actual intake/drain/callback
coordination is an M3 worker responsibility. Reconstructing repositories over
one in-memory backend tests these logical states, not process-crash durability.

Retrying `sendMessage` after a lost response can create a duplicate because Telegram may have accepted the first request and offers no arbitrary application idempotency key. New-message recovery therefore enters `UnknownOutcome` immediately after response loss; bounded retries apply only to proven non-acceptance or safe-repeat evidence. It must not claim exactly-once. Editing a known message is safer only under a method-specific policy: retry the same edit with the known message identity, tolerate an already-applied result where detectable, and mark `UnknownOutcome` when message existence or content cannot be established. Repeated sends may require an application-level deduplication marker in content or a manual recovery policy, not an invented Telegram guarantee.

### M2c-c failure-injection evidence

The active `CHECK` cases in `tests/outbox_delivery_tests.cpp` cover:

| Boundary | Required reference result |
| --- | --- |
| Two claims or two target admissions from one snapshot | One commit wins; the competing commit conflicts |
| Lease renewal/expiry before admission | Higher-token reclaim; old token cannot admit/acknowledge |
| Crash/stop after the committed marker | Expiry changes to Unknown; the target remains reserved |
| Claim, marker, or acknowledgement commit Failed/Unknown-before/Unknown-after | Fresh reads distinguish publication; no uncertain marker authorizes a fake transport call |
| Storage write failure during marker or any acknowledgement write | Borrowed transaction rolls back; no leaked reservation or partial applied evidence |
| Target revision changes after staging | Watched target rejects commit; obsolete work cannot dispatch |
| Response loss after confirmed admission | Unknown is not re-claimed or blindly retried |
| Duplicate or late success; explicit supersession | Idempotent current row; stale completion cannot replace newer applied evidence |
| Retry budget, token exhaustion, bounded scan | Terminal exhausted work, no wrap, bounded progress |
| Separate bots/chats with the same logical slot | Independent canonical target reservations |
| Stop with pending/unadmitted/admitted work | Pending retained, unadmitted reclaimable, admitted uncertain |

The suite uses a fake call counter at the confirmed admission boundary. It is
not a real transport integration, worker shutdown test, or durability proof.

## Failure example

After transaction 1 commits a session transition and render intent, the process may crash before reconciliation; startup finds the unconsumed intent and safely plans the effect. After the outbox transaction commits, the worker may send `sendMessage` and lose the HTTP response. The effect becomes `UnknownOutcome`, not immediately `Pending` again. Telegram Bot API has no universal operation that reads an arbitrary message by `(chat_id, message_id)`, and a lost send response may not provide a message ID at all. Recovery may use only capabilities confirmed for that method/update, application-visible follow-up evidence, or manual policy; it must not assume generic message lookup. If acceptance cannot be distinguished, the runtime records the uncertainty and avoids unbounded duplicate sends. A later UI revision may supersede desired state, but the technical journal retains the original outcome.

**Verification:** fake transport tests for inbound validation, authorization, send/edit/retry, 429/backoff, uncertain outcomes, revision races, duplicate prevention policy, malformed callbacks, and shutdown with pending outbox records. **Dependencies:** UI/actions, sessions, storage/outbox, and verified official Telegram API limits.
