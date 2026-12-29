# Guardian: isolated Telegram trial

**Operator runbook, not acceptance evidence.** Only a dedicated BotFather
bot and a private test supergroup of consenting testers are in scope. Use a
second participant account, an approval-only invite link and a direct join
link. An administrator bot can see group messages regardless of normal
privacy mode. No production data. Stop on any unexpected user or scope.

## Build the reviewed checkout

Initialize the direct pins once with `git submodule update --init`. Use
C++17 and CMake 3.21+. The [dependency inventory](../../external/README.md)
owns the exact gitlinks. This trial uses IMS1, not the experimental due
index. Until the D2 provider is released and requalified, all tests with
this snapshot are research, even with real Telegram traffic.

Windows x64, PowerShell with MinGW-w64 and Ninja on PATH:

```powershell
$features = @('-DIMTG_BUILD_TELEGRAM=ON','-DIMTG_BUILD_TELEGRAM_TRANSPORT=ON',
  '-DIMTG_BUILD_TELEGRAM_KURLYK=ON','-DKURLYK_ALLOW_DOWNLOADS=OFF',
  '-DIMTG_BUILD_MDBX=ON','-DIMTG_BUILD_MODERATION=ON',
  '-DIMTG_BUILD_GUARDIAN_BOT=ON','-DBUILD_TESTING=ON',
  '-DCMAKE_CXX_STANDARD=17','-DCMAKE_CXX_STANDARD_REQUIRED=ON')
cmake -S . -B build/guardian -G Ninja -DCMAKE_BUILD_TYPE=Release @features
cmake --build build/guardian --parallel 4
ctest --test-dir build/guardian --output-on-failure
```

Use `build/guardian/bin/guardian-bot.exe`. With the pinned MinGW fallback,
CMake stages `libcurl-x64.dll`, `libcrypto-3-x64.dll` and `libssl-3-x64.dll`.
Keep the matching compiler runtime on a trusted PATH (GCC 16.1 UCRT:
`libgcc_s_seh-1.dll`, `libstdc++-6.dll` and `libwinpthread-1.dll`). Check
`objdump -p` for a different toolchain. Do not mix unrelated DLL revisions.

MSVC x64 (Developer PowerShell for VS 2026; reuse `$features` above).
The pinned x64 curl DLL has a C ABI but ships only a GNU import library.
Use `gendef.exe` from MinGW-w64 and Visual Studio's x64 `lib.exe` to
generate a matching import library **under build**, or supply a compatible
system CURL package. Do not mix the MinGW C++ runtime into an MSVC build.

```powershell
$root = (Get-Location).Path
New-Item -ItemType Directory -Force build/msvc | Out-Null
Push-Location build/msvc
gendef ../../external/curl-win64-mingw/bin/libcurl-x64.dll
lib.exe /nologo /machine:x64 /def:libcurl-x64.def /out:libcurl.lib
Pop-Location
$ssl = "$root/external/openssl-win64"
$libs = @("-DCURL_INCLUDE_DIR=$root/external/curl-win64-mingw/include",
  "-DCURL_LIBRARY=$root/build/msvc/libcurl.lib",
  "-DOPENSSL_ROOT_DIR=$ssl","-DOPENSSL_INCLUDE_DIR=$ssl/include",
  "-DLIB_EAY_RELEASE=$ssl/lib/VC/x64/MD/libcrypto.lib",
  "-DSSL_EAY_RELEASE=$ssl/lib/VC/x64/MD/libssl.lib")
cmake -S . -B build/msvc -G "Visual Studio 18 2026" -A x64 @features @libs
cmake --build build/msvc --config Release --parallel 3 --target guardian-bot imtg_guardian_application_tests imtg_guardian_protocol_tests
$env:PATH = "$root/external/curl-win64-mingw/bin;$ssl/bin;$env:PATH"
ctest --test-dir build/msvc -C Release -R imtg_guardian --output-on-failure
```

Use `build/msvc/bin/Release/guardian-bot.exe` with the same three vendor
DLLs on that process's PATH and the corresponding x64 VC runtime installed.

Windows TLS: the application uses Kurlyk's default `curl-ca-bundle.crt`
beside the actual executable. Install a maintained PEM trust bundle through
your normal trusted provisioning process. A nonempty file is **not** proof
of trust. A verified HTTPS exchange with the expected bot is the L0 check.
Never turn off peer or host validation. Linux uses system CA roots.

On Debian/Ubuntu install `build-essential cmake ninja-build libssl-dev
libcurl4-openssl-dev ca-certificates` and initialize the same direct pins.
Use the [Ninja build](README.md#build-and-test-without-telegram) from the
repository root. Do not copy Windows libraries into this build.

## Owner-controlled launch

1. Obtain authorization for the **exact** checkout, bot, test group, stage
   and window. Review `git rev-parse HEAD`, `git rev-parse 'HEAD^{tree}'`,
   `git status --short` and `git submodule status`. Require clean sources
   and no substituted gitlinks. Prepare a private, empty local directory
   outside Git, protected by the test operator's OS permissions. One owner
   process per database and bot. Prepare a private backup and verify a
   human can restore membership manually. Check clocks and disk space.
2. Keep the token and a stable **separate** 32-byte random signing secret
   (64 hex digits, generated and retained by your password manager) off
   command lines, out of shell history, screenshots, transcripts, crash
   reports and evidence. Use the same key on restart. Never paste either
   into a review. Environment strings can be inspected by privileged local
   processes; use a trusted machine and account. Do not enable HTTP tracing.
3. Confirm the numeric bot ID independently of the token, the exact negative
   **supergroup** ID and a consenting human recovery administrator ID. Check
   all other hosts/services for competing pollers **before** startup. There
   is no authoritative Bot API query for another poller. Do not use a
   discovery poll, remove a webhook, request negative offsets or drop
   pending updates. A 409 or other polling rejection stops the process.
4. Only after owner approval, run the launcher from a fresh PowerShell
   session. It prompts privately for both secrets and sets them only in
   the child environment. The first call below is a **real network** check;
   only the second starts polling. IDs below are placeholders; replace them
   locally. Disable command transcripts. The binary and DLL directory must
   not be writable by other users.

```powershell
$trial = @{
  Executable = '.\build\guardian\bin\guardian-bot.exe'
  TrialDirectory = 'D:\private\guardian-trial'
  BotId = '91'
  ChatId = '-77'
  OperatorId = '70'
  Level = 'L0'
  Preset = 'digits'
  Locale = 'ru'
  Mode = 'both'
}
.\examples\guardian-bot\Start-Guardian.ps1 @trial
.\examples\guardian-bot\Start-Guardian.ps1 @trial -Poll -ObserveMetrics
```

For Linux run in a private Bash subshell. Read IDs from the trusted setup.
This example runs **preflight only**. After checking it, repeat with the final
argument `preflight` removed. Set a file in a private existing directory,
not a directory path.

```bash
(
  set +x
  umask 077
  export GUARDIAN_BOT_ID=91 GUARDIAN_CHAT_ID=-77 GUARDIAN_OPERATOR_ID=70
  export GUARDIAN_TRIAL=L0 GUARDIAN_MODE=both GUARDIAN_METRICS=on
  export GUARDIAN_DATABASE=/private/guardian-trial/guardian-L0.mdbx
  read -rsp 'Bot token: ' GUARDIAN_BOT_TOKEN || exit 1
  read -rsp ' Signing key (hex): ' GUARDIAN_SIGNING_KEY || exit 1
  export GUARDIAN_BOT_TOKEN GUARDIAN_SIGNING_KEY
  exec build/guardian/bin/guardian-bot preflight
)
```

`preflight` requires valid configuration and performs exactly the following
reads on success: `getMe`, `getWebhookInfo`, `getChat`, `getChatMember` for
the bot and the human. It never opens MDBX, subscribes or polls. Stop on
any unconfirmed result. For `request` the bot needs invite rights; for
`post` restriction rights; for `both` both. Check it can remove its own
prompts. The human needs both rights. No command in the group substitutes
for this check. Polling startup repeats all five reads before database
validation. Diagnostics identify the failing boundary, never the token,
response body, webhook URL or group title. A configuration refusal occurs
before networking. On a storage failure preserve the original file and
check directory, capacity, scope, profile and map settings before retrying.

## Trial gates

Each new file binds `guardian-trial:1` in `event_journal` to one bot, chat
and trial level. No secret is recorded there. An unmarked existing database,
different mode or wrong binding fails startup. Never repair by deleting the
marker. Preserve old stores for offline inspection. This is a mistake guard,
not an OS lock. Only the initial policy uses the preset, reset and locale
from the environment. Use a new directory for another variant. Do not mix
levels while challenges, unknown operations or cleanup remain outstanding.

- **L0 connection**, the default: allow only status and authorization checks.
  Confirm `guardian.preflight_ok`, `guardian.ready trial=L0`, real receipt of
  `/guardian_status` and a reply for the authorized admin. Verify that a
  non-admin's `/guardian_enable` and a command addressed to another bot
  change nothing. Confirm clean stop and reopen. Do not stage joins at L0:
  ordinary irrelevant events are consumed, not reserved for a future level.
- **L1 observe**, only after the owner agrees: stop L0, set `Level = 'L1'`
  (Linux: change both level and database). Check status, issue
  `/guardian_enable` and require `dry-run: on`. Attempt `/guardian_dry_run off`;
  it must be refused even for an admin. Exercise a join request, manual
  approval, direct entry, leave and rejoin, and a denied admin command.
  Inspect the stopped journal for DryRun, compare counters and member
  permissions. No trust command, moderation dispatch or challenge keyboard
  is permitted. Verify duplicate handling with the offline replay fixture;
  record live replay only if Telegram actually redelivers the same event.
  A status/command reply is not a CAPTCHA.
- **L2 enforcement** requires separate explicit permission and a new file.
  Set `Level = 'L2'` and supply `-AuthorizedEnforcement` to the launcher,
  including on restart. Linux: explicitly set `GUARDIAN_TRIAL=L2`.
  Review pending traffic and the stored policy before resuming; previously
  enabled work can run immediately. A fresh policy is disabled and dry-run.
  Proceed with `/guardian_enable` and `/guardian_dry_run off` only after
  checking rights and authorization for the matrix. Switch variants only
  after draining and independently confirming all restorations.

| ID | Scenario and required observation |
|---|---|
| TG-01 | Request via approval link: one private puzzle within the contact window. |
| TG-02 | Direct join and paired service event: one challenge and one finite temporary restriction. |
| TG-03 | Solve digits: approve or restore the expected rights exactly once in this trial. |
| TG-04 | Solve words; check Cyrillic, both locales, reshuffled choices and old-key rejection. |
| TG-05 | Wrong choice changes progress and attempts per policy, not the original deadline. |
| TG-06 | Foreign user's click leaves progress untouched. |
| TG-07 | Authenticated reset changes layout but renews neither time nor attempts. |
| TG-08 | Wait out a confirmed keyboard only. Check finite sanction; no sanction for missed display. |
| TG-09 | Restart mid-puzzle with the same key: preserve progress, layout and original deadline. |
| TG-10 | Leave and rejoin: old actions must not affect the new membership. |
| TG-11 | Another admin changes permissions: no blind undo by the bot. |
| TG-12 | Withdraw a required right: diagnostic and safe refusal, verified human recovery. |
| TG-13 | Brief isolated network interruption: observe backoff; inspect uncertain work, never blindly repeat. |
| TG-14 | Stop during polling: drain, close, reopen and inspect remaining work. |

## Measurements and stop

Start with 15 minutes (including five idle minutes). After inspection run a
separate two-hour observation on the test bot. Do not manufacture floods,
429 responses or lost writes on Telegram. On Linux sample RSS, CPU time
and database file length locally (`ps`, `stat`); the Windows launcher
samples every five seconds with `-ObserveMetrics`. Use aggregate records
only. `startup_ms` starts at network initialization, not process creation.
With one update per poll, `dispatch_us` spans decode completion to local
receipt, excluding long polling. Compare handler counts to the final zero,
`maintenance_ms`, HTTP time and confirmation for send/edit/answer, retry
intervals, idle growth and recovery after a short authorized disconnect.
Separate withheld/failed callbacks from confirmed answers. None measures
human display latency. Record sample counts, median, maximum, anomalies,
and UTC interval, not a latency guarantee.

Stop with Ctrl+C once (Linux also SIGTERM). Wait for `guardian.drained_and_closed`,
normal exit and disappearance of the process; network shutdown follows DB
close. Do not kill or run a second instance to inspect a busy database. Follow
[offline inspection](README.md#local-inspection-and-resolution) only on a
stopped file. Protect raw journals: they include personal identifiers. Restore
members manually if needed, revoke trial rights, and follow the approved
retention policy.

For each finding record HEAD, tree, gitlinks, platform, level, case ID,
expected vs observed result, anonymized timing/counters, severity, owner
and regression test. Store no token, signature, chat content, usernames,
real IDs, raw HTTP traffic or DB in evidence. Report offline, L0, L1, L2,
operational, merge and release decisions separately. A short run does not
rule out races. No level automatically authorizes the next.
