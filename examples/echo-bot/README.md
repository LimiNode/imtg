# Echo: a private text handler

This C++17 example needs the transport, not moderation, commerce, a signing
key or a database. [main.cpp](main.cpp) wires one handler to LongPoller;
[reply.hpp](reply.hpp) is the entire reply policy. Only consenting, listed
private users receive replies. No message bodies or Bot API errors are logged.

From the repository root with the [flat pins](../../external/README.md)
initialized and Ninja available:

```sh
cmake -S . -B build/echo -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_CXX_STANDARD=17 -DIMTG_BUILD_TELEGRAM=ON -DIMTG_BUILD_TELEGRAM_TRANSPORT=ON -DIMTG_BUILD_TELEGRAM_KURLYK=ON -DKURLYK_ALLOW_DOWNLOADS=OFF -DIMTG_BUILD_ECHO_BOT=ON -DBUILD_TESTING=ON
cmake --build build/echo --target echo-bot imtg_echo_tests
ctest --test-dir build/echo -R imtg_echo_tests --output-on-failure
```

Follow [runtime and CA setup](../guardian-bot/TRIAL.md#build-the-reviewed-checkout)
for your toolchain. With owner consent use a dedicated bot, no webhook,
no second poller, no other traffic. Supply `IMTG_TEST_BOT_ID` (expected
numeric bot), `IMTG_TEST_USERS` (1–16 comma-separated positive private
user IDs without spaces), and `IMTG_TEST_BOT_TOKEN` (secret, child environment
only). Never paste tokens into commands, reports or files in the tree.
Run `build/echo/bin/echo-bot` (`.exe` on Windows). The program checks
`getMe` and `getWebhookInfo` before polling; it never resets pending updates.

Send `/start`, then a short text including punctuation. Verify a welcome
and a literal echo. Non-text messages and other users are consumed without
reply. Stop with Ctrl+C; allow the current bounded poll and send to finish.
A blocked update, conflicting poller or unsuccessful send stops the process.
Inspect the unresolved update before restarting. No persistent deduplication
is attempted: even a confirmed reply can be repeated after interruption
before the next offset reaches Telegram. Do not use this design for payments
or other non-repeatable actions.
