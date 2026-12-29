# Notification: a local event without a screen

This source-only C++17 example uses the Telegram transport, one private
IMS1 database and the [shared delivery rules](../../src/imtg/storage/delivery.hpp).
No incoming updates, render intents, UI effects, FSM or session revisions.
Only the owner runs the executable. Do not expose the CLI as a webhook.

From the repository root with [direct pins](../../external/README.md)
initialized:

```sh
cmake -S . -B build/notice -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_CXX_STANDARD=17 -DIMTG_BUILD_TELEGRAM=ON -DIMTG_BUILD_TELEGRAM_TRANSPORT=ON -DIMTG_BUILD_TELEGRAM_KURLYK=ON -DKURLYK_ALLOW_DOWNLOADS=OFF -DIMTG_BUILD_MDBX=ON -DIMTG_BUILD_NOTIFICATION_BOT=ON -DBUILD_TESTING=ON
cmake --build build/notice --target notification-bot imtg_notification_tests
ctest --test-dir build/notice -R imtg_notification_tests --output-on-failure
```

Set `IMTG_TEST_BOT_ID` to the expected dedicated bot ID, `IMTG_TEST_USERS`
to a comma-separated list of up to 16 consenting private accounts who
have already started the bot, and `IMTG_TEST_DATABASE` to an absolute file
path in a private local directory. These values must not change on reopen.
The database contains recipient IDs and cleartext. Protect it accordingly.

Example **offline** (substitute your allowed private user for 123456).
Input is one UTF-8 line, 1–1024 bytes. Do not enter secrets. Use a stable
1–48 character ASCII event ID (letters, digits, dot, underscore or hyphen).
Zero means immediately due; a future Unix timestamp in seconds schedules a
one-shot notification. The event identity includes bot scope. Reusing an
ID with identical data is a no-op, different data is rejected.

```sh
echo "Build finished" | build/notice/bin/notification-bot enqueue build.17 123456 0
build/notice/bin/notification-bot status build.17
```

Only `enqueue` can initialize a database. Stop the sender before local
maintenance or adding another event. With explicit authorization, the
[usual TLS setup](../guardian-bot/TRIAL.md#build-the-reviewed-checkout)
and a child-only `IMTG_TEST_BOT_TOKEN`, start
`build/notice/bin/notification-bot run`. The sender checks `getMe` and
examines one bounded page per second, sending at most one message per
turn. Ctrl+C drains the current call. This is not a timing guarantee.

Each event owns a CAS-fenced row. A claim and then a dispatch marker commit
before the HTTP call. Expired claims before admission can be reclaimed;
expired admissions and response loss become `unknown`. Never enqueue a
replacement for an unknown result without investigating. Only proven
non-admission and a validated rate-limit rejection permit automatic retry
(up to five claims, exponential delay respecting `retry_after`). Each event's
retry deadline rounds up to the next whole second when necessary, so a
restart cannot shorten the delay. This is not a bot-wide rate limiter. Confirmed
sends record the message number. Other client refusals stop that event.
`status` reports the stored state, not a live Telegram lookup. No automatic
deletion, multiple senders, crash-proof exactly-once claim or provider SLA.
