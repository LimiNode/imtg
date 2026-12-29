# First application trials: API audit

**Offline engineering observations, not live feedback.** Three source-only
applications exercise the current library with a real C++17 transport
boundary and deterministic fake HTTP responses. The private-chat trial
guide is [here](../../examples/REFERENCE_APPS.md); use the separate
[Guardian protocol](../../examples/guardian-bot/TRIAL.md) for moderation.

## What an application still has to write

Count physical lines in the tracked `.cpp` and `.hpp` files under each
example at `22b5d32`, including blanks, comments and includes; exclude
`offline_tests.cpp`, `FakeHttp.hpp`, build glue, launchers and documentation.
The second measure drops blank and full-line `//` comment lines. Use these
as scope indicators, not comparisons with a different library or estimates
of the minimum possible program.

| Example | Own lines | Without blanks / line comments | Additional source shared with other examples | Own test lines |
| --- | ---: | ---: | ---: | ---: |
| Echo | 73 | 61 | 162 (host) | 48 |
| Counter / Menu | 660 | 565 | 330 (host, storage, projection) | 266 |
| Notification | 332 | 297 | 255 (host and storage) | 173 |

Shared files are counted once per dependent example, **not** per binary
in the repository total. The host consists of `bot.hpp/.cpp`. Storage
adds `database.hpp` and `checked.hpp`. Only Counter consumes the current
75-line inline projection. The common fake is another 38 test lines.
A quick recount on a Unix checkout:

```sh
git ls-files 'examples/*-bot/*.cpp' 'examples/*-bot/*.hpp' 'examples/support/*' | grep -Ev 'guardian-bot|offline_tests|FakeHttp' | xargs wc -l
```

## Where the lines went

1. **Echo.** The reply policy fits in a 25-line header. Its host still
   constructs a clock, an unused action codec and registry, a reference
   runtime, transport and poller, then interprets poll results and drains.
   The unused PlainTokenCodec never emits external buttons. This is friction
   even for a bot that has no UI. A future narrow composition function
   should preserve explicit stop, error, poll offset and admission semantics.
2. **Counter.** Model, navigation and render occupy 90 lines. The remaining
   570 are the host (68), binding/codec (139), application/transaction
   boundary (234) and reconciliation/delivery (129). A button describes
   desired state; its synchronous return is **not** a later click. Mutating
   a model during rendering would repeat changes after a restart. Typed
   actions and FSM transitions belong in the update path. This is why the
   application cannot use `if (ui.button(...)) ++state.value` as written.
3. **Storage.** `AtomicUpdateProcessor::process` owns TX1 and has no place
   for a caller-owned model write. Using screen names or pending input
   for the count would corrupt their semantics. Counter therefore composes
   deduplication, CAS model save, FSM, session and intent in one UnitOfWork.
   Evaluate a borrowed-transaction variant after another interactive use
   case. It must retain rollback, replay and uncertain-commit behavior.
4. **Publishing.** The app must repeat reconciliation fields in both input
   and context and bind immutable view bytes to the physical target. There
   is no packaged UiTree-to-Telegram projection. The example accepts a
   small validated subset; investigate a shared builder from a checked
   planning snapshot rather than weakening mandatory watches. A second
   layout, stale callback handling and message deletion are useful next
   UX tests. No HTTP or Telegram JSON encoder is duplicated here.
5. **Headless delivery.** Notifications share the clock, eligibility,
   bounded transport and storage interfaces, but do not have a canonical
   conversation, session revision or render intent. The 266-line queue
   includes its own stable event and retry semantics. A future shared helper
   would need evidence from a second caller for the same retry, ordering
   and retention rules. Do not promote this small CLI to a generic scheduler.

## Unanswered until a real trial

Check keyboard redraw stability, navigation after resume, perceived delay
between a click, spinner stop and visible edit, and clarity of denial and
operator diagnostics. The present stop-on-gap Counter policy can stall
unrelated users; Echo has no durable offset ledger; the notification sender
is intentionally exclusive. No timing, throughput, provider release, or
operational acceptance follows from deterministic tests.
