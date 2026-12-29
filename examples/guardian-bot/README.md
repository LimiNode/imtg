# guardian-bot: reference profile for isolated trials

One process, one dedicated bot and one explicitly configured group. No
webhook, second scheduler, third-party callback handler or general chat
history. **Not live accepted.** This is a demonstration of the
[protocol](../../docs/contracts/GUARDIAN_PROTOCOL.md) and
[moderation](../../docs/contracts/GUARDIAN_MODERATION.md) contracts.
Fixed-position automation is discouraged; the puzzle does not prove humanity.

Start with the [operator runbook](TRIAL.md): exact MinGW, MSVC and Linux
steps, [PowerShell launcher](Start-Guardian.ps1), preflight, L0/L1 ceilings,
L2 cases TG-01 to TG-14, observation and shutdown. The default executable
mode permits status but not enforcement. Real polling consumes events.

## Build and test without Telegram

Use C++17, Ninja, CMake 3.21+, OpenSSL and libcurl as described in the
[dependency guide](../../external/README.md). From a clean checkout:

```sh
git submodule update --init
cmake -S . -B build/guardian -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DIMTG_BUILD_TELEGRAM=ON -DIMTG_BUILD_TELEGRAM_TRANSPORT=ON \
  -DIMTG_BUILD_TELEGRAM_KURLYK=ON -DKURLYK_ALLOW_DOWNLOADS=OFF \
  -DIMTG_BUILD_MDBX=ON -DIMTG_BUILD_MODERATION=ON \
  -DIMTG_BUILD_GUARDIAN_BOT=ON -DBUILD_TESTING=ON
cmake --build build/guardian
ctest --test-dir build/guardian --output-on-failure
```

The example is source-only. The fake HTTP acceptance executable uses a
synthetic token and test clock. CI never starts a configured bot.
With MDBX enabled the same test closes the database between the first
accepted click and the next keyboard edit. It restarts with a different
default preset, replays both events, and completes the persisted challenge
without duplicating a prompt or callback answer.
When the executable is enabled, a separate startup test clears the guardian
environment and checks the diagnostic before I/O. A second test runs the
real CLI against a fresh MDBX fixture without credentials, rejects stale
fences and verifies the journal after reopen.

## Deployment gate (separate authorization required)

Use a dedicated non-production test bot and isolated test supergroup only
after review. Disable any webhook separately and ensure no competing poller.
The bot needs administrator status: invite users for requests, restrict
members for post-join, both for the combined profile. Ensure it can delete
its own prompts. The human issuing commands must hold both rights. No other bot or application
may share the command or callback namespace. On Windows provision a current
PEM trust bundle as `curl-ca-bundle.crt` beside the executable. Never disable
TLS checks. Enable UTF-8 output for localized prompts.

| Environment variable | Required value |
|---|---|
| GUARDIAN_BOT_TOKEN | BotFather credential, supplied privately at launch |
| GUARDIAN_BOT_ID | Independently verified numeric bot ID |
| GUARDIAN_OPERATOR_ID | Human recovery administrator with both invite and restriction rights |
| GUARDIAN_TRIAL | L0 (default), L1 observe, or separately authorized L2 |
| GUARDIAN_METRICS | Local aggregate diagnostics: off (default) or on |
| GUARDIAN_SIGNING_KEY | Separate random 32-byte secret encoded as 64 hex digits, stable across restarts |
| GUARDIAN_CHAT_ID | Negative numeric chat ID, not a username |
| GUARDIAN_DATABASE | Private writable MDBX file path, parent directory already present |
| GUARDIAN_MDBX_MAX_MIB | Optional decimal mapping ceiling in MiB, at least 16, subject to process and native limits |
| GUARDIAN_PRESET | Optional initial policy: digits (default), word, both |
| GUARDIAN_LOCALE | Optional initial policy: en (default), ru |
| GUARDIAN_MODE | Optional initial policy: both (default), request, post |
| GUARDIAN_OVERLOAD | Initial saturation policy: observe (default), manual |
| GUARDIAN_RESET | Offer an authenticated reset: off (default), on |
| GUARDIAN_DELIVERY_TIMEOUT | 5–240 seconds to display a challenge, default 30 |

Keep secrets outside source control, shell history, diagnostics and CI. The
database includes subject IDs, progress, layout, permissions and audit data.
Limit filesystem access and arrange retention and backups. Losing the key
invalidates outstanding buttons. Only a new scope is initialized from the
environment. Restart never resets an existing policy or clears prior work.

Set the ceiling before first creation only when the deployment has an
explicit capacity plan. The profile uses 16 KiB pages, a 1 MiB starting file
and 16 MiB growth steps. Without an override the backend uses native sizing
for a new store and preserves stored geometry on reopen. A conflicting
override fails startup; it does not shrink the database. Offline tools use
the existing geometry. The ceiling is neither a resident-memory estimate
nor a limit on the combined size of backups and auxiliary files.

## Control and recovery

The initial policy is disabled and dry-run. Each trial file is bound to
one level, bot and supergroup. Do not reuse a pre-trial database. L0 permits
status only, L1 also permits enabling/disabling observation and keeping
dry-run on. Only L2 permits the other commands and moderation delivery.
Only a currently verified human
administrator with both invite and restriction privileges can issue commands.
Use `/guardian_status`, `/guardian_enable`, `/guardian_disable`,
`/guardian_dry_run on|off`, `/guardian_trust USER_ID` and
`/guardian_revoke_trust USER_ID`. Targeted commands must address this bot.
Turning dry-run off and enabling enforcement are distinct decisions. Trust
lasts 24 hours by default. Configuration changes fence old queued work;
necessary restoration after a confirmed restriction remains possible.
Status replies are best-effort diagnostics after a durable command decision.
Denied requests, disabled/dry-run handling and overload are also replay-safe
within the [scoped horizon](../../docs/contracts/GUARDIAN_MODERATION.md).
Transport or transaction failures are not successful skips. Investigate
`guardian.replay_check_failed` and an unresolved polling gap rather than
advancing the cursor or deleting the ledger.

Ordinary join requests use a private prompt. The contact is temporary:
budget five minutes from the original application, not from processing time.
A new request can replace an old observation; there is no remote request ID
or conditional Telegram approve/decline. An observed manual acceptance retires
the pending request. In a supergroup the service message and absent-to-present
transition can describe the same join. Departure invalidates old work. An
uncertain prior operation remains reserved for human review.

The reply interval starts when Telegram confirms the first keyboard edit,
not on arrival or Send. Failure to display in time does not prove a failed
challenge. Uncertain Send/Edit outcomes are not replayed. A timed-out visible
challenge can result in temporary removal, not a default permanent ban.
Unban requires matching finite expiry, bot-authored membership evidence
(or an externally verified operator decision) and a fresh membership check.
Never infer ownership from a timestamp alone. Restore rechecks all permission
bits and the old restriction. Even a fresh read is not a Telegram CAS:
coordinate with moderators and stop on conflicting evidence. Do not promise
atomic enforcement or lift an indistinguishable administrator sanction.

## Coordination and observability

One Kurlyk owner, one polling coordinator and the existing keyed runtime.
The executable asks for one update with a one-second long poll. The Bot API
client caps each response at 512 KiB and each request at two seconds. A
callback commits its answer slot and tries it directly, at most one HTTP
start. No ordinary delivery page interposes. A service message can contain
100 subjects: share **two** membership lookup starts across the update.
After saturation, count otherwise eligible post-join users as unprotected;
manual mode also journals the subject. No emergency mass restriction.
This profile deliberately favors bounded work over enforcement throughput.

Each maintenance pass examines up to 256 active reservations and at most
256 slots per auxiliary class. It rotates classes and identities, starting at
most one answer, one guarded operation (two reads and one effect) and one
message deletion. Five HTTP starts at most. Normally no new start after two
seconds measured against both a monotonic and an injectable clock. Only a
claimed Restore or verified Unban gets a 4.25 s start window from the same
turn origin: two successful two-second reads must not permanently starve
cleanup. The next class does not inherit that window. A late start can take
another two seconds, so plan for roughly four seconds of network work
(6.25 s for compensation), plus storage, runtime and OS delays. Neither
this nor the direct one-call callback path bounds Telegram queueing, network
delivery or time before the poll. Hidden tombstones can add storage work.
During 429 pauses the coordinator still checks local expiry without sending.
Never keep a transaction open across a lookup or a delivery call.
Yielding before a network attempt delays the slot by one second without
charging a retry. Preflight failure and actual 429 responses retain backoff.
An expired lease needs a fresh claim. No network snapshot survives a yield.
Even direct bot-account bans check original membership and permissions.
This does not make a Telegram mutation conditional on remote state.

Watch `guardian.maintenance_ms` (expiration or overrun), `guardian.callback_turn_ms`
(deferred or slow attempt, not confirmation), `guardian.admission_limit`,
`guardian.manual_review`, `guardian.missing_rights`, `guardian.review_required`,
poll retries/overload and unconfirmed delivery. Inspect counters and the
journal offline. Export audit records before the 4,096-entry ring wraps;
monitor file growth and available disk independently of logical retention.

## Local inspection and resolution

Stop the owner with SIGINT/SIGTERM. Wait for cancellation, accepted tasks,
runtime shutdown, database close and network worker teardown. Verify the
process is gone. Keep the environment and its directory private and make a
consistent protected backup before any change. Never copy a live writable
file or let an untrusted process replace it. The CLI has **no interprocess
deployment lock**. The access boundary is the OS account, protected supervisor
configuration and filesystem ACLs. `GUARDIAN_OPERATOR_ID` must be pinned by
the trusted launcher: an environment variable or Telegram number alone is
not authentication.

For these commands provide only `GUARDIAN_DATABASE` and `GUARDIAN_CHAT_ID`,
plus the approved operator's numeric `GUARDIAN_OPERATOR_ID` for changes.
Do not supply a bot token or signing key. These paths run before networking.
Use the known numeric getMe ID and negative group ID. Both must match an
existing configured scope. Commands below use placeholders:

```text
guardian-bot list BOT CHAT
guardian-bot journal BOT CHAT AFTER
guardian-bot resolve BOT CHAT ACTOR EVIDENCE USER ID REV WORK TOKEN OPERATION ACTION
```

- `list`: counters, at most 256 uncertain/compensating entries, last
  confirmed operation, source update, deadlines and exact fences. The claim
  token is a local generation number, **not** a bot token.
- `journal`: start at 0; request up to 64 rows after the last printed sequence.
  See [JournalEvent](../../src/imtg/moderation/records.hpp) for event numbers.
  A sequence gap can mean retained history has rolled over.
- Verify current membership, permissions, deadlines and actor provenance
  outside the app. Preserve that evidence in a protected case record.
  `EVIDENCE` is its nonzero numeric reference. Copy the exact user, challenge
  ID, both revisions, token and operation from a fresh list.
- `obsolete` confirms no further action is appropriate and releases the
  reservation, without success or trust. `restriction` and `removal` only
  schedule a verified Restore or Unban for the same non-obsolete subject;
  restart and fresh remote checks are required. No retry-all or reissue of
  unknown Send/Ban/Approve. If evidence is insufficient, keep the reservation.
- After **any** write result, read list and journal again. A nonzero exit
  may reflect an uncertain commit or close. Never retry by changing a fence.
  Keep the resulting audit entry with the case record.

## Polling barrier

A blocked record stops the process. `replay_horizon` means the retained
identity ledger cannot establish a decision. Inspect the scoped journal and
the gap before any restart. No disposition is reconstructed and no automatic
retry, range skip or remote acknowledgement is attempted. Capture the reason and numeric ID
(`0` means unidentifiable, **not** a skip target). Restart normally after
repair to reread; Telegram retains updates for at most 24 hours. An oversized
or unframed single response without a verified ID needs diagnosis and a
reviewed parser/limit fix. Do not invent an offset, disable the limit or
drop the incoming queue.

Only after independent inspection, explicit authorization to discard that
**one** event and recording an external case, a trusted operator may start
the **networked** executable with the normal private configuration, pinned
`GUARDIAN_OPERATOR_ID` and:

```text
guardian-bot skip-blocked BOT CHAT UPDATE ACTOR EVIDENCE
```

This is not an offline command. It resumes normal operation, including
maintenance. It requires the authenticated bot and configured group,
a positive numeric ID and audit reference, and the same observed barrier on
the first poll. The permit is consumed once. Capture the flushed
`guardian.skip_authorized` diagnostic in a protected audit sink. It documents
local authorization only, never successful delivery or an external ACK. Actual
acknowledgement depends on a subsequent request to Telegram; a crash before
that request can expose the same barrier. Never persist a skip argument in
a service restart policy.

## Isolated live acceptance checklist (not yet authorized)

1. Obtain approval for an exact integrated revision. Create a new bot via
   BotFather and an isolated supergroup with only consenting tester accounts.
   Leave privacy mode on. Record getMe ID and group ID privately. Verify no
   webhook or competing polling process, private backups, TLS trust and a
   human moderator able to restore users manually. Stop if scope is wrong.
2. Grant only the rights for the selected mode. For requests create an
   approval-required invite link; for post-join use a direct join in the
   supergroup. Start fresh with one preset, check `/guardian_status`, enable
   **dry-run only**. Check audit, counters and absence of outbound sanctions.
3. After separate enforcement approval, repeat in a disposable group with
   digits then words, both locales, keyboard-only navigation, a wrong choice,
   correct progress, authenticated reset, a foreign tester's click and an
   old button after reshuffle. Verify reset does not renew attempts or time.
   Verify a moderator can instead check the person, approve manually or use
   scoped numeric trust. Do not require visual puzzle completion for access.
4. Verify success, intended permissions and keyboard cleanup. Time out only
   a confirmed visible prompt. Check the full response window and finite
   safety deadline. For a missed contact or uncertain delivery: no assumed
   failure, no blind resubmission. Observe counters under a small consented
   burst; never use production users as load.
5. Interrupt between edits, reopen with the same key and verify the same
   progress, permutation and deadline. Exercise leave/rejoin and a replacement
   request. Have a second moderator change permissions or a sanction; verify
   the bot does not undo that override. Remove a bot right, observe deferral
   and verify cleanup or the manual path when restored.
6. Disable policy, restore dry-run, drain necessary cleanup, stop, inspect
   outstanding entries and journal, and reconcile only verified cases. Confirm
   final membership independently. Revoke test privileges and credentials,
   retain only approved evidence and handle the test database under the
   retention policy. Record deviations and stop the trial on any ambiguity.
