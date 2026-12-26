# FEATURE-v3-native-perf: make v3 superior to v2 along all axes

**Objective (user, 2026-12-25):** "Ideally, v3 should be superior to v2 along
all axes — so, the objective is to achieve this vision." The measured baseline
(2026-12-25, same-machine A/B, WSL2 loopback, identical validated client):

- CI-default single client: v2 leads RPS 12–21% (h1 3,548 vs 3,157; h1-tls
  3,324 vs 2,744); v3 leads every tail percentile (p95/p99, both protocols).
- Saturation (4/8/16 parallel client processes): v2 unsaturated past 29,521
  RPS; v3 saturates ~13,087 external / ~4,334 managed — v3's own managed loop
  mode costs 2.3–2.6× against its external mode under load, and v3's best mode
  holds a ~2.3× ceiling deficit against v2's h1.
- 16 KiB bodies: v2 leads both protocols.

**Work plan (user-directed, 2026-12-25):**
1. Task the managed-backend dispatch gap — the within-v3 2.3–2.6× is
   self-inflicted and the cheapest large win.
2. Profile v3's per-request h1 cost under load before declaring anything
   structural.
3. Add a saturation-scale lane to the CI benchmark gate so the ceiling is
   tracked, not just the low-pressure correctness gate.

**Method note:** all measurements via the repo's own implementation-agnostic
client (`test/installed/benchmark_client.py`) against equivalent consumers
(v3 `test/installed/benchmark_consumer.cpp`; v2 mirror at the bench-v2
worktree), alternating implementations per repetition, `-O3` on both sides,
zero-error validation on every run. Diagnostics retained under
`/tmp/bench-compare/`.

---

## Stage 1: the profile and the first dispatch finding (2026-12-25)

- [x] Profile v3's per-request h1 cost (callgrind, per-thread instruction
      counts): managed executes **11% fewer instructions** than external for
      identical work (28.2M vs 31.8M Ir) while running 2.3–2.6× slower under
      parallel-client load — the deficit is synchronization, not compute.
      Both modes share the engine hotspots: mutex ~14% and malloc/free ~11%
      of per-request cost (the structural follow-up, Stage 2).
- [x] Repair what the profile indicts: the managed dispatch ran every stream
      read/write syscall under `mu_` — the same mutex every worker `submit()`
      contends on — while the poll/external backend detaches its batch
      (`take_direction_locked`) and steps unlocked. `dispatch_ready` now
      detaches the event batch from `pending_` under the same invariant (while
      ops are out of `pending_`, submit/cancel/release cannot see them);
      stream transfers run their kernel call outside `mu_` with the
      registration lease keeping the fd alive and `claim_terminal` keeping
      completions single-shot; would-block tails rearm through
      `rearm_after_would_block`, mirroring the poll backend.
- [x] Re-measure: managed saturation 8,729 RPS at 4 parallel clients (was
      4,334, 2.01×) and **13,102 at 8 clients (was 5,047, 2.6×) vs external
      12,060 — parity within run-to-run noise**: a repeat record run measured
      managed 12,084 vs external 16,325 (0.74×) and 8,623 vs 9,352 at 4
      clients, so managed holds 0.74–1.09× of external across runs, an order
      above the pre-repair 0.36× and above the lane's 0.5 floor. Correctness
      suites green: native_http1_tls_parity, native_websocket_e2e.sh,
      consumer_v3_peer_policy_runtime, consumer_v3_cookie_wire 2/2,
      quic_native_owner 485/0.
- [x] Saturation lane in the CI benchmark gate: `(linkage, loop, saturation)`
      cells for all four linkage/loop pairs; `--saturation-clients` (default 4,
      1..8) parallel client processes race one plaintext h1 server per loop
      mode, each client a fully validated single-client observation; server
      COUNTS must cover every client; throughputs sum per cell; the managed
      sum must keep `SATURATION_PARITY_FLOOR` (0.5) of the external sum —
      post-repair measured 0.74–1.09×, the pre-repair convoy 0.36×. Drift
      tests cover counts/totals/floor; adapters' workload bounds and inventory
      counts updated; docs updated.
- [x] Local gates: benchmark suite 24/24 and packaged-adapters 68/68 green;
      driver smoke (TLS-off) 8/8 cells green, independent `--validate` with
      expected-run-id green, and a coherent convoy-shaped receipt (0.31×,
      every other integrity layer passing) rejected by exactly the parity
      floor. Nonlocal platform checks belong to CI and the v3 PR.

- [x] CI round 1 (PR #384): every failing lane — native no/yes, package
      validation linux/macos, darwin, freebsd — traced to ONE dropped guard.
      The old dispatch skipped ops retired between selection and dispatch via
      pending-membership; the detach rework stepped them, so a mid-batch
      cancelled op's retired buffer received the bytes and the next op starved
      (a 5s hang). `selected_batch_cancel_and_release_never_touch_retired_
      buffers` is the regression that caught it on every platform
      (io_epoll_backend on linux/freebsd lanes, io_kqueue_backend on
      macos/darwin). Fix: `op->is_terminal()` skip at the top of
      dispatch_batch's per-op loop — the retire path already delivered the
      terminal result, and claim_terminal keeps the skip a no-op on the
      detached production path. Lesson: local gates must run the unit suites
      of every changed file, not only the socket-level e2e lanes.

- [x] CI round 2 (PR #384): native no/yes and linux cleared; macos/darwin/
      freebsd still red on ONE kqueue test the epoll suite has no twin of —
      `inflight_cancel_release_wait_for_socket_and_buffer_lease` pins the
      retire fence: a cancel/release must BLOCK while a stream transfer is in
      flight (its caller then owns the buffer). mu_ used to provide that by
      holding the syscall. Fix: the transfer names its connection in
      `inflight_` under mu_ before releasing the lock; `request_cancel`/
      `release_connection` wait that connection out on `transfer_done_`;
      `shutdown()` waits any transfer out and sets `closed_` + sweeps in the
      same critical section; the would-block tail is restored to pending_ in
      the completion section so a fence-released retire finds the ops, while
      between-op gaps stay winnable by retires (round-1 semantics kept).
      Re-measured: managed 12,144 @8 clients vs external 18,016 (external
      swung 12k–18k across runs; managed holds 0.67–1.09×), gate smoke at
      parity, all cancel-heavy suites green (ws e2e parked-receive
      cancellation, h1-tls parity, quic native owner, peer policy, cookie
      wire, epoll suite 34/34).

- [x] CI round 3 (PR #384, pushed as 50edbd94): the full roll green on every
      repo gate — native no/yes, package validation linux/macos/darwin/
      freebsd, windows, mingw64, all twelve fuzz targets, CodeQL and the
      ChangeLog check (Codacy advisory `action_required`, the same state
      PR #383 merged with). Merged into `v3` at 67f68653 on 2026-12-26.

**Honest boundary:** v2's h1 ceiling (~29.5k+ RPS) still exceeds v3's best mode
(~13k). The remaining gap is the shared engine cost measured above, not the
dispatch path — queued as Stage 2 toward the all-axes objective.

## Stage 2 (open): the structural engine cost

The callgrind profile attributes the remaining v2 ceiling gap to the shared
engine path: mutex ~14% and malloc/free ~11% of per-request instructions in
both loop modes. Next-stage target toward the user's all-axes objective:
per-connection field/arena allocation and reduced submission-path locking.
Measured, attributed, queued — no further claim made.
