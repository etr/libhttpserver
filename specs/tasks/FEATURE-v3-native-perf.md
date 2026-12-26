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

- [ ] Profile v3's per-request h1 cost (callgrind: per-request instruction
      counts + hotspot attribution, managed vs external loop).
- [ ] Repair what the profile indicts in the managed dispatch path.
- [ ] Re-measure: managed saturation RPS vs external (target: parity).
- [ ] Saturation lane in the CI benchmark gate + drift tests.
- [ ] Local gates, commit, CI round.
