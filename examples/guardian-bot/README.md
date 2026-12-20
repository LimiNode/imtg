# guardian-bot: reference profile for offline evaluation

One process, one dedicated bot and one explicitly configured group. No
webhook, second scheduler, third-party callback handler or general chat
history. **Not live accepted.** This is a demonstration of the
[protocol](../../docs/contracts/GUARDIAN_PROTOCOL.md) and
[moderation](../../docs/contracts/GUARDIAN_MODERATION.md) contracts.
Fixed-position automation is discouraged; the puzzle does not prove humanity.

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
When the executable is enabled, a separate startup test clears all guardian
environment variables and checks the exit code and diagnostic before I/O.

## Deployment gate (separate authorization required)

Use a dedicated non-production test bot and isolated test supergroup only
after review. Disable any webhook separately and ensure no competing poller.
The bot needs administrator status with invite and restriction rights.
Ensure its own outbound messages can be deleted. No other bot or application
may share the command or callback namespace. On Windows provision a current
PEM trust bundle as `curl-ca-bundle.crt` beside the executable. Never disable
TLS checks. Enable UTF-8 output for localized prompts.

| Environment variable | Required value |
|---|---|
| GUARDIAN_BOT_TOKEN | BotFather credential, supplied privately at launch |
| GUARDIAN_SIGNING_KEY | Separate random 32-byte secret encoded as 64 hex digits, stable across restarts |
| GUARDIAN_CHAT_ID | Negative numeric chat ID, not a username |
| GUARDIAN_DATABASE | Private writable MDBX file path, parent directory already present |
| GUARDIAN_PRESET | Optional initial policy: digits (default), word, both |
| GUARDIAN_LOCALE | Optional initial policy: en (default), ru |
| GUARDIAN_MODE | Optional initial policy: both (default), request, post |

Keep secrets outside source control, shell history, diagnostics and CI. The
database includes subject IDs, progress, layout, permissions and audit data.
Limit filesystem access and arrange retention and backups. Losing the key
invalidates outstanding buttons. Only a new scope is initialized from the
environment. Restart never resets an existing policy or clears prior work.

## Control and recovery

The initial policy is disabled and dry-run. Only a currently verified human
administrator with both invite and restriction privileges can issue commands.
Use `/guardian_status`, `/guardian_enable`, `/guardian_disable`,
`/guardian_dry_run on|off`, `/guardian_trust USER_ID` and
`/guardian_revoke_trust USER_ID`. Targeted commands must address this bot.
Turning dry-run off and enabling enforcement are distinct decisions. Trust
lasts 24 hours by default. Configuration changes fence old queued work;
necessary restoration after a confirmed restriction remains possible.
Status replies are best-effort diagnostics, not authorization or moderation
effects. A failed reply never triggers a repeated administrative mutation.

Ordinary join requests use a private prompt. Service messages and absent-to-
present membership changes trigger the supergroup fallback. Delivery rechecks
bot rights and subject status outside storage; an intervening administrator
can still win the race at Telegram. Never infer a successful approval from a
missing request, a failed lookup or a timeout. In the remove flow a timed
ban cannot be ours: leave it in place. Telegram does not identify which
administrator owns an otherwise identical permanent ban. Coordinate with
other moderators before enabling this profile.
Expired admissions and ambiguous
responses remain for operator inspection; inspect the actual group and journal
before recovery. No automatic replay, general repair tool or hard latency SLA.
Membership reads denied with Bot API 400/403 at intake are reported and
skipped without granting rights. Temporary lookup failures retain the
unconfirmed update or reschedule a pre-dispatch claim. The coordinator
continues local expiry during a rate-limit pause without sending operations.
Stop with SIGINT/SIGTERM. Let the bounded read finish and accepted tasks drain;
pending effects survive normal reopen. Do not equate this with crash proof.
