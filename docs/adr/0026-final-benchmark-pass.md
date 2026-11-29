# ADR-0026: One final benchmark pass; simulator and AI summary dropped

- Status: Accepted (Phase 11, trimmed plan)
- Date: 2026-11-29

## Context
On 2026-11-29 the owner, targeting software engineering roles, confirmed the trimmed plan: the
replay simulator (Phase 8) and the one-page AI incident summary (left over from Phase 10) are
dropped, Phase 11 becomes one benchmark pass over the final system, and Phase 12 (resume and
interview pack) comes last. Earlier phases measured ingest (Phase 2) and detection (Phase 4)
separately, on older commits, and the HTTP API (Phase 5) was never measured at all.

## Decision
1. **One script measures the whole final system** (`scripts/run-final-benchmarks.sh`): ingest
   (a representative subset of the Phase 2 grid), all Phase 4 detection benchmarks, the API in
   process, and faulttwind over loopback HTTP. Release build only, 5 repetitions per Google
   Benchmark, 3 runs per HTTP configuration, an environment record, raw JSON and a generated
   summary, written per platform and compiler to `results/phase-11/benchmarks/<os>-<compiler>/`.
2. **The API is measured twice.** `faulttwin_api_bench` calls `ApiService::handle` directly
   (routing, validation, store, JSON, metrics, access log line), which isolates our code from the
   HTTP framework. `faulttwin_http_load` drives a running faulttwind over real sockets, which
   gives the latency a client sees.
3. **An in-tree load generator instead of wrk, hey or ab.** It is about 300 lines, builds with
   the project on Linux and macOS, needs no extra install in CI or on the owner's Mac, and only
   talks to 127.0.0.0/8 (like every other lab client, ADR-0023). It is closed loop with one
   keep-alive connection per thread, no pipelining, and records nearest-rank percentiles of
   per-request latency after a warm-up. Closed-loop load understates tail latency under a fixed
   arrival rate (coordinated omission); that is recorded as a limitation, not corrected.
4. **Hardening only where a measurement points to it, kept only with a before/after gain.** A
   change that does not move the benchmark beyond its run-to-run spread is reverted and reported
   as a negative result.
5. **Numbers are labelled by machine.** Container numbers say "Linux container"; the owner's Mac
   numbers come from the owner running the same script. Neither is independently verified.

## Consequences
- The README and resume can cite one consistent set of performance numbers per platform, all
  traceable to raw JSON and a commit.
- Experiment 2 (overload, full protocol) stays not run; criterion 2.11 is closed as out of scope
  of the trimmed plan rather than done.
- The load generator and server share the CPUs, so HTTP throughput is a lower bound for a
  dedicated server.
