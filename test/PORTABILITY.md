# Test-Suite Portability Matrix

Tracks integration tests in `test/integ/` that are skipped on Windows or
Darwin, the reason for the skip, and the plan (if any) to restore coverage.

The CI lint `scripts/check-skip-rationales.sh` enforces that every
`#ifndef _WINDOWS`, `#ifndef DARWIN`, or `#if !defined(_WINDOWS)` block in
`test/integ/` carries a `// reason: ...` comment naming the underlying
limitation and pointing at a section of this file (or a follow-up task) where
the gap is tracked.

The opposite polarity — `#ifdef _WINDOWS` / `#ifdef DARWIN` blocks — adds
platform-specific coverage rather than removing it, so those directives do
NOT require a rationale comment.

## How to read this document

Each section names a specific skip site (`<file>:<line>`) and records:
- **Symptom**: what the test would observe if the skip were removed.
- **Root cause**: which platform / MHD / curl / test interaction prevents
  the test from running.
- **Restoration plan**: what would be required to re-enable, and the task
  tracking that work (or "not currently planned" if the gap is
  intentional).

---

## Skipped on Windows

### `threaded.cpp` — entire suite body (lines 61, 66, 73, 80)

- **Symptom**: under the MinGW64 / MSYS lanes the suite either deadlocks on
  `accept()` or fails the single curl round-trip with a connection-refused
  error.
- **Root cause**: the suite exercises
  `start_method(INTERNAL_SELECT).max_threads(5)`. libmicrohttpd is built
  from source on the Windows CI lanes with `./configure --enable-poll=no`
  (see the "Build and install libmicrohttpd (Windows)" step in
  `.github/workflows/verify-build.yml`), and MHD's `INTERNAL_SELECT`
  thread-pool path under that build is known to
  interact poorly with the MSYS curl shim — the same scenario is already
  documented as flaky in MHD's release notes from the libmicrohttpd 0.9.x
  series. libhttpserver's `start_method()` enum does not surface an IOCP-
  shaped alternative, so a Windows-shaped variant of the suite would
  require either flipping the MHD build to `--enable-poll=yes` (out of
  the current porting scope) or adding a new `start_method` to libhttpserver.
- **Restoration plan**: not currently planned. Coverage of the basic
  daemon-starts-accepts-one-request flow is already restored on Windows
  through the `ws_start_stop_suite::windows_smoke` variant; the
  specific `INTERNAL_SELECT` + thread-pool combo is not
  observably different on the Windows lanes from what `windows_smoke`
  already verifies. Re-open if a future Windows-specific bug is suspected
  in the thread-pool dispatch path.

### `ws_start_stop.cpp` — wide skip (rationale comment 130–137, directive 138, closes at line 1300)

- **Symptom**: TLS / IPv6 / SNI / PSK / custom-socket / bind-address tests
  fail to compile or fail at runtime on the MinGW64 / MSYS lanes.
- **Root cause**: a mix of failure modes — TLS round-trips through MinGW64
  curl + gnutls + MHD have been observed as flaky; IPv6 tests are gated on
  `IPV6_TESTS_ENABLED` which the Windows lanes do not set; the
  `custom_socket` test relies on POSIX `<sys/socket.h>` semantics not
  cleanly available on the MSYS build; and the SNI/PSK variants depend on
  GnuTLS callback shapes whose Windows behaviour has not been verified.
- **Restoration plan**: the simplest case — a non-TLS HTTP
  GET round-trip — is ported as the new `ws_start_stop_suite::windows_smoke` test
  that runs under `#ifdef _WINDOWS`. The remaining cases (TLS / IPv6 /
  SNI / PSK / custom-socket / bind-address) are tracked as a future
  follow-up task and are NOT in the current porting scope. Reopen if a specific
  Windows TLS bug is suspected.

### `authentication.cpp` — digest-auth block (line 265)

- **Symptom**: the curl client on MinGW64 returns parsing errors when
  presented with the digest challenge that MHD's
  `MHD_queue_auth_required_response3` produces, so the test never reaches
  the second (authenticated) round-trip.
- **Root cause**: MinGW64's curl `--digest` parser has historically been
  unable to handle the challenge produced by MHD on Windows. The
  pre-existing comment ("Will fix this separately", in place
  beforehand) was never followed up because the RFC-7616 work
  focused on the algorithm-handling code in libhttpserver, not on the
  test-infrastructure issue that prevents the round-trip from completing
  on MinGW64.
- **Restoration plan**: a future follow-up task. The actual port requires
  isolating whether the failure is in MinGW64 curl's challenge parser,
  in MHD's challenge format, or in the way libhttpserver wires the two
  together — out of the current "restore coverage or document" framing.

### `connection_state_body_residue_test.cpp` — single test body (line 137)

- **Symptom**: the test depends on the `hook_phase::connection_opened`
  hook firing, which in turn depends on MHD reaching the lifecycle path
  that the test exercises. On Windows under the MinGW64 build that path
  has not been verified.
- **Root cause**: predates the current portability sweep — the test was added under the same
  `#ifndef _WINDOWS` convention used by `ws_start_stop.cpp` and was not
  separately verified on Windows. The connection-lifecycle hook firing
  has not been validated against the MSYS curl + MHD combo.
- **Restoration plan**: not currently planned. The hook-firing pipeline
  is covered on Linux and Darwin by the rest of the `hooks_*` suite;
  porting this single residue test to Windows would require duplicating
  the curl-driven body-replay setup under a `#ifdef _WINDOWS` guard with
  hand-validated expectations, which is disproportionate to the coverage
  it would add.

## Skipped on Darwin

### `ws_start_stop.cpp` — `custom_socket` test (line 337)

- **Symptom**: when the `#ifndef DARWIN` gate is removed, the test
  appears to start the daemon but the curl client cannot reach it on
  macOS.
- **Root cause**: the test creates an `AF_INET` socket with only
  `SO_REUSEADDR` set, then hands it to libhttpserver via `bind_socket(fd)`.
  On macOS, MHD's `MHD_USE_INTERNAL_POLLING_THREAD` path drives the
  accept loop through `kqueue`, and registering a user-bound listening
  socket on macOS under `SO_REUSEADDR` alone has historically been
  fragile when an earlier daemon-bind on the same port has TIME_WAIT
  state. The Linux fall-through happens to work because of how Linux
  reuses the listen socket binding semantics.
- **Restoration plan**: the hypothesis recorded above (Darwin requires
  `SO_REUSEPORT` alongside `SO_REUSEADDR`) is plausible but not
  confirmed end-to-end on the CI lane. The skip is retained with
  this `// reason:` comment so the gap is documented; promoting the
  port to "fixed" requires a CI run on `macos-latest` that actually
  exercises the modified socket setup. Tracked as a future follow-up
  task.

---

## Skipped in test/unit/

The skip sites in `test/unit/` predate the `check-skip-rationales.sh` lint
(which scopes itself to `test/integ/` only). They are tracked here for
parity, but the lint does NOT enforce a `// reason:` comment on these
blocks.

### `response_body_test.cpp` — pipe_response_body POSIX-pipe tests (lines 263, 277)

- **Symptom**: the two pipe_response_body tests (`pipe_body_kind_and_materialize`,
  `pipe_body_destructor_closes_fd_when_not_materialized`) call POSIX
  `::pipe()` directly. MSYS2/MinGW64 does not ship POSIX `::pipe()`;
  the Windows equivalent is `_pipe()` from `<io.h>` or
  `CreatePipe()` from `<windows.h>`, with different fd semantics.
- **Root cause**: the `pipe_response_body` class itself is portable (it owns and
  closes an fd; `MHD_create_response_from_pipe` is wired the same way
  on every MHD build), but the tests need to *create* a pipe to feed
  the constructor, and pipe creation is platform-specific.
- **Restoration plan**: a future follow-up could swap `::pipe()` for
  `_pipe(fds, 4096, _O_BINARY)` from `<io.h>` under an `#ifdef _WIN32`
  branch (mingw-w64 ships `<io.h>` with `_pipe`/`_close`). The Linux
  and macOS CI lanes currently exercise the pipe_response_body code path; the
  Windows MSYS lanes do not. The class's fd lifecycle and
  destructor-closes-fd contract are still verified on Linux/macOS, and
  the production `MHD_create_response_from_pipe` call is the same on
  every platform, so the Windows gap is a defence-in-depth coverage
  loss rather than a contract gap.

### `response_body_test.cpp` — file_response_body destructor test (line 198)

- **Symptom**: `file_body_destructor_closes_fd_when_not_materialized`
  uses POSIX `::open()` / `::close()` and inspects `errno == EBADF`.
- **Root cause**: the file_response_body class itself is portable (the
  constructor uses `::open` via libmicrohttpd's headers on every
  platform), but the anchor-fd technique (open / close / re-open to
  obtain a known fd slot) is POSIX-shaped.
- **Restoration plan**: a future follow-up could use `_open` / `_close`
  from `<io.h>` on Windows for an equivalent anchor-fd test. The
  destructor-closes-fd contract for file_response_body is still verified on
  Linux/macOS lanes; the Windows gap is the same defence-in-depth
  loss as for pipe_response_body above.

### `http_response_factories_test.cpp` — pipe() factory tests (lines 256–273)

- **Symptom**: `pipe_factory_kind` calls POSIX `::pipe()` to feed
  `http_response::pipe(int)`.
- **Root cause**: same as response_body_test pipe_response_body — pipe creation is
  platform-specific, so `pipe_factory_kind` stays gated behind
  `#ifndef _WIN32`. The factory's signature pin (the `static_assert`
  that `http_response::pipe` takes exactly one `int` argument, plus
  the `pipe_factory_signature_is_single_arg` test that hosts it) has
  no platform dependency and has been hoisted out of the `#ifndef
  _WIN32` block to file scope, so it now compiles and runs on every
  CI lane, including Windows.
- **Restoration plan**: same follow-up as response_body_test pipe_response_body for the
  remaining runtime `pipe_factory_kind` test. Until then, the
  Linux/macOS CI lanes cover the runtime factory behaviour and the
  Windows lanes do not; the compile-time signature contract is now
  covered everywhere.

### `iovec_entry_test.cpp` — POSIX struct iovec bridge (line 86)

- **Symptom**: `reinterpret_cast_to_struct_iovec_preserves_data`
  reinterpret-casts an `iovec_entry` array to `const struct iovec*`
  (POSIX `<sys/uio.h>`). MSYS2/MinGW64 does not ship `<sys/uio.h>`.
- **Root cause**: POSIX `struct iovec` has no Windows equivalent; the
  Windows MHD build uses MHD's own `MHD_IoVec` shape, which the
  `reinterpret_cast_to_MHD_IoVec_preserves_data` test (unconditional,
  lines 105–118) already exercises on every platform.
- **Restoration plan**: **not currently planned**. The
  `MHD_IoVec` cast test already covers the actual production cast
  path that `iovec_response::get_raw_response()` performs at dispatch
  time. The POSIX `struct iovec` cast is a defence-in-depth assertion
  only — its purpose is to catch a future libc-shaped consumer that
  re-uses the same layout. The Windows gap here is structural (no
  POSIX type to cast to), not a coverage loss for any production
  call site.

### `response_source_rig.hpp` — `filled_pipe` payload bound (all platforms)

- **Symptom**: the rig constructor writes the whole payload through a
  blocking fd before any reader exists. An 8192-byte payload hung
  FreeBSD acceptance runs twice (2026-10-30 and 2026-11-30,
  `threaded_pipe_sends_single_winner`, killed at the 600s wrapper
  bound); macOS (16 KiB) and Linux (64 KiB) pipe capacities masked it.
- **Root cause**: POSIX kernel pipe capacities are fixed and small —
  the supported floor is FreeBSD's 8 KiB default
  (`kern.ipc.maxpipedata`). Unlike the Windows branch (which sizes its
  own `_pipe` buffer to the payload), a POSIX rig cannot raise the
  kernel capacity portably (`F_SETPIPE_SZ` is not available
  everywhere).
- **Repair in force**: every `filled_pipe` payload stays at or under
  4096 bytes (documented on the class). Any future pipe-feeding test
  must respect the same bound; payloads do not need to be large — the
  pipe sources verify streaming and one-shot semantics, not
  throughput.

### `response_definition_test.cpp` — mid-send truncation vs stdio readahead (all platforms)

- **Symptom**: `file_send_truncated_mid_send_fails` passed on
  Linux/macOS but completed as a legal success on FreeBSD
  (2026-12-02: `done==1`, outcome okay, `end_calls()==1` after the
  truncation).
- **Root cause**: the reopen_file cursor reads through `std::ifstream`,
  whose underlying `FILE*` buffers up to the filesystem's `st_blksize`
  ahead of the pulled position (4 KiB on ext4/APFS, 32 KiB on FreeBSD
  UFS, up to 128 KiB on ZFS). Bytes already staged in that user-space
  buffer survive an on-disk `ftruncate` — `fread` keeps serving them
  with no error and no EOF — so a 40 KiB payload whose both parked
  chunks drove ~36.8 KiB of refills was fully covered by a 32 KiB
  buffer. Production `pull_file` behaved correctly for what it
  observed on every platform.
- **Repair in force**: the payload is 2 MiB, leaving ~2 MiB owed after
  the parked chunk — past any plausible `st_blksize` — and the
  wake-and-pull drive bound is 256 rounds so buffered pulls drain
  before the shrink must surface. Any future mid-send-mutation test of
  a stream-buffered source must keep the bytes-owed-after-park larger
  than the largest plausible stdio buffer.

### `native_websocket_client.py` — handshake churn vs the header deadline (all platforms)

- **Symptom**: the raw handshake-split loop opens ~200 sequential
  connections. On the loaded FreeBSD acceptance VM (2026-12-04, run
  47289018867), one connection was closed by the server before any
  response byte ("EOF before handshake") after the malformed-refusal
  cases had passed.
- **Root cause**: the fixture deliberately keeps
  `options.timeouts().header` short (100 ms) to prove that deadline no
  longer governs upgraded frames, and the deadline anchors at the
  connection start (`connection_engine.cpp` watchdog planning). On a
  slow loaded VM, a single accept-to-parse span of the churn loops can
  legitimately expire before the 101 is written; the server then
  closes gracefully and the client sees EOF. The server behaved to
  its configuration; the churn volume is the exposure.
- **Repair in force**: `attempted()` restarts a connection the server
  closed before its handshake completed on a fresh connection, at most
  4 attempts, and reports the restart count. A deterministic close
  still fails the suite; everything after the 101 is never retried.
  New per-connection churn loops should route through the same helper.

### `native_websocket_client.py` — the drain hard-stop race: DRAIN, DRAIN-LATE, DRAIN-DROP (all platforms)

- **Symptom**: the DRAIN-LATE case failed with "unexpected EOF" while
  reading the last four bytes of the in-flight `/slow` response
  ("drain truncated in-flight HTTP") on the loaded darwin acceptance
  runner (2026-12-06, run 47607225296), with the same test green on the
  four preceding rounds. DRAIN-DROP then failed with the identical
  assertion under the tight budget twice — darwin acceptance
  2026-12-08 (run 48043796849) and 2026-12-13 (run 49166421886) —
  which triggered its inclusion in this repair. Default-mode DRAIN —
  the one sub-case that still kept the tight budget after the earlier
  repairs — then failed with the identical assertion on the darwin
  acceptance runner (2026-12-16, run 49891817897), green in every
  preceding round.
- **Root cause**: DRAIN-LATE expires by design — the client never
  answers the server Close — and the drain-scope expiry cancel hook
  stops every listener (`server.cpp` `begin_drain`), hard-closing the
  in-flight `/slow` connection. DRAIN-DROP drops its ticket, but a
  dropped ticket leaves the drain deadline armed rather than cancelled
  (diagnosed 2026-12-08 from the first DRAIN-DROP occurrence), so the
  expiry fires the same hard stop and the scenario is the same
  expiry-bound truncation class. The scenario passes only when the
  response body (flushed after the handler's 100 ms park) reaches the
  client's receive buffer before that hard stop; a loaded -O0 -g
  runner can surface the 100 ms resume after the 250 ms expiry, and
  the truncation is then the server behaving to its configuration.
  DRAIN is bound by the same wall from the other side: it completes
  only while the websocket close handshake AND the 100 ms park resume
  land inside its budget, so its completion latency is park-dominated
  with a load-sensitive tail (104 ms floor, 143 ms max under local
  spinner load; proven causal chain — a budget below the park floor
  truncates deterministically with `DRAIN RESULT expired` and the
  identical client assertion), and the round-22 runner pushed that
  latency past the 250 ms tight budget.
- **Repair in force**: every drain budget is the same 1500 ms (250 ms
  → 1500 ms for all three modes, still inside the client's 3 s
  transport-close window and its 10 s DRAIN RESULT wait), so the body
  flush has ~1.4 s of scheduling headroom before the designed hard
  stop and DRAIN's completion handshake has the same margin; every
  client assertion is unchanged (DRAIN still asserts a completed
  drain, and the client's Close answer completes it in milliseconds).
  Scenarios asserting in-flight completion across a drain must keep
  the expiry budget comfortably larger than the longest handler park
  they expect to survive, and no drain budget may ride on the
  assumption that the completion handshake is faster than the expiry.

### `native_websocket_fixture.cpp` — isolation-case session-storage margin (all platforms)

- **Symptom**: the e2e `isolation_case` failed with a complete non-101
  HTTP response on one of its three simultaneous upgrades (the assert
  fired without the `EOF before handshake` inner raise): 2026-12-06,
  run 47617146546 tls-no lane and the attempt-2 rerun tls-yes lane,
  with passes interleaved on the same runner.
- **Root cause**: an upgrade refused by the shared-storage admission
  (`connection_engine_websocket.cpp`) makes the fixture emit a complete
  error response (its refusal path), which the client reads as a
  non-101 head. The fixture budgeted "three-peer isolation + one
  retiring predecessor": on a loaded 2-worker -O0 runner, two
  predecessor sessions can still hold their ws/body/response charges
  when the three isolation upgrades reserve, so the shared message
  budget is exhausted and the server correctly refuses.
- **Repair in force**: the fixture budget grows to five live sessions
  (three isolation + two retiring predecessors), keeping the charge per
  session and every client assertion unchanged. A watchdog expiry
  synthesizes no response at all (`enforce_timeout`), so a future
  non-101 head failure is still an upgrade refusal, and the failing
  assert now names the route and reprs the received head.

### `native_websocket_client.py` — fixture spawn on Windows

- **Symptom**: the e2e timed out waiting for the fixture's READY line
  (2026-12-04, run 47289018867) while every automake-driven native
  test passed: the fixture process produced no output and exited
  silently.
- **Root cause**: in this lane libtool builds the shared library, so
  make-check programs normally run through the libtool wrapper script,
  which puts the built DLL directories on PATH. The e2e client is the
  only make-check consumer that spawns a built binary directly, and a
  native Windows CreateProcess cannot execute the wrapper (a shell
  script without an extension); the spawned real binary imports the
  v3core DLL from `src/.libs`, which is not on PATH, and the Windows
  loader terminates it before `main()`.
- **Repair in force**: `launch()` resolves the real `.libs/<name>.exe`
  on `os.name == 'nt'` and prepends `build/src/.libs` and
  `build/test/.libs` to the child PATH; POSIX spawn is unchanged.
  `start()` reports the fixture's exit code and captured stderr when
  READY never arrives, so a future start-time death carries its own
  evidence.

## Listener port ownership (`pollsys::open_listener`)

`open_listener` sets the platform's port-ownership socket option
before binding: `SO_REUSEADDR` on POSIX and `SO_EXCLUSIVEADDRUSE` on
Winsock. On Winsock, `SO_REUSEADDR` means "forcibly bind a port another
socket is actively serving" (Microsoft's socket-security guidance is
that server applications must use `SO_EXCLUSIVEADDRUSE` instead): two
listeners could silently share one port with nondeterministic
connection delivery, and every same-address bind-conflict scenario —
including the installed-consumer `rollback` one-shots that verify
partial-bind rollback — would observe the second bind succeed
(2026-12-02 mingw64/Windows acceptance failures,
`partial H2 bind was retained`). The exclusive option preserves the
restart property POSIX `SO_REUSEADDR` provides (a restarted server
rebinds its port once the previous listening socket closed — a
listening socket carries no TIME_WAIT of its own) while refusing every
bind onto a live listener. `io_poll_sys_listener` pins both the option
and the live-listener bind refusal on every platform.

## Adding a new entry

1. Add a `// reason: <one-liner>` comment within the 5 lines immediately
   preceding the `#ifndef _WINDOWS`, `#ifndef DARWIN`, or
   `#if !defined(_WINDOWS)` directive.
2. Add a section to this file with **Symptom**, **Root cause**, and
   **Restoration plan**.
3. Run `./scripts/check-skip-rationales.sh` locally — it must exit 0
   before the change is committed.

## Native IOCP unit suite

`unit/io_iocp_backend_test.cpp` returns Automake skip status 77 outside native
Windows (`_WIN32`). IOCP operations and packet/cancellation traces run on the
MINGW64 CI lane alongside the WSAPoll oracle; the MSYS POSIX lane is not native
Windows evidence. `io_completion_storage` exercises the production staging and
terminal-claim lifetime rules on every platform.
