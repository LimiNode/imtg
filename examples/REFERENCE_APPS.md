# Telegram reference trials

These are **offline-qualified source examples**, not products or requests
to connect a bot. For group moderation follow the separate
[Guardian trial](guardian-bot/TRIAL.md). See the [API audit](../docs/research/first-app-api-audit.md)
for the costs and limitations of each application.

| Example | Input | State | How to build and test |
| --- | --- | --- | --- |
| Echo | private `/start` and text | none | [Echo](echo-bot/README.md) |
| Counter | private `/start` and signed actions | per-user IMS1 | [Counter](counter-bot/README.md) |
| Notification | one local event, then a sender | headless IMS1 | [Notification](notification-bot/README.md) |

Use the [Guardian build prerequisites](guardian-bot/TRIAL.md#build-the-reviewed-checkout)
including certificate trust. For a single checkout of all three examples
use Ninja with one set of flat gitlinks:

```sh
git submodule update --init
cmake -S . -B build/apps -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_CXX_STANDARD=17 -DIMTG_BUILD_TELEGRAM=ON -DIMTG_BUILD_TELEGRAM_TRANSPORT=ON -DIMTG_BUILD_TELEGRAM_KURLYK=ON -DKURLYK_ALLOW_DOWNLOADS=OFF -DIMTG_BUILD_MDBX=ON -DIMTG_BUILD_ECHO_BOT=ON -DIMTG_BUILD_COUNTER_BOT=ON -DIMTG_BUILD_NOTIFICATION_BOT=ON -DBUILD_TESTING=ON
cmake --build build/apps --parallel 4
ctest --test-dir build/apps -R 'imtg_(echo|counter|notification)_tests' --output-on-failure
```

## Owner-controlled private launch

Use separate dedicated bots and consenting users. No existing traffic,
competing poller or webhook. Keep the token out of Git, logs and shell
history. Use a private, local, ASCII directory outside Git for trial data.
Give the bot only the access needed for private chats. Verify numeric IDs
independently. Do not retry unknown operations under a new ID.

**Windows PowerShell**: examples below use placeholders. Launch only the
authorized example, not all three. The launcher prompts for confirmation
and secrets; it starts a real connection. Replace `build\apps\bin` with
the actual output folder (MSVC: `build\msvc\bin\Release`).

```powershell
$trial = @{ BotId = '91'; Users = '8,9' }
.\examples\Start-ReferenceBot.ps1 @trial -Executable .\build\apps\bin\echo-bot.exe
.\examples\Start-ReferenceBot.ps1 @trial -Executable .\build\apps\bin\counter-bot.exe -Database 'D:\private\counter.mdbx'
```

For notifications, provision the queue first. The first two calls are
offline. Only the last one authorizes a sender process.

```powershell
$env:IMTG_TEST_BOT_ID = '91'
$env:IMTG_TEST_USERS = '8,9'
$env:IMTG_TEST_DATABASE = 'D:\private\notifications.mdbx'
'Build finished' | .\build\apps\bin\notification-bot.exe enqueue build.17 8 0
.\build\apps\bin\notification-bot.exe status build.17
.\examples\Start-ReferenceBot.ps1 -BotId '91' -Users '8,9' -Executable .\build\apps\bin\notification-bot.exe -Database $env:IMTG_TEST_DATABASE
```

**Linux Bash**, for example Counter (use a private terminal, no tracing,
system CA roots, and your own private directory and IDs). For Echo omit
the signing key and database; for Notification omit the key, use its own
already provisioned file and `exec build/apps/bin/notification-bot run`.

```bash
(
  set +x
  umask 077
  export IMTG_TEST_BOT_ID=91 IMTG_TEST_USERS=8,9
  export IMTG_TEST_DATABASE=/private/trial/counter.mdbx
  read -rsp 'Bot token: ' IMTG_TEST_BOT_TOKEN || exit 1
  read -rsp 'Counter key (64 hex digits): ' IMTG_COUNTER_KEY || exit 1
  export IMTG_TEST_BOT_TOKEN IMTG_COUNTER_KEY
  exec build/apps/bin/counter-bot
)
```

Use Ctrl+C once, allow bounded requests to finish and verify process exit.
Treat an abnormal exit as a recovery event. Preserve private state; report
only anonymized observations. These examples do not grant authorization for
enforcement, public traffic, a release or production use.
