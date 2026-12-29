# Dependencies

Core must remain backend- and transport-neutral. Integrations are adapters behind imtg contracts: MDBX through `mdbx-containers`, HTTP through `kurlyk`, and event delivery through `event-hub-cpp` where its semantics fit. Dependency additions require an ownership/license/API review, a documented failure model, and a conformance or fake-based test plan.

The reviewed capability boundaries and exact source revisions for M2c/M2d/M3
planning are recorded in the [dependency capability audit](../DEPENDENCY_CAPABILITY_AUDIT.md).

Git-based dependencies are pinned direct submodules under `external/<name>` by default. Record the
reviewed source URL in `.gitmodules`, pin the gitlink SHA, and initialize non-recursively. Do not use
`FetchContent`, configure-time Git downloads, or recursive submodule initialization as an
unreviewed fallback. Prefer one shared root-level dependency target when multiple sibling libraries
can reuse it. Advancing a gitlink is a dedicated dependency update; do not patch upstream sources
silently.

System and platform libraries for which `find_package()` is the established integration are valid
exceptions. Unavoidable nested dependencies require a documented reason and explicit approval.
Do not add speculative submodules. M2d-a pins sibling `external/mdbx-containers`
and `external/libmdbx` submodules and provides them to CMake as one optional
dependency boundary. `IMTG_BUILD_MDBX=OFF` remains the default and performs no
MDBX lookup or download. With `IMTG_BUILD_MDBX=ON`, an existing
`mdbx_containers::mdbx_containers` target wins before any source-path checks.
A parent may explicitly obtain it through `find_package()`; imtg does not
perform implicit package discovery. Otherwise `IMTG_MDBX_CONTAINERS_SOURCE_DIR`
selects an explicit source provider or defaults to the pinned flat sibling.
That source provider reuses an existing compatible libmdbx target before
`IMTG_LIBMDBX_SOURCE_DIR`, which defaults to `external/libmdbx`.
Without parent targets or explicit sources, both flat submodules must be
initialized. The native target is resolved before adding containers, so no
nested-source or FetchContent fallback can run; missing providers fail closed.
Optional dependency builds default to disabled and `MDBXC_DEPS_MODE` defaults
to `SYSTEM` only when unset. Parent normal/cache options and modes are preserved.
The pinned libmdbx source fallback requires CMake 3.19 or newer for its version
metadata parser; this does not raise the core CMake 3.18 minimum or affect
existing-target reuse.
The optional adapter is tested with a local persistence/reopen consumer; its
installed-package export remains a later M2d-b boundary.

D2 requires the strict setup, mapped read and environment-generation APIs
from the [exact qualification snapshot](../../external/README.md). The CMake
project version is not proof of a release. Rebuild all consumers together:
the layouts of `Config`, `TableInfo`, `EnvironmentInfo` and table bindings
changed. Do not mix earlier headers with newly built objects. Before switching
to a tag, verify the resolved commit, native gitlink, API, CI and compatibility
suite again; no automatic tracking of an upstream branch.

The optional `IMTG_BUILD_TELEGRAM_TRANSPORT` and `IMTG_BUILD_MODERATION`
targets use nlohmann/json privately for the wire and GM1 storage codecs
at `b1bb9fce0c9ae9db5cecf8e3bd78519ac70683ee`, the JSON gitlink used by
Kurlyk `v1.2.1`. It is a flat
`external/json` submodule, initialized explicitly and non-recursively. Its MIT
notice is installed with the optional adapter, while its headers and package
lookup do not enter imtg's installed public contract. Core-only and the base
Telegram router require neither this parser nor kurlyk.

When a parent supplies `nlohmann_json::nlohmann_json`, either target consumes
that existing target before inspecting its own JSON provider path and preserves
the parent's configuration. Otherwise `IMTG_JSON_SOURCE_DIR` selects the pinned
private source provider. JSON usage is build-only: the installed imtg package
does not require a JSON package lookup. A parent-owned provider also owns its
license distribution; imtg installs the MIT notice only for its own source
provider.

`IMTG_BUILD_MODERATION=ON` requires the typed Telegram data module and
`OpenSSL::Crypto` for secure randomness and authenticated callbacks. It
reuses the parent target or resolves the system Crypto component, with
the pinned x64 Windows sibling as a build fallback. The installed static
component requests Crypto only with `find_package(imtg CONFIG REQUIRED
COMPONENTS moderation)`. Keep the compatible runtime library available.
Neither the signing key nor an OpenSSL type enters the installed package.
The [guardian application](../../examples/guardian-bot/README.md) additionally
requires the concrete transport and MDBX, and is never installed.

`IMTG_BUILD_TELEGRAM_KURLYK=ON` optionally supplies the concrete HTTP adapter.
It requires the generic transport option and Kurlyk `v1.2.1`, whose released
contract includes bounded receive memory, cancellation and offline provider
resolution. The pinned source is
`8998ca6f167f7bfc6e34742149cbeafc2900eb7c`.
In this release queue insertion succeeds before group counts are committed.
An admitted callback retains its slot through return, including exceptional
return. With a one-slot client, submissions from inside that callback and
other threads are refused until it returns. A future settles after slot
release. Do not equate transport completion with callback quiescence.
The adapter submits directly to the manager with a distinct group per call;
another client's admission limit cannot bound it. The application still
owns caller concurrency, pending-queue limits and worker shutdown. No new
HTTP lifecycle wrapper or change to retry, TLS or body limits is needed.
Existing parent kurlyk targets win before source-path checks. Source fallback
is offline and reuses parent/system CURL, OpenSSL, Asio and
Simple-WebSocket-Server targets before direct sibling providers. Its installed
static target resolves the kurlyk package only when the `telegram_kurlyk`
component is requested. See [the direct dependency inventory](../../external/README.md)
for exact pins, platform packages, installation ownership and initialization
commands. No core or transport-neutral header exposes a kurlyk type.

### Qualifying the Guardian providers

The adapter always caps response **body** bytes; it does not set the separate
receive staging budget. An owner that needs a shared budget can configure
`kurlyk::set_max_total_receive_memory_bytes` before the first request and
check its return value. Allow for headers, fragmentation and delivery.
See the [receive contract](https://github.com/LimiNode/kurlyk/blob/8998ca6f167f7bfc6e34742149cbeafc2900eb7c/docs/http-receive-memory.md).

On a release change, resolve the exact commit and update one provider at a
time. Run the flat dependency audit, isolated adapter, installed client and
parent-target tests, then rebuild the combined polling, moderation and MDBX
profile. Include cancellation during delivery, callback completion, 429,
receive limits and shutdown. Test a future listener separately; outbound
loopback success does not qualify a server or a webhook.
