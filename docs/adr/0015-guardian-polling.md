# ADR 0015: headless polling with completed-prefix acknowledgement

**Status:** proposed for the M3 guardian slice. **Owner:** gateway.
**Review trigger:** webhook, durable inbox or urgent-lane support.

The normalized M3a router has a bounded process-local completion history.
Invoked handlers enter that history even on failure. Using its admission
result to advance a [polling offset](https://core.telegram.org/bots/api#getupdates)
would discard uncommitted domain work. Instead, submit typed owned updates
directly through the same ReferenceRuntime callback admission. This is a
headless polling consumer, not a second scheduler or a replacement for UI
routing. Serialization uses the Telegram message chat (the user's private
chat for a private callback); domain CAS still fences cross-chat work.

The external owner runs one bounded request/turn at a time, outside workers.
Only a contiguous prefix of handled or deliberately unsupported updates is
acknowledged on the next request. Later successful work can be replayed after
a gap, including after process loss; handlers need durable idempotency.
A failed task blocks later work on its key in this batch but unrelated keys
can run. Draining accepted callbacks also covers discard and exceptions.
Cancellation stops intake; it does not forcibly interrupt a handler.

Back off on read failures and overload, honor retry_after, stop on permanent
configuration/authentication errors. Reset the offset after a confirmed empty
batch to allow Telegram's random ID after a week of inactivity. Polling and
a registered webhook are mutually exclusive. This MVP neither schedules
payment deadlines nor claims the urgent mixed-workload lane in ADR 0006.
A separate bot deployment and short bounded polling avoid mixing unrelated
interactive workloads. Webhooks still require their own durable ACK contract.
