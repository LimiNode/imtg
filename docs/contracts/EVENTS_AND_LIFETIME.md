# Events and lifetime contract

**Semantic owner:** runtime maintainers. **Status:** contract-only.

## Delivery and ownership

Typed events carry value-owned DTOs or explicitly immutable shared payloads. Synchronous delivery is bounded to the current dispatch scope; deferred delivery transfers ownership into a bounded queue. A subscription handle removes a handler from future selection, but removal is not a join: an already-running callback may still be executing.

Removing a callback detaches its owned entry while holding the dispatcher mutex,
then releases the entry outside that mutex. Destructors of callback captures may
therefore remove other subscriptions without lock reentrancy. Already-selected
publications retain their own entry references until delivery finishes.
`close_and_wait()` includes both publication ownership and detached-capture
destruction in its quiescence boundary. Waiting on the same dispatcher from a
callback, its error sink, or its capture cleanup returns `InvalidState` rather
than waiting for the caller's own work. Admission is still closed on rejection.
Subscription preparation and vector-growth exceptions also release the
unregistered callback outside the mutex. Callers provide quiescence for their
own concurrent subscription attempts; rejected callbacks were never admitted
and are not covered by the dispatcher's registered-callback drain guarantee.

`ActionContext::dispatch()` denotes the synchronous transactional command path defined by the storage contract. EventBus publication denotes notification/fan-out and may be asynchronous or non-persistent. A required state transition, processed-update decision, render intent, or delivery request must not depend solely on EventBus delivery.

The event endpoint therefore has three distinct states:

1. **Closed for admission:** no new callbacks are selected.
2. **Quiescing:** in-flight callbacks finish cooperatively or are cancelled at documented cancellation points.
3. **Drained:** the worker has observed zero in-flight callbacks and the owner may destroy handler state.

`event-hub-cpp::EventEndpoint::close()` is treated as the first state only; imtg must not infer that it waits for callbacks. A lifetime guard (for example, a shared cancellation/validity token) prevents a callback from dereferencing an owner that has begun shutdown. The owner remains alive until the runtime reaches `Drained`, or the callback is guaranteed not to access it.

Callbacks may borrow an `ActionContext` or event payload only for the call. Deferred handlers receive owned values. User code may not be forcibly terminated: cancellation is cooperative, and a timeout marks the work failed/abandoned while the worker continues to protect memory safety.

## Shutdown and workers

Shutdown stops intake, closes queues, and rejects new deferred work. A shutdown requested from a worker callback is recorded and signalled to the coordinator; the callback does not synchronously join its own worker. The coordinator drains permitted callbacks, waits for quiescence, cancels queued work, flushes durable journal/outbox state where possible, then destroys subscriptions, workers, and owner objects in that order. If a deadline expires, the process retains an explicit incomplete-shutdown diagnostic; it does not pretend arbitrary user code stopped.

Queues have fixed capacity and a documented backpressure policy: reject low-priority events, coalesce eligible UI refreshes, or apply bounded retry. Event cycles are detected by dispatch depth, event budget, or both. Exceeding the budget stops the chain and records an error rather than spinning indefinitely.

Exceptions are caught at the dispatcher boundary, associated with the event/subscription, and sent to the technical journal. One handler failure does not invoke unrelated handlers unless the event policy says the transaction must abort. Transactional state, render intents, and later outbox effects follow the storage contract.

M1d's `NotificationDispatcher` is the reference implementation of this boundary. It has no `event-hub-cpp` dependency; a future adapter may map the same semantics after review. Nested publication tracks per-thread publication depth and rejects recursive delivery beyond a fixed bound; callback failures are reported to an injectable error sink. `close_and_wait()` tracks active publication scopes separately from selected callbacks, rejects self-wait from either a callback or its error sink, and waits until both callbacks and error reporting have completed; callbacks already selected by the current publication are allowed to finish. `ReferenceRuntime` uses a bounded worker pool with per-`ConversationKey` serial mailboxes and global/per-key admission limits. Admission rollback is transactional under the runtime mutex and never removes an earlier accepted task when a later insertion fails. `request_shutdown()` closes intake and drains queued work; a callback may request it, but only an external coordinator completes joins. If an internal requeue allocation fails, the runtime enters an observable allocation-safe fail-stop state: accepted queued work is counted as discarded, new submissions are rejected, and `shutdown()` returns a `RuntimeFailure`. Destruction is an external-owner operation: the runtime must be destroyed from a non-worker thread after shutdown; destruction from a callback is unsupported and rejected by the ownership contract.

Callback targets are prepared before taking the mailbox mutex. Admission
transfers only an owning pointer; rollback never releases the target under
that mutex. A failed requeue extracts the mailbox without allocating, publishes
failure and discard counts, and retires its contents on the worker after
unlocking. Workers may request shutdown from capture destructors. External
shutdown joins them through retirement; callers must separately quiesce their
own concurrent submissions, including rejected callbacks.

## Internal diagnostics

LogIt++ is a required implementation dependency, not a public API dependency.
Runtime `.cpp` code records startup failure, rejected admission, task failure,
fail-stop and completed/rejected shutdown. Router `.cpp` code records admission
outcomes and intake closure. Calls occur outside imtg mutexes and catch logger
failures without changing task results or observer delivery. Records contain
only fixed event codes and enum codes; payloads, identifiers, tokens and
`Error::message` are excluded. The application may add its own LogIt++ context;
it is responsible for sanitizing that context and any formatter/backend.

`ReferenceRuntime::ErrorFunction` and `UpdateRouter::OutcomeSink` remain
notification channels. Router handler/policy errors are logged once by the
runtime when their callback returns an error; no automatic observer adapter
repeats them. Applications that additionally log observers own that duplication.

The application configures LogIt++ backends, bounded queue capacity and a
non-waiting drop policy before starting imtg, avoids blocking/reentrant lifecycle
backends on workers, then flushes/shuts down LogIt++ only after imtg quiesces.
imtg never calls `LOGIT_SHUTDOWN()`, changes global backend/queue settings, or
adds its own logging queue or formatter. Catching exceptions does not make a
blocking backend non-blocking. See [ADR 0012](../adr/0012-optional-logit-diagnostics.md).

**Verification:** tests for removal versus in-flight completion, lifetime guards, cancellation points, self-requested shutdown, worker drain/destruction ordering, bounded queues/backpressure, cycle limits, exception isolation, and restart with deferred work. **Dependencies:** event-hub integration review, scheduler, storage/outbox, and technical journal.
