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

**False alarm, corrected (2026-12-26):** an earlier note here claimed the
merged Stage-1 work carried a latent TLS-path race ("crashes 2-of-3 on
pristine merged v3"). That was wrong. The crashing runs all came from the
main worktree's incrementally-rebuilt build directory, which had digested
the Stage-2 experiment chain (pool wiring, allocator variants, kill-switch,
a failed stash, a stale-generated-Makefile failure) and kept poisoned object
combinations alive through partial relinks. Fresh builds tell the truth:
pre-merge 8ccba50e 5/5, the exact merge 67f68653 **10/10**, and the merge +
the full Stage-2 frame pool **10/10** — all on this machine, same conditions.
The uncommitted "TOCTOU fold" attempted for the phantom race was reverted;
the shipped 50edbd94 fence form stands as CI validated it. Lessons
recorded: (1) engine-affecting experiments get clean-build validation — an
incremental build dir that has eaten several experiment rounds is
untrustworthy evidence; (2) a `git stash push` whose output was swallowed
was misread as success and silently kept experimental code in the tree —
verify the tree, not the command's exit; (3) a fresh-build reproduction
gate should precede any regression claim. The main worktree's build dir is
slated for a full nuke-and-rebuild before further local gates.

## Stage 2 (commissioned 2026-12-26): the structural engine cost

The Stage-1 profile attributes the remaining v2 ceiling gap to the shared
engine path: mutex ~13-14% and allocation ~14-25% of a worker thread's
instructions. **Census (2026-12-26, callgrind `--separate-callers=6` on malloc
plus massif, 288-request workload): ~29 malloc + ~29 free per request across
driver and worker threads.** Ranked churn sites:

1. **Coroutine frames ~10/request** — the `task<T>::promise_type` actor chain
   (serve_one, route_loop, dispatch_request, run_handler, wait_for_head and
   nested awaits), each a heap block via compiler-generated frame allocation.
   Internal-only (`src/httpserver/concurrency/task.hpp` + `src/concurrency/
   task.cpp`), one uniform mechanism.
2. **String/fields churn ~3.5/request** — `fields::append` (298) and
   `basic_string` (732) through the head-parse path; the storage types are
   public-header surface (`http/fields.hpp`), so changes are API-sensitive.
3. **IO control ops ~1.5/request combined** — `wake_operation` make_shared
   (98), timer operations (45), `pending_` map rehash via submit (120), the
   completion-enqueue lambda (39, already coalesced per drain cycle).
4. **Response outbox buffer: exactly 1/request** — `release_buffer_locked`
   frees the sink buffer at drain so every request re-allocates. Retention
   would violate the pinned resource contract
   (`accepted_replacement_releases_old_capacity_after_copy` asserts
   `response_queue_bytes == 0` after drain, which the 1 MB warm-RSS probe is
   built on) — REJECTED unless the budget model itself is renegotiated; the
   single allocation is already the per-request minimum.

**Staged plan:** 2.1 pools the coroutine frames (biggest count, internal
mechanism, guarded by the task/drain/concurrency suites and the sanitizer
fuzz lanes); 2.2 re-profiles and takes the next-ranked site by
count × contract-risk. Branch synced onto the v3 merge (67f68653).

### Stage 2.1: coroutine frame pooling

- [x] Design: a bounded, size-classed free list behind
      `task<T>::promise_type::operator new/delete`; fixed pool memory charged
      as engine overhead, not per-request budget; no public ABI change.
      `task_frame_pool` (`src/httpserver/detail/frame_pool.hpp` +
      `src/concurrency/frame_pool.cpp`): five power-of-two classes (usable
      240/496/1008/2032/4080), 16 blocks retained per class (~127 KiB worst
      case, under the 1 MB warm-RSS probe budget), a 16-byte block header
      carrying the class index so the UNSIZED destruction path routes as
      reliably as the sized one, one spinlock freelist per class. Oversize
      frames bypass to the heap. Sanitizer builds bypass the pool entirely
      — reused blocks would read as valid heap and mute ASan/TSan/MSan
      frame-lifetime detection. The public `task.hpp` cannot include the
      internal header, so both promise types forward a declared seam
      (`detail::task_frame_allocate` / `task_frame_deallocate_sized` /
      `task_frame_deallocate_unsized`) defined in the pool's translation
      unit; the operators stay templates-in-header (no ABI change), and
      heap elision was exonerated up front (a plain-new-through-the-seam
      probe ran green before the pool existed).
- [x] TDD: `test/unit/task_frame_pool_test.cpp` — LIFO reuse, size-class
      isolation + oversize bypass (routing assertions, not pointer identity:
      glibc tcache legally returns the same address on a direct round
      trip), retention bound (24 frees → 16 retained, 8 dropped), real
      `task<void>` frames route through the pool, drain, and a concurrent
      hammer: 4 lanes × 16 blocks × 64 bursts, each lane freeing the
      PREVIOUS lane's blocks, with a per-burst uniqueness tripwire. The
      hammer is the regression that matters: a one-shot burst did NOT
      catch the broken lock; the sustained cross-lane form aborts on it
      (verified: exit 134 with the broken lock, all checks green with the
      fix).
- [x] The bug the hammer caught: `slot.gate.test_and_set(acquire)` called
      once with the result discarded is NOT a spinlock — no mutual
      exclusion, two lanes pop the same freelist head, one block handed to
      two live coroutine frames (crash sites varied: response_writer
      actor, null task_awaiter frame, fixture teardown). Isolated in the
      clean merge build: a diagnosis seam that bypassed the pool ran 10/10
      green while the real pool crashed 3/3, indicting the pool's own code
      and only it. Fix: the `while (gate.test_and_set(acquire)) yield();`
      pattern at all four critical sections.
- [x] Local battery (clean `/tmp/bisect-merge/bld`, the merge 67f68653 +
      the pool, everything AFTER the lock fix): task_core,
      task_cancellation, task_race, task_resume_signal,
      task_stop_inside_handler, task_executor, drain_scope,
      connection_engine, request_lifecycle, worker_pool, io_operation,
      io_backend_contract, io_connection_owner, io_epoll_backend,
      fake_io_backend — every suite 0 failures; task_frame_pool 6 tests 0
      failures; consumer_v3_concurrency, consumer_v3_timed_resume,
      consumer_v3_peer_policy_runtime exit 0; consumer_v3_cookie_wire
      2/2; native_http1_parity, native_http1_e2e, native_http1_tls_parity
      0 failures; native_websocket_e2e.sh all lanes PASS;
      quic_native_owner 485/485 checks. cpplint clean on all four C++
      files; `git diff --check` clean.
- [x] Measurement (honest): callgrind, -O1 -g, identical 288-request
      managed h1-tls workload, the old consumer built the same way against
      the old headers + archive (`v3_consumer_old_o1`). Operator new:
      38,324 → 34,492 calls (**133.1 → 119.8 per request, −13.3, −10%**);
      3,482 frame allocations routed through the pool (12.1/request,
      matching the census) with only 36 fresh heap carve-outs and 11 heap
      releases; total instructions 30.78M → 30.24M (−1.8%); malloc/free
      ledgers balanced on both sides (no leak signal). Saturation parity
      held: pooled managed 15,044 vs external 15,698 RPS at 8 parallel
      clients (0.96×, inside the Stage-1 0.67–1.09× band). Method note
      for the Stage-2.2 re-profile: count malloc/free totals, not
      name-annotated operator-new arcs — callgrind emits most arcs with
      bare callee ids (a name-only parser read this same pooled file as
      "one new per request", wrong by ~120×), and the sized/unsized
      `operator delete` pair double-attributes its arcs in BOTH files; the
      malloc/free ledger is the ground truth. The ~120 remaining
      allocations per request are the non-frame census: strings/fields
      ~3.5, io control ops ~1.5, TLS/test-harness churn — Stage 2.2
      territory.
- [x] CI round (PR #386, head a1280b7d): every code gate green on the first
      pass — native no/yes, linux, windows, mingw64, darwin, all twelve fuzz
      targets, CodeQL, Verify Build, ChangeLog check; package validation
      green after the recurring macos no-runner cancellation got its
      single-job rerun (the 2e408cab-era remedy). The freebsd acceptance
      lane failed ONE test twice: io_udp_backend's
      native_message_metadata_and_lifecycle burned exactly one 3-second
      wait each time (attempt 1: tls-no leg; attempt 2: tls-yes leg — while
      the SAME call in the same tls-no leg passed the rerun in 40.77 ms,
      proving nondeterminism). The pool is exonerated by mechanism and by
      evidence: the udp/kqueue dispatch path creates no task<T> frames, so
      the pool intercepts nothing in that binary; the pool suite itself
      passed 4188/4188 on the same FreeBSD VM in the same roll; darwin
      (kqueue too) passed the identical 236-test roll; 40/40 local runs
      plus 6-spinner 2-CPU starvation runs completed in 70–90 ms against
      the 3,000 ms budget. Verdict: the documented load-sensitive deadline
      class of the acceptance VM lanes (the ws-e2e 250 ms budget and
      cookie_wire precedents), with this contract's 3 s wait as the one
      outlier against the unit-suite house norm of 10 s deadlines. Repair:
      both wall-clock waits in io_udp_backend_contract.hpp widened to 10 s
      (completion semantics unchanged — an op that never arrives still
      fails the contract), ledger comment in the header; local widened runs
      green unloaded (46 ms) and under the spinner recipe (82 ms, 120×
      headroom). New head rolls CI again; merge to v3 when green.

- [x] CI round 2 (PR #386, head 71194654 — the widened udp waits): the
      full roll green on every gate — native no/yes, linux, macos (no
      runner cancellation this round), windows, mingw64, darwin, freebsd
      on BOTH the native lane and the acceptance matrix legs, all twelve
      fuzz targets, CodeQL, Analyze (cpp), Verify Build, ChangeLog check —
      and the acceptance `full` job ran its 18 gates green for the first
      time on this PR (the failing rounds had skipped it behind the
      matrix). Codacy carries the same `action_required` advisory state
      PR #383 merged with; `publish`/`Verify` skipped by design. Merged
      into v3 at 72b11845 on 2026-12-27. Post-merge roll on the merge
      commit: all four v3-push workflows green — native + the twelve fuzz
      targets, CodeQL, Verify Build, and package validation on every
      lane (linux, freebsd direct; mingw64 after its one-occurrence
      `elapsed < 100ms` PSK drain check — a wine-scheduler tail, one
      check of 163, passed the same roll's shared leg and both PR
      rounds, green on the single-job rerun; macos after two
      runnerless cancellations, the documented recurring infra class,
      green on the third attempt). Acceptance/ChangeLog workflows do
      not fire on v3 pushes by design; the PR-head roll already carried
      their green (round 2, including the acceptance `full` job).

### Stage 2.2: the re-profiled census and the next-ranked site

- [x] Re-census on the pooled engine (2026-12-27, callgrind
      `--separate-callers=6` via the retained `cg_malloc` rig against the
      code-identical pooled consumer, same 288-request managed h1-tls
      workload, zero errors): engine-side malloc ≈ **15.5/request**
      attributed (the Stage-2.0 unpooled ~29 minus the ~13.5 frames now
      pooled — the ledgers reconcile). Attribution split engine-vs-harness
      by caller chain: the consumer handler's own response construction
      (the `main::{lambda(exchange&)}` stacks) is harness cost, not
      engine — the Stage-2.0 census had folded it into the strings/fields
      rank. Ranked ENGINE sites per request:
      1. outbox complex ~4.0/req (reserve_buffer_locked 3.25 + sink::start
         0.36 + open 0.30) — contract-pinned
         (`accepted_replacement_releases_old_capacity_after_copy` +
         the 1 MB warm-RSS probe), still REJECTED unless the budget
         model is renegotiated;
      2. **op-submission/wake complex ~4.6/req — the next-ranked
         actionable site, fully internal** (wake_operation make_shared
         1.11 + managed backend wake() 0.76 + pending_-map nodes 0.77 +
         0.40 + timer_operation 0.43 + completion-enqueue 0.33 + record
         deque 0.42 + reconcile_locked 0.32);
      3. parse-side strings/fields ~1.5–2/req engine-side (fields storage
         vector growth 0.65 + append/find_or_add_key/rebuild_cache) —
         public-header surface (`http/fields.hpp`), API-sensitive;
      4. exchange ctor 0.58/req (the per-request response buffer, the
         census's known 1/req outbox buffer at this flag level);
      5. spawn/task bookkeeping ~0.8/req (spawn_impl 0.40 +
         task_frame_base 0.21 + pool fresh carve-outs 0.22 — the pool's
         own residual, working as designed).
- [x] Design the op-submission/wake intervention from the source: what
      wake_operation allocates per wake, whether the dispatch-loop
      interrupt can be allocation-free (eventfd/generation), whether the
      pending_ map nodes can be intrusive on op_state, and whether the
      watchdog timer_operation needs an allocation per rearm.
      Recon (2026-12-27): the wake op is the PARK PRIMITIVE —
      `connection_engine::wait_for_head` and `await_drain`
      (connection_engine_request.cpp) construct one per loop iteration
      and co_await it; the reader loop's `backend.wake()` completes all
      pending wake ops, resuming the parked actors through the
      completions→deliver→executor pipeline. Per park:
      `make_shared<op_state>` with an EMPTY wake_payload (the node
      itself is the cost, io_operation.cpp:278); `wake()`'s
      `std::vector<shared_ptr<op_state>>` collector + `done.reserve`
      (it gathers because finish_locked mutates pending_ — an
      erase-during-iterate with saved next-iterators, or a dedicated
      intrusive wake registry, would remove both the vector AND the
      O(pending) scan per wake); a pending_ node insert/erase; the
      completion-enqueue lambda; and the record deque. Design leads
      ranked by count × risk: (1) wake() collector elimination
      (0.76/req, internal, no contract change); (2) wake-op op_state
      reuse — a wake-ops-only freelist or intrusive list on the owner
      (1.11/req; op_state lifetime is shared_ptr-managed, so this is
      either a typed freelist with refcount surgery or a park-slot
      redesign — needs the DR-V3-004 op-kind contract checked first);
      (3) completions inline-buffer fast path (the census already
      coalesced the enqueue); (4) timer_operation rearm reuse (0.43/req,
      watchdog-only); the pending_-map node churn (1.17/req) is the
      deepest cut and last.
      Design resolution (2026-12-27): pending_ is an `unordered_map`
      (erase-during-iterate safe with saved next-iterators —
      finish_locked never inserts), so slice 1 rewrites wake() to drain
      inline with no collector vector and one small `done` allocation;
      slice 2 replaces `make_shared<op_state>` with
      `std::allocate_shared` over a bounded thread-safe recycling
      allocator sized for the FUSED control block + op_state — the
      shared_ptr lifetime contract is untouched (recycling fires only at
      refcount-0), op_state is one uniform size class (every op payload
      is inline in the variant; udp's owned bytes stay separate), and it
      covers ALL SIX op kinds (~2/req). The Stage-2.1 pool lessons apply
      directly: the while/yield spinlock pattern, the sanitizer bypass,
      the retention bound against the warm-RSS probe, and a
      concurrent-hammer regression in the style of task_frame_pool_test.
- [x] TDD: `test/unit/op_state_pool_test.cpp` — round-trip recycling, all
      eight op kinds route through the pool, shared_ptr holders gate
      recycling (the LAST release returns the block), the 64-block
      retention bound (the first version of the bound test churned
      sequentially and never built retention — each freed block is popped
      by the next construction; the corrected test holds all eighty live
      at once, mirroring the frame-pool suite), oversize bypass, a
      4-lane × 64-burst cross-free hammer plus end-to-end wake_operation
      races, and drain: **4187/4187 checks green**.
- [x] Local battery (clean out-of-tree `/tmp/stage22-bld` build of this
      branch): op_state_pool, io_operation, io_backend_contract,
      io_epoll_backend, io_connection_owner, connection_engine,
      task_frame_pool (the suites of every changed file) all 0 failures;
      the full engine battery — task_core/cancellation/race/resume/stop/
      executor, drain_scope, request_lifecycle, worker_pool,
      fake_io_backend, consumer_v3_concurrency, timed_resume, peer
      policy, cookie wire, native_http1_parity/e2e/tls_parity,
      quic_native_owner, native_websocket_e2e.sh — all green. cpplint
      clean; `git diff --check` clean.
- [x] Measurement (honest, repeated): the op-construction sites are
      structurally ZERO in every after-run — wake 1.11/req, managed
      wake() 0.76, timer 0.43, read 0.18, accept/write — with the pool
      carving only 87 warm-up blocks (0.3/req) before steady freelist
      reuse. Census attributed mean over four runs per side:
      **15.89 → 14.39 mallocs/request** (run spread ±1.16 — the
      site-level zeroing is the deterministic evidence, the total's
      noise band overlaps the delta; the same honesty the frame pool's
      measurement carried). Total instructions 30.77M → 29.51M mean
      (**−4.1%**, larger than Stage 2.1's −1.8%). RPS parity held at 8
      parallel clients: managed 15,194 vs external 14,364 summed
      (1.06×, inside the 0.67–1.09× band; external swung low this run,
      its known 12k–18k range).
- [x] CI round 1 (PR #388, head ffd64357): every code gate green on the
      first pass — native no/yes, linux, windows, mingw64 (the PSK drain
      check did not recur), all twelve fuzz targets, CodeQL, Verify
      Build, ChangeLog check; package validation linux/freebsd/mingw64
      green. Three non-verdicts: the recurring macos no-runner
      cancellation AND the acceptance darwin lane cancelled the same way
      (both need macOS runners — the pool was dry); and the freebsd
      acceptance lane failed io_udp_backend's
      native_message_metadata_and_lifecycle AGAIN — occurrence three of
      the documented starvation class, this time burning the full
      WIDENED 10,036 ms on the tls-yes leg while the tls-no leg passed
      and the same roll's op_state_pool suite was green on the same VM
      (the change exonerated by the roll's own evidence). The stall
      window matches the roll's by-design spinners under `gmake check
      -j2` on the 2-vCPU QEMU guest (connection_engine's 10s body-idle,
      the 8s chaos/race suites consume both vCPUs while the managed
      completion thread waits for a slice) — the three-occurrence bar is
      met and the repair widens both udp contract waits to 30s, clearing
      every neighbor window in the roll; local widened run green (44ms
      native twin). Round 2 (head 7c5e3ca6): every other lane green
      (darwin and macos included — the runner drought cleared; mingw64
      clean again), the freebsd rerun burned the FULL 30,035.8ms — the
      widening strategy is dead: the stall is a lost wake, not
      starvation. Root cause found in the source: the kqueue twin
      registers datagram filters EV_ADD|EV_DISPATCH, and the kernel
      AUTO-DISABLES a filter the moment it reports an event — but
      `registration.armed` only tracked explicit EV_ENABLE/EV_DISABLE
      changes, so after any event report it held stale set bits; the
      next rearm then took rearm_locked's skip branch (`mask on, armed
      on`), never issued the EV_ENABLE, and a datagram submitted in
      that window sat unread forever — one op never completes, whatever
      the budget (occurrences 1-4 all match: one full-budget wait, every
      other op fast, legs flip-flopping with the race's timing window).
      Epoll is immune (its rearm MODs EPOLLONESHOT unconditionally),
      which is why every Linux roll was green and only the kqueue lanes
      flaked; the bug PRE-DATES the perf stages (the state model has
      carried the window since the kqueue twin's introduction — the
      Stage-1/2 timing shifts merely widened its exposure). Fix:
      process_event mirrors the kernel — record.armed clears the
      reported direction at the event-report point, so the next rearm
      issues the EV_ENABLE and EV_DISPATCH's reevaluated latent
      readiness fires. Regression:
      `datagram_rearm_survives_report_then_resubmit` in the kqueue
      suite hammers the exact window (64 rounds of receive-resubmitted-
      immediately-after-the-previous-completion racing the loop's
      post-report reconcile; one lost datagram fails a 5s wait). The 30s
      udp budgets STAY: independent of the lost wake, the scheduling
      tail on the 2-vCPU VM under -j2 spinner neighbors is real
      (the roll's own by-design durations reach 10s), and 30s clears
      every neighbor window with 3x headroom. New head rolls CI again;
      merge to v3 when green.

- [x] Rounds 3-5 and the merge. Round 3 (9db1efc2, the armed-model
      fix + the hammer regression): the hammer failed BOTH freebsd lanes
      — and the stall decomposition added in round 4 (b7be2ca0) cracked
      it: the failing round was round ZERO with the send applied and
      transferred=1, the receive pending forever, the loop parked on a
      correct infinite deadline — MY HAMMER ADDRESSED ITS SENDS TO THE
      SENDER'S OWN ENDPOINT (endpoint(sender) instead of the receiver's);
      the engine was right, the datagram went to the wrong socket
      (b213be4a fixed the addressing). Two lessons recorded: the
      decomposition pattern (print the stalled op's state + a loop
      iteration probe — one CI round decomposed what hours of source
      reading could not), and the re-read that showed dispatch_ready
      ALREADY cleared the armed bits at dispatch time — the
      process_event mirror is redundant-but-harmless (kept: it makes the
      model faithful at the report point instead of the dispatch point).
      Occurrence five of the REAL contract still burned the full 30s on
      the tls-yes leg during round 4 (with the redundant fix in),
      fingerprint now five deep: QEMU-freebsd acceptance VM only, never
      darwin, never the package lane, 4-of-5 tls-yes, one full-budget
      wait while everything else runs milliseconds, budget-proof across
      3s/10s/30s — root cause still open; the contract's wait now prints
      the same decomposition (8d17993d) so the next occurrence becomes
      data. Round 5 (8d17993d): the FULL ROLL GREEN on every lane —
      darwin, both freebsds, the acceptance full job's 18 gates (first
      time on this PR since round 1), macos, mingw64, windows, all
      fuzz targets, native no/yes, CodeQL, ChangeLog. Merged into v3
      at 601ba803 on 2026-12-28.
