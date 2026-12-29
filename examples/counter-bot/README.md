# Counter / Menu: a private interactive trial

The two screens are [ordinary C++17 render functions](model.cpp) over
the immediate-mode UI tree. Their typed actions remain registered while the
runtime is alive. The shared [inline projection](../support/inline_view.hpp)
accepts text, headings and rows of validated controls from the trusted
builder; it fails closed on other shapes. It is not a public renderer.
Telegram DTOs, serialization and HTTP remain imtg's responsibility.

## Run offline first

Initialize the [flat pins](../../external/README.md). Use Ninja, OpenSSL and
the [same TLS and runtime setup](../guardian-bot/TRIAL.md#build-the-reviewed-checkout)
as Guardian, without moderation or commerce.

```sh
cmake -S . -B build/counter -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_CXX_STANDARD=17 -DIMTG_BUILD_TELEGRAM=ON -DIMTG_BUILD_TELEGRAM_TRANSPORT=ON -DIMTG_BUILD_TELEGRAM_KURLYK=ON -DKURLYK_ALLOW_DOWNLOADS=OFF -DIMTG_BUILD_MDBX=ON -DIMTG_BUILD_COUNTER_BOT=ON -DBUILD_TESTING=ON
cmake --build build/counter --target counter-bot imtg_counter_tests
ctest --test-dir build/counter -R imtg_counter_tests --output-on-failure
```

With explicit approval, use a dedicated bot, no webhook or competing
poller, and consenting private users. Set the [three Echo variables](../echo-bot/README.md)
plus `IMTG_TEST_DATABASE` (absolute path **to a new file** in a private local
directory; keep the same bot, ordered users and file across restarts)
and `IMTG_COUNTER_KEY` (independent 32 random bytes, 64 hex digits, secret
child environment only). The host rejects an all-zero placeholder.
Do not use a bot token as a key. Keep the key
stable and outside Git; treat the database and callbacks as sensitive too.
Do not reuse a Guardian file, lost database or previous bot installation.

Run `build/counter/bin/counter-bot` (`.exe` on Windows). Use `/start` in two
private chats. Verify +/- and Reset, switch language in Menu, go Back,
compare the untouched second chat, then Ctrl+C, restart and click an
existing button. The first screen sends a message; subsequent actions
including another `/start` edit that same message. Each user has a separate
count (-999999 to 999999), locale and screen. A reset at zero still refreshes
the keyboard. No command drops queued updates.

## Recovery limits

- Verify the signed bot/route/user/revision/operation, current screen and
  confirmed physical origin before dispatch. Tokens use OpenSSL HMAC-SHA256
  with an 18-byte tag. They expire by revision, not wall time. Callback
  answers are best effort and never prove a screen was applied.
- One poller, one update, no overlapping UI turns. TX1 records deduplication,
  model, FSM session and intent together. Rebuild the view and publish TX2
  through reconciliation. Commit the claim and then admission before HTTP.
  Only confirmed delivery binds the physical message. No network or action
  handler inside a writer. This trades throughput for a simple restart rule.
- On startup a pending turn runs before intake. An unexpired lease or a
  deferred retry can stop the bot; restart after the 30-second lease or
  the retry deadline. Admission without a confirmed response is never
  retried on expiry. A lost send, changed key, deleted message or failed
  write requires inspection. An unresolved turn blocks **all** users in
  this small trial. There is no automatic replacement or manual repair CLI.
- IMS1 scans use bounded pages but can revisit history. There is no
  compaction, retention job, multi-process owner election or production
  acceptance. Use a short isolated trial and stop on unexpected scope.
