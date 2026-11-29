# Phase 11 Implementation Report — Final Benchmark Pass (trimmed plan)

Date: 2026-11-29 · Prepared for independent technical review · Status: **In review, not complete.**

Terminology: *implemented* means code exists. *Tested* means automated tests ran and passed.
*Measured* means a metric was recorded under a protocol. *Independently verified* means someone
other than the implementer reproduced it.

Plan change: on 2026-11-29 the owner approved Phase 9 and, targeting software engineering roles,
confirmed that the replay simulator (Phase 8) and the one-page AI incident summary (Phase 10) are
dropped (ADR-0026). Phase 11 is one benchmark pass over the final system. Phase 12 (resume and
interview pack) is the last phase.

Everything in this phase was built, tested and measured **by the AI assistant in one 4-vCPU Linux
cloud container** (Intel Xeon @ 2.10 GHz, shared host); those numbers are labelled "Linux
container". The owner then ran the same tests and the same benchmark script on their Mac
(debug 477/477; numbers in section 16.6). Nothing is independently verified.

Base: the owner's `main` at `5b55498` (Phase 9 plus its Mac-run record). The assistant ran no git
command in the owner's repository.

---

## 1. Phase objective
Measure throughput and latency of the final system end to end, with one script and one set of
raw files: telemetry ingest, feature extraction and detection, the HTTP API in process, and the
daemon over real HTTP. Change code only where a measurement points to a problem, and keep a
change only if a before/after run shows a gain.

## 2. Business problem addressed
A reliability tool is only useful if it keeps up with the fleet it watches and answers on-call
engineers quickly while an incident is going on. This phase answers "how many nodes, events and
API clients can one FaultTwin process serve, and how fast" with measured numbers instead of
estimates, and it names the cases where the design is slower than a simpler one.

## 3. Architecture decisions
ADR-0026 (new): one script for the whole system; the API measured both in process and over
loopback HTTP; an in-tree closed-loop load generator instead of an external tool; hardening kept
only with a before/after gain; numbers labelled by machine. The simulator and the AI summary are
dropped.

## 4. Files created and modified
New:
- `bench/api_bench.cpp` (`faulttwin_api_bench`): 14 benchmarks of `ApiService::handle` against
  a 10,000-incident in-memory store, including 1 to 8 threads at once.
- `bench/http_load.cpp` (`faulttwin_http_load`): keep-alive, closed-loop HTTP/1.1 load generator,
  loopback only, JSON output with nearest-rank percentiles.
- `scripts/run-final-benchmarks.sh`, `scripts/summarize-final-benchmarks.py`.
- `results/phase-11/benchmarks/linux-clang/` (raw JSON, console output, environment, summary),
  `results/phase-11/hardening/` (the reverted experiment), `results/phase-11/{gcc,clang}/`
  (preset logs).
- `docs/adr/0026-final-benchmark-pass.md`, this report.

Modified: `bench/CMakeLists.txt` (2 targets, 2 smoke tests), `tests/unit/core/metrics_test.cpp`
(1 concurrency test), `docs/architecture/acceptance-criteria.md`, `docs/PROGRESS.md`,
`docs/evaluation/verified-results.md`, `docs/resume/evidence-ledger.md`, `README.md`.

No production code changed in the end (see section 16.4).

## 5. Dependencies introduced and justification
None. The load generator uses POSIX sockets and the existing loopback endpoint parser from
`faulttwin::faults`. Google Benchmark v1.9.4 was already pinned (ADR-0013).

## 6. Algorithms and data structures
- **API fixture:** 10,000 incidents (the store's default capacity) over 3 nodes × 5 rules with two
  evidence values each; the newest incident of each of the 15 (rule, node) pairs is open. The
  logger formats every line and counts its bytes, so formatting cost is included and disk I/O is
  not. Every benchmark fails (instead of reporting a number) if a response has the wrong status.
- **Threaded API rows:** Google Benchmark reports `items_per_second` per thread in threaded runs,
  so each thread also records `iterations / its own wall time` in the counter `agg_req_per_s`;
  the library sums counters over threads, which gives the aggregate rate.
- **Load generator:** N threads, one connection each, send a GET, read the whole response
  (Content-Length), record the latency, repeat. A warm-up period is sent but not recorded. Any
  transport error, short read or non-200 counts as a failure and the connection is reopened.
  Percentiles are nearest-rank over every recorded request (metric-definitions.md §1).

## 7. Time and space complexity
The load generator stores one 8-byte latency per request (about 1.2 M requests per 5 s run at
most, under 10 MB). Notable complexities the benchmarks expose: an incident list page is
O(page size) for the newest page but O(store size) when a filter matches few incidents (the
in-memory store walks ids newest first); rendering is about 3 µs per incident.

## 8. Memory ownership decisions
Benchmark fixtures are function-local statics, built once per process; the acknowledge benchmark
builds its own store per repetition because an incident can be acknowledged only once. Each load
generator thread owns its connection and its latency vector; results are merged after `jthread`
joins.

## 9. Thread-safety considerations
The threaded API benchmarks call one `ApiService` from up to 8 threads, which exercises the
store's reader lock, the metrics registry mutex, the atomic request-id counter and the logger
mutex together. The new `Metrics.ConcurrentLookupsCreateEachSeriesOnce` test runs 8 threads that
race to create and update the same and different series while the registry is rendered, and it
passes under TSan with GCC and Clang.

## 10. Failure scenarios handled
The run script stops faulttwind on exit (trap), fails if it does not become ready within 10 s,
and the summarizer exits 1 on any benchmark error, broken ingest invariant or failed HTTP
request, so a broken run cannot produce a summary that looks valid. In the reported run: 0
failed HTTP requests out of about 11.7 million.

## 11. Security considerations
`faulttwin_http_load` refuses any endpoint outside 127.0.0.0/8 (tested by
`bench.http_load_usage`) and rejects request paths with spaces or CR/LF, so it cannot be turned
into a tool against another host or used to inject headers. faulttwind ran on loopback with a
random API key generated per run; the key is never written to a file.

## 12. Results of the new functionality
See section 16. In short (Linux container, Clang 18, Release, medians):
- **HTTP:** faulttwind served 94.8k requests/s on `/healthz` and 68.7k requests/s on
  `/api/v1/nodes` with 16 connections and its default 2 HTTP threads, p99 0.51 ms and 0.62 ms,
  no failed request. With one connection p50 was 41 to 51 µs. With 4 HTTP threads `/healthz`
  reached 242k requests/s.
- **API in process:** `GET /api/v1/incidents/{id}` takes 4.2 µs and scales to 433k requests/s on
  4 threads; the newest 50 of 10,000 incidents take 143 µs.
- **Detection:** feature extraction plus the 5 rules cost 3.3 µs per feature vector end to end
  (about 300k vectors/s on one core); one rule-set evaluation is 132 ns.
- **Ingest:** the bounded pipeline (2 producers × 4 consumers) is 3.3× the single-threaded
  baseline when each event carries a few µs of work, and 0.17× (slower) when it carries none.

## 13. Actual build and test commands
```
scripts/run-final-benchmarks.sh gcc --quick
scripts/run-final-benchmarks.sh clang
FAULTTWIN_RESULTS_PHASE=phase-11 scripts/verify-presets.sh gcc
FAULTTWIN_RESULTS_PHASE=phase-11 scripts/verify-presets.sh clang
clang-format-18 --dry-run --Werror bench/*.cpp tests/unit/core/metrics_test.cpp
clang-tidy-18 -p <debug build> --warnings-as-errors='*' bench/api_bench.cpp bench/http_load.cpp
```
The reported benchmark run was made with the repository's `.git` moved aside, because the
container copy is not the owner's history; its `environment.json` therefore says "not a git
repository". The code is `5b55498` plus the uncommitted files listed in section 4.

## 14. Test results
Linux container, `scripts/verify-presets.sh` (logs in `results/phase-11/{gcc,clang}/`):

| Compiler | debug | release | asan-ubsan | tsan |
|---|---|---|---|---|
| GCC 13.3 | 477/477 | 481/481 | 477/477 | 477/477 |
| Clang 18.1 | 477/477 | 481/481 | 477/477 | 477/477 |

Phase 9 had 476 (debug) and 478 (release). New: `Metrics.ConcurrentLookupsCreateEachSeriesOnce`
(every preset) and the Release-only `bench.api_smoke` and `bench.http_load_usage`. Lab
integration tests skip without `FT_INTEGRATION=1`, as before. The first Clang sanitizer run
failed to link because the container lacked `libclang-rt-18-dev`; after installing it the Clang
presets were re-run and the logs above are from that run. clang-format 18 is clean on all new
and changed files.

owner's Mac (Apple M5 Pro, AppleClang 21, debug preset, 2026-11-29): 477/477 passed (24 lab
integration tests skipped). Log: `results/phase-11/macos/appleclang-debug.ctest.log`.

## 15. Sanitizer results
ASan + UBSan and TSan presets with GCC and Clang: see the table above. No new suppressions.

## 16. Benchmark results
Full tables: `results/phase-11/benchmarks/linux-clang/summary.md`. Linux container, Clang 18.1,
`-O3 -DNDEBUG`, 5 repetitions per benchmark and 3 runs of 5 s (after 1 s warm-up) per HTTP
configuration. Values are medians; the summary has min-max ranges.

### 16.1 faulttwind over loopback HTTP
Synthetic source, in-memory store, default 2 HTTP threads, access log at info (formatted, sent to
/dev/null). Client and server share the 4 vCPUs.

| path | connections | requests/s | p50 | p99 | p99.9 |
|---|---|---|---|---|---|
| `/healthz` | 1 | 22.6k | 41 µs | 84 µs | 232 µs |
| `/healthz` | 16 | 94.8k | 148 µs | 511 µs | 1.72 ms |
| `/api/v1/nodes` | 1 | 18.7k | 51 µs | 97 µs | 283 µs |
| `/api/v1/nodes` | 16 | 68.7k | 220 µs | 616 µs | 1.28 ms |
| `/api/v1/incidents?limit=50` | 16 | 70.5k | 205 µs | 580 µs | 1.53 ms |
| `/healthz`, 4 HTTP threads | 16 | 242.4k | 50 µs | 266 µs | 670 µs |
| `/api/v1/nodes`, access log off | 16 | 81.2k | 173 µs | 666 µs | 2.94 ms |

The store held 0 incidents when the HTTP runs started (the synthetic source opens incidents only
after its first fault episode, and the runs are short), so the incidents row measures the route
with an empty page. The in-process benchmarks below use a full store.

Finding: the per-request access log costs about 15% of throughput on `/api/v1/nodes` at 16
connections (68.7k vs 81.2k requests/s). It is kept on by default, because it is the audit trail
of who called what; `--log-level warn` turns it off.

### 16.2 HTTP API in process (10,000 incidents)
| request | latency | requests/s |
|---|---|---|
| `GET /healthz` | 0.65 µs | 1.53M |
| `GET /api/v1/nodes` | 4.5 µs | 221k |
| `GET /api/v1/incidents/{id}` | 4.2 µs | 239k |
| `GET /api/v1/incidents?limit=10` / `50` / `500` | 20 µs / 143 µs / 1.61 ms | 49.9k / 7.0k / 621 |
| list with a filter that matches nothing (full scan) | 493 µs | 2.0k |
| `GET /metrics` | 30 µs | 32.9k |
| `POST .../acknowledge` (auth + JSON body) | 8.3 µs | 121k |
| `GET /api/v1/incidents/{id}`, 1 / 2 / 4 / 8 threads | | 203k / 303k / 433k / 470k |
| newest 50 incidents, 1 / 2 / 4 / 8 threads | | 7.3k / 13.6k / 26.9k / 27.0k |

### 16.3 Features and detection
| benchmark | time | rate |
|---|---|---|
| rolling-window push (60 / 256 slots) | 16 ns / 15 ns | 66M / 68M per s |
| rolling-window stats (60 / 256) | 254 ns / 1.0 µs | |
| one feature vector (90 features) | 3.4 µs | 293k per s |
| 5 default rules, one node | 132 ns | 7.6M per s |
| k-NN score / perceptron score | 10.3 µs / 6 ns | |
| end to end, 900 s scenario, 3 nodes | 3.3 µs per vector (8.6-10.0 ms per scenario) | 301k vectors per s |

### 16.4 Ingest (1,000,000 events per run, capacity 1024)
| configuration | work = 0 | work = 4096 |
|---|---|---|
| single-threaded baseline | 4.94M events/s | 167k events/s |
| pipeline 1 × 1 | 1.31M | 178k |
| pipeline 2 producers × 4 consumers | 839k (0.17×) | 547k (3.27×), p99 2.49 ms |
| pipeline 4 × 8 | 715k | 541k |

These agree with Phase 2 (3.3-3.4× at work=4096, slower at work=0) on a newer commit.

### 16.5 Hardening experiment (reverted)
A first, short run (0.2 s per benchmark, 1 repetition) suggested that `GET /api/v1/incidents/{id}`
did not scale from 1 to 2 threads (183k vs 187k requests/s). Every request does two lookups in the
metrics registry under one mutex, so the hypothesis was lock contention there. The experiment
made lookups of existing series take a shared lock (`std::shared_mutex`) and only creation an
exclusive one. Before/after, GCC Release, 5 repetitions each:

| benchmark | before (mutex) | after (shared_mutex) |
|---|---|---|
| get incident, 1 / 2 / 4 / 8 threads | 168k / 264k / 491k / 539k | 175k / 244k / 467k / 493k |
| newest 50, 4 threads | 23.9k | 18.2k |

With 5 repetitions the original code already scaled (2.9× on 4 threads), and the change was not
better. The first reading was noise from a single short run on a shared host. The change was
reverted; the concurrency test written for it was kept. Raw files:
`results/phase-11/hardening/`.

### 16.6 owner's Mac
Run by the owner on 2026-11-29 with `scripts/run-final-benchmarks.sh clang`: Apple M5 Pro (15
logical CPUs), macOS (Darwin 25.6.0 arm64), AppleClang 21.0, Release, on `5b55498` plus the 7
uncommitted Phase 11 files. Load average before the run was 10.5 (the debug build had just
finished), so the first ingest rows may be slightly low. Full tables:
`results/phase-11/benchmarks/macos-clang/summary.md`. 0 failed requests of 16,050,143.

| measurement | Linux container (4 vCPU) | owner's Mac (M5 Pro) |
|---|---|---|
| HTTP `/healthz`, 16 connections | 94.8k req/s, p99 511 µs | 160.8k req/s, p99 158 µs |
| HTTP `/api/v1/nodes`, 16 connections | 68.7k req/s, p99 616 µs | 109.0k req/s, p99 273 µs |
| HTTP `/api/v1/nodes`, 1 connection, p50 | 51 µs | 35 µs |
| HTTP `/api/v1/nodes`, 16 connections, access log off | 81.2k req/s | 139.1k req/s |
| HTTP `/healthz`, 16 connections, 4 HTTP threads | 242.4k req/s | 141.9k req/s |
| API in process: get one incident | 4.2 µs | 5.0 µs |
| API in process: newest 50 of 10,000 | 143 µs | 129 µs |
| API in process: get one incident, 4 / 8 threads | 433k / 470k req/s | 480k / 527k req/s |
| detection end to end, per feature vector | 3.3 µs | 1.5 µs |
| ingest baseline, work = 0 / 4096 | 4.94M / 167k events/s | 10.59M / 435k events/s |
| ingest pipeline 2×4, work = 4096 | 547k (3.27×) | 1.55M (3.57×) |
| ingest pipeline 4×8, work = 4096 | 541k (3.23×) | 2.19M (5.04×) |
| ingest pipeline 2×4, work = 0 | 839k (0.17×) | 3.24M (0.31×) |

What the Mac adds: the pipeline keeps scaling to 4 × 8 when there are enough cores (5.0× on 15
CPUs vs 3.2× on 4), the access log costs about 22% of `/api/v1/nodes` throughput (15% in the
container), and the light-work result holds: for events with almost no work the pipeline is
still slower than one thread. One result goes the other way: on the Mac, 4 HTTP threads gave
*less* `/healthz` throughput than 2 (141.9k vs 160.8k), while in the container they gave 2.6×
more. With 16 client threads and the server on one machine, the HTTP thread count interacts with
the scheduler and the client; the default of 2 is not changed on the strength of either run.

## 17. Baseline comparison
- Ingest: the single-threaded baseline (Phase 2) is the baseline; see 16.4.
- API: there is no earlier measurement. The in-process numbers are the baseline for the
  transport cost: `/healthz` takes 0.65 µs in process and 41 µs over one HTTP connection, so
  almost all single-request latency is the network stack and the framework, not FaultTwin code.
- Hardening: before/after in 16.5.

## 18. Raw evidence artifact locations
`results/phase-11/benchmarks/linux-clang/` (`ingest.json`, `detection.json`, `api.json`,
`http.jsonl`, `http-fixture.json`, `environment.json`, `*.console.txt`, `summary.md`,
`summary.json`), `results/phase-11/hardening/`, `results/phase-11/{gcc,clang}/`.

## 19. Updated evidence ledger
Rows API-HTTP-TPUT, API-HTTP-LAT, API-INPROC, DET-COST and ING-TPUT (final) were added to
`docs/resume/evidence-ledger.md`, all MEASURED (Linux container), none independently verified.

## 20. Git status and commit SHA
Base `5b55498`. The owner committed and pushed the change set as `eed7cb2`; CI run #16 on it is
green (10m 10s), seen in the owner's GitHub Actions screenshot. This CI record is a follow-up
commit.

## 21. Known bugs and limitations
- One shared 4-vCPU container, one run of the script. The load generator and the server share
  the CPUs, so HTTP throughput is a lower bound for a dedicated server.
- Closed-loop load (each connection waits for its response) understates tail latency under a
  fixed arrival rate (coordinated omission). No open-loop test was run.
- Loopback only: no real network latency, TLS (Trantor is built without TLS, Phase 5) or
  PostgreSQL meta-db store in the HTTP runs. The meta-db store was not benchmarked.
- The HTTP incidents route ran against an empty store (16.1).
- The in-memory store walks the whole store for a filter that matches little (493 µs at 10,000
  incidents, under a reader lock). Acceptable at its bounded capacity; an index per node and rule
  would be needed for a larger store.
- clang-tidy on the new benchmark files reports only `BENCHMARK_MAIN()` macro internals, as for
  the existing benchmarks; CI runs clang-tidy on `src/` only.

## 22. Incomplete requirements
From the original Phase 11 plan, not in the trimmed plan: profiling-driven optimization rounds,
a threat model, security and sanitizer campaigns, and the full Experiment 2 overload protocol
(criterion 2.11 is closed as out of scope). Phases 7, 8 and 10 were dropped.

## 23. Questions requiring architecture review
- Should the access log be sampled (for example every 10th successful read) instead of on or
  off, to keep most of the 15% while still auditing writes?
- Should the default HTTP thread count follow the CPU count? 4 threads gave 2.6× the `/healthz`
  throughput of the default 2 in the container but 0.88× on the Mac (§16.6), so this needs a
  test with the client on another machine first.

## 24. Practical learning exercises
1. Run `faulttwin_http_load` with 64 connections and explain where p99 goes and why (queueing).
2. Add an open-loop mode (fixed request rate) and compare its p99 with the closed-loop p99.
3. Add a per-node index to `MemoryIncidentStore` and re-run `BM_ApiListIncidentsNoMatch`.

## 25. Interview questions with explanations
- *Why did you revert your optimization?* Because the before/after run with 5 repetitions showed
  no gain. The original signal came from one short run on a shared machine. Keeping a change that
  does not measurably help adds risk and code for nothing.
- *Why measure the API both in process and over HTTP?* In process isolates our code (4.2 µs per
  incident read); over HTTP gives what a client sees (about 50 µs at one connection). The
  difference shows the transport dominates, so optimizing JSON rendering would not help clients.
- *What is coordinated omission?* A closed-loop client waits for each response, so when the server
  stalls it also stops sending, and the stall is recorded once instead of for every request that
  would have arrived. Our p99 is therefore optimistic.
- *Why is the pipeline slower than one thread for cheap events?* With about 0.2 µs of work per
  event, the queue handoff (locks, wake-ups, cache traffic) costs more than the work it spreads.

## 26. Phase acceptance criteria and current status
See `docs/architecture/acceptance-criteria.md`, Phase 11 (trimmed): 11.1 to 11.7.
