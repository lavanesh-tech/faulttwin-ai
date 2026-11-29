# FaultTwin: Full Project Write-up (start to finish)

Self-contained summary of my project FaultTwin (repository: https://github.com/lavanesh-tech/faulttwin-ai), written 2026-11-29. I am the sole developer. I am a new graduate looking for a full-time Software Engineer I role in the USA. Every number below comes from a result file committed in the repository.

# Part A: The project

FaultTwin is a C++20 reliability platform that watches a PostgreSQL cluster, injects real failures
into it in a safe lab, and measures how fast each failure is detected and recovered. Its headline
finding: in 74 chaos runs no acknowledged write was lost, but 60% of the seconds where users were
hurt raised no alert at all.

## 1. The real-world problem

Companies run databases as a primary with replicas. When something breaks (a crashed node, a slow
network, a stuck replica), two things matter to the business: did we lose any customer data, and
how long were customers hurt before anyone noticed? Most teams only find their monitoring blind
spots during a real outage, which is the most expensive time to learn it.

FaultTwin answers those questions before an outage. It breaks a lab cluster on purpose, in 37
controlled ways, and records what the database did, what the monitor saw, and what the users felt.

## 2. Business use and impact

- **Find monitoring blind spots early.** Client-side network faults (the path between the app and
  the database) were never alerted on: 184 seconds of user impact, 0 alerts. A team would add
  client-side probes before an outage, not after.
- **Prove data safety.** 83,533 acknowledged writes across 74 runs, 0 lost: evidence for an RPO of
  zero under these faults.
- **Check recovery targets.** All 74 runs met the 60-second RTO; median recovery was 1.0 s after
  the fault was removed.
- **Give on-call engineers a fast API.** The incident API served 109.0k requests per second on my Mac with 0 failures across 16,050,143 requests.

## 3. Architecture (data flow)

1. **PostgreSQL lab** (Docker Compose): one primary and two streaming replicas, PostgreSQL 17.12
   pinned by digest. Toxiproxy sits on every network path (client, replication, monitoring), so
   network faults need no privileges.
2. **Collector** (`faulttwin-monitor`): connects with a read-only, least-privilege role, reads the
   PostgreSQL statistics views once per second, and tags every value with a quality (ok, missing,
   stale, invalid, not applicable).
3. **Ingest pipeline**: a bounded multi-producer, multi-consumer queue with backpressure,
   validation, and duplicate and out-of-order checks.
4. **Features and detection**: rolling-window statistics (90 features per node) feed a rule
   engine with sustain, hysteresis, cooldown and stale-data detection.
5. **Incidents and API** (`faulttwind`): alerts become incidents stored in a separate PostgreSQL
   meta-database and served over a versioned REST API (Drogon), with Prometheus metrics and JSON
   logs.
6. **Fault controller** (`ft-faultctl`): the only privileged process. It injects 13 kinds of
   faults and refuses unless 11 safety guards pass.
7. **Chaos runner** (`faulttwin-chaos`): runs scenario files, generates load, records ground truth
   and labelled datasets.
8. **Recovery evaluator** (`faulttwin-recovery`): turns recorded runs into incident timelines:
   time to detect, time to recover, user-impact seconds, RTO and RPO.

Size (2026-11-29, `19a5105`): about 24,300 lines of C++20 in `src/` and `include/`, about 8,900
lines of tests, 26 ADRs, 37 scenario files.

## 4. What each phase built and why

| Phase | What was built | Why it matters | Key result |
| --- | --- | --- | --- |
| 0. Design | Requirements, architecture overview, ADRs 1 to 9, metric definitions, experiment protocols, acceptance criteria | Decide what "good" means before writing code, so results cannot be cherry-picked | Every metric has an ID and a definition before it is measured |
| 1. Foundation | CMake presets (debug, release, ASan+UBSan, TSan), GCC and Clang, clang-tidy, clang-format, GoogleTest, CI; telemetry types valid by construction; synthetic data CLI | Bad input cannot become a valid sample, and missing data is never treated as 0 | All presets pass on Linux; macOS debug passes; CI green on run #1 |
| 2. Concurrent ingestion | `BoundedQueue<T>` (block, reject-newest, drop-oldest), `IngestPipeline` with `std::jthread` and `stop_token`, a single-threaded baseline doing identical work, Google Benchmark | Telemetry must not grow memory without limit during an incident | 3.4x faster than one thread for CPU-heavy events; slower (0.42x) for near-zero work |
| 3. PostgreSQL monitoring | 3-node lab, read-only `ft_monitor` role, libpq collector with RAII and client and server deadlines, `faulttwin-monitor` | A frozen server must cost one timeout, not hang the monitor | 900/900 collections succeeded; database throughput impact within noise |
| 4. Detection | Event-time rolling windows (Welford), versioned 90-column feature schema, rule engine (sustain, hysteresis, cooldown, three-valued logic for missing data), evaluation harness; naive, k-NN and perceptron comparisons | Fewer noisy alerts; a dead node is stale, not healthy | Synthetic data: tuned rules F1 0.996 vs naive threshold 0.900 |
| 5. Persistence, API, observability | Incident model, memory and PostgreSQL stores, recorder with an ordered retry queue, `/api/v1` with strict validation and Bearer auth, Prometheus metrics with bounded labels, JSON logs with secret redaction | On-call engineers need a reliable record and API, even when the store is down | 25/25 integration tests; sanitizers clean |
| 6. Chaos engineering | `ft-faultctl` (13 fault kinds, 11 guards, audit log, auto-revert), Toxiproxy on every path, chaos runner, 37 scenarios, labelled datasets | Real failures, with ground truth, done safely | 74 runs, 72/74 matched predictions, 0 acknowledged writes lost, 74/74 recovered |
| 7. ML | Dropped 2026-11-29 | SWE focus | Not built |
| 8. Digital-twin simulator | Dropped 2026-11-29 | SWE focus | Not built |
| 9. Recovery evaluation | `faulttwin-recovery`: incident timelines from the 74 recorded runs; byte-identical output checked on every build | Turn raw runs into business metrics | 60.2% of user-impact seconds unalerted; median detect 3.8 s; median recover 1.0 s |
| 10. AI summary and dashboard | Dropped 2026-11-29 | SWE focus | Not built |
| 11. Benchmark pass | One script measuring ingest, detection, the API in process and over HTTP; in-tree HTTP load generator; one hardening experiment | Know the real cost and speed of the final system | Mac: 109.0k req/s on `/api/v1/nodes`, p99 0.27 ms, 0 failed of 16.05M |

## 5. Key design decisions (ADRs)

| Decision | Choice | Trade-off accepted |
| --- | --- | --- |
| Process layout (ADR-0002) | One modular C++ daemon plus one separate privileged fault controller | Simpler than microservices; the dangerous part is isolated |
| Transport (ADR-0003, 0022) | REST/JSON now, gRPC deferred | No cross-process telemetry stream exists yet, so gRPC would be cost with no benefit |
| Queue (ADR-0006) | Mutex ring buffer, three overload policies; nothing silently destroyed | A lock-free queue could be faster, but this one is fully accounted and easy to prove correct |
| Telemetry model (ADR-0010) | "Parse, don't validate"; missing is not zero; errors are values | More types, but invalid data cannot reach detection |
| Ingest semantics (ADR-0012) | One shared `EventProcessor` for the pipeline and the baseline | Makes the speed comparison fair |
| Collector (ADR-0015) | libpq in RAII, async queries with deadlines, one read-only transaction | A down node costs up to 2 s per cycle, but never hangs |
| Features (ADR-0016) | Event time, not arrival time; versioned schema fingerprint | Late data is refused and counted |
| Rules (ADR-0017) | Sustain, hysteresis, cooldown, three-valued logic; tune on validation seeds, test once | Slightly slower to alert, far fewer false alerts |
| Metrics and logs (ADR-0019) | In-tree Prometheus registry with label limits, JSON logs | Small code to own; untrusted labels cannot grow memory |
| Incident store (ADR-0020) | Separate PostgreSQL meta-db; bounded memory store for tests | One more container; monitoring data never touches the monitored database |
| HTTP framework (ADR-0021) | Drogon pinned by commit, no TLS in the lab | About 50 s more build time; TLS left for later |
| Fault safety (ADR-0023) | One privileged process, 11 guards on every request, audit log, auto-revert | Extra plumbing, but faults cannot leave the lab |
| Datasets (ADR-0024) | Two observation paths: monitored (what the monitor sees) and oracle (ground truth) | Doubles sampling, but makes blind spots measurable |
| Recovery (ADR-0025) | Evaluate recorded runs; integer rounding so Linux and macOS match byte for byte | No new lab runs needed; reproducible on every build |
| Benchmarks (ADR-0026) | One script, Release only, 5 repetitions, small in-tree load generator | Loopback only; client and server share CPUs |

Design-only ADRs for parts never built: a custom time-series store (0005), the deterministic
simulator (0007), the ML model (0008) and LLM explanations (0009).

## 6. Measured results

| Area | Result | Where measured | Evidence |
| --- | --- | --- | --- |
| Data safety | 0 of 83,533 acknowledged writes lost, 74/74 runs | Linux container lab, 1 campaign | `results/phase-06/datasets/index.csv`, `campaign.json` |
| Chaos coverage | 37 scenarios x 2 = 74 runs; 72/74 outcomes matched predictions; 37/37 repeats consistent | same | `campaign.json` |
| Detection gap | 445 of 739 user-impact s (60.2%) before any alert; client-path network 184 s, 0 alerts | same | `results/phase-09/recovery/summary.json`, `by-category.csv` |
| Time to detect | median 3.8 s over 24 detected runs | same | `summary.json` |
| Recovery | median 1.0 s, max 15.4 s after the fault was removed; RTO (60 s) 74/74; RPO 0 74/74 | same | `summary.json` |
| Unserved writes | 5,579 of 57,860 (9.6%) during faults | same | `summary.json` |
| HTTP API | 109.0k req/s on `/api/v1/nodes`, 160.8k on `/healthz`; p99 0.27 / 0.16 ms; 0 failed of 16,050,143 | My Mac, Apple M5 Pro, AppleClang 21 | `results/phase-11/benchmarks/macos-clang/` |
| Ingest | 5.04x (4 x 8 threads) over one thread for CPU-heavy events; 0.31x for near-zero work | same | same |
| Detection cost | 1.5 us per feature vector (features + 5 rules) | same | same |
| Tests | 477 pass on GCC 13 and Clang 18 (debug, ASan+UBSan, TSan; 481 in release) and AppleClang 21 (debug); CI run #16 green | Linux, Mac, GitHub Actions | `results/phase-11/{gcc,clang,macos}/` |

## 7. Limitations

- One small lab: three nodes on one Docker host. The numbers describe this lab, not PostgreSQL in
  general or production.
- The 74-run campaign ran once, in a Linux cloud container. One scenario was re-run on macOS and
  matched; the recovery numbers reproduce byte for byte from the recorded data on Linux, macOS and
  CI, but the full campaign has not been repeated on another machine.
- Detection uses rules only. The Phase 4 F1 scores are on synthetic data; on real faults the rules
  caught 28 of 82 fault steps.
- The monitor cannot see client-path faults or container CPU, so those were never detected. That
  is a finding, not a hidden bug.
- Recovery is PostgreSQL recovering by itself after a fault is removed. There is no automatic
  failover, so it must not be called MTTR.
- Benchmarks are loopback, no TLS, in-memory store, closed loop; client and server share the CPU.
- No result is independently verified by another person.

## 8. What was dropped and why

On 2026-11-29 I cut three planned phases to focus on software engineering roles: Phase 7
(ML failure prediction with C++ inference), Phase 8 (a digital-twin replay simulator) and Phase 10
(an AI incident summary and dashboard). The repository name still says "AI" because that was the
original plan; the project is best described as a reliability and chaos-engineering platform.

## 9. Timeline and evidence per phase

| Phase | Commits | Tests at the end of the phase | CI |
| --- | --- | --- | --- |
| 0 + 1. Design and foundation | `3223488`, `b36a903`, `d65152f` | 4 presets pass on GCC and Clang; macOS debug | run #1 green |
| 2. Concurrent ingestion | `3539c5c`, `f0624a4` | macOS debug 114/114, release 115/115; TSan clean | run #3 green |
| 3. PostgreSQL monitoring | `09d2e74`, `6e23c81`, `8f1dbb2` | macOS debug 179/179, integration 7/7 | run #6 green |
| 4. Features and detection | `34879bf`, `6209dee` | 246/246, integration 8/8 | run #8 green |
| 5. Persistence, API, observability | `3548ec2`, `c96a6c4`, `b4536a4` | 342/342, integration 25/25 | runs #10, #11 green |
| 6. Chaos engineering | `da972e4` | 466/466, integration 26/26 | run #13 green |
| 9. Recovery evaluation | `7bfbe3a`, `5b55498` | 476/476 | run #15 green |
| 11. Benchmark pass | `eed7cb2`, `19a5105` | 477/477 (481 in release) | run #16 green |

Every phase ended with a written report, acceptance criteria checked against saved output, a
build and test run on Linux (GCC and Clang, four presets) and on my Mac, and my review before the
next phase started.

## 10. Repository map

- `include/faulttwin/`, `src/`: the libraries and programs (telemetry, concurrency, ingest,
  collectors, features, detection, storage, api, observability, faults, chaos, eval)
- Programs: `faulttwin-synth`, `faulttwin-monitor`, `faulttwin-detect`, `faulttwind`,
  `ft-faultctl`, `faulttwin-chaos`, `faulttwin-recovery`
- `scenarios/`: the 37 chaos scenario files
- `tests/`: unit (GoogleTest), integration (against the Docker lab), CLI determinism checks
- `bench/`: Google Benchmark suites and the HTTP load generator
- `compose.yaml`, `lab/`, `infra/`: the PostgreSQL lab, Toxiproxy, Prometheus and Grafana
- `docs/`: 26 ADRs, architecture, metric definitions, phase reports, evidence ledger
- `results/`: raw logs and measurements for every phase

# Part B: Resume bullets

Every number below was re-checked against the committed result files on 2026-11-29 (commit
`19a5105`). The source of each one is in the Phase 12 section of
`evidence-ledger.md`. Structure: action + problem + solution + measured
outcome.

## Project heading

**FaultTwin: PostgreSQL Reliability and Chaos Engineering Platform** | C++20, PostgreSQL, Docker,
REST API, Prometheus, GitHub Actions | github.com/lavanesh-tech/faulttwin-ai

## Main bullets (pick 4 or 5)

1. Built a C++20 reliability platform (about 24k lines) that monitors a 3-node PostgreSQL
   primary-replica cluster, detects failures and stores incidents behind a versioned REST API, as
   the sole developer.
2. Designed a guarded chaos-engineering framework (37 failure scenarios, 13 fault types, 11 safety
   checks) using Docker and Toxiproxy; across 74 runs, verified 0 of 83,533 acknowledged writes
   lost and 100% of runs within a 60-second recovery target.
3. Built a recovery evaluator that found 60% of user-impact time raised no alert and client-side
   network faults were never detected, turning chaos runs into actionable monitoring gaps.
4. Load-tested the C++ HTTP incident API at 109k requests/s with 0.27 ms p99 latency and 0 failed
   requests across 16M, using a custom keep-alive load generator.
5. Engineered a bounded multi-threaded ingestion pipeline with backpressure (block, reject,
   drop-oldest policies) that ran 5x faster than a single thread on CPU-heavy work, and documented
   where it is slower.
6. Wrote 477 automated tests (GoogleTest) passing on GCC, Clang and AppleClang, clean under
   AddressSanitizer, UBSan and ThreadSanitizer, enforced in a GitHub Actions CI pipeline.

## Short version (3 bullets)

1. Built a C++20 PostgreSQL reliability platform with monitoring, rule-based failure detection and
   a REST API serving 109k requests/s at 0.27 ms p99 with 0 failures across 16M requests.
2. Ran 74 guarded chaos experiments across 37 failure scenarios with Docker and Toxiproxy: 0 of
   83,533 acknowledged writes lost, every run recovered within the 60-second target.
3. Measured that 60% of user-impact time went unalerted, exposing a client-side monitoring blind
   spot; 477 tests pass under ASan, UBSan and TSan in GitHub Actions CI.

## Skills line (ATS keywords)

C++20, C++17, multithreading, concurrency, STL, CMake, GoogleTest, Google Benchmark, PostgreSQL,
SQL, libpq, Docker, Docker Compose, REST APIs, Linux, macOS, Git, GitHub Actions, CI/CD,
Prometheus, Grafana, AddressSanitizer, ThreadSanitizer, clang-tidy, chaos engineering, distributed
systems, observability.

## Rules

- Only numbers that appear in a committed result file.
- 109k requests/s and 16M requests are from my Mac (Apple M5 Pro, loopback, closed loop).
- The chaos numbers come from one 74-run campaign in a Linux container lab. Re-running it on the
  Mac (`scripts/run-chaos-campaign.sh build/debug --repeat 2 --out <dir>`, about 76 minutes) would
  let me say I reproduced it.
- Not claimed: ML, prediction, AI, production use, or a downtime reduction. None were measured.

# Part C: Interview prep

Practise the pitch out loud until it fits in 60 seconds, then learn the STAR story and the ten
questions. Every answer uses only numbers from the walkthrough.

## 1. The 60-second pitch

"Companies lose money when their database fails and nobody notices. I wanted to measure that gap
before an outage, not during one. So I built FaultTwin, a C++20 platform that monitors a
three-node PostgreSQL cluster, detects failures with a rule engine, and stores incidents behind a
REST API.

The interesting part is the chaos lab. I wrote a guarded fault controller that can crash nodes,
pause them, and slow or cut the network, with 11 safety checks so it can never touch anything
outside the lab. I ran 37 scenarios twice, 74 runs. The good news: 0 of 83,533 acknowledged writes
were lost, and every run recovered inside the 60-second target. The surprising news: 60% of the
time users were affected, no alert had fired, and client-side network faults were never detected
at all, because the monitor only looks from the database side.

I also load-tested the API at 109,000 requests per second with sub-millisecond p99 and zero
failures, and the code has 477 tests running under sanitizers in CI."

## 2. STAR story: "Tell me about a project you are proud of"

- **Situation:** My detection rules looked excellent on synthetic data (F1 0.996). I did not trust
  that, because synthetic faults are easy to separate.
- **Task:** Find out how well the monitoring really works against real PostgreSQL failures, and
  measure it in business terms: lost data, recovery time, and time users were hurt without an
  alert.
- **Action:** I built a lab-only fault controller with 11 guards and an audit log, routed every
  network path through Toxiproxy, and wrote 37 scenario files with predicted outcomes. I sampled
  the cluster on two paths: what the monitor sees, and a ground-truth oracle path no fault touches.
  Then I wrote an evaluator that turns each run into an incident timeline, with output
  byte-identical on Linux and macOS so it is checked on every build.
- **Result:** 74 runs, 72 matched my predictions, 0 acknowledged writes lost, median recovery
  1.0 s. But only 28 of 82 fault steps were detected, and 60% of user-impact seconds had no alert.
  The fix is clear: client-side probes and container CPU telemetry. The lesson: measure against
  ground truth, not against your own test data.

## 3. Second story: a decision backed by measurement

In the final benchmark pass I suspected lock contention in the metrics registry and tried a
`std::shared_mutex`. Before and after, with 5 repetitions: no gain, inside the noise. I reverted
it and kept a concurrency test. Use it for "a time you were wrong" or "how do you optimize?".

## 4. Likely questions and answers

1. **Why C++?** Monitoring sits next to the database and must not steal its CPU. C++ gives
   predictable latency and control over memory. Detection costs 1.5 us per node per tick on my
   Mac.
2. **How does your queue work, and why not lock-free?** A fixed ring buffer with one mutex and two
   condition variables, three overload policies, `stop_token` cancellation. Every refused item is
   handed back and counted, so nothing is lost silently. Lock-free can be faster but is much harder
   to prove correct; I measured first.
3. **Your pipeline is slower than one thread for light work. Why?** At about 0.2 us of work per
   event, hand-off and cache traffic between cores cost more than the work. With heavy work it is
   5x faster. Concurrency pays only when work per item outweighs coordination.
4. **How did you make fault injection safe?** One privileged process holds Docker access. It checks
   11 guards on every request (lab environment, private token, allow-listed target, loopback only,
   duration limits), writes an audit log, and auto-reverts every fault.
5. **How do you know no data was lost?** The load generator records every write the database
   acknowledged. After each run every acknowledged write is checked on the primary, and replicas
   must converge. 83,533 acknowledged, 0 missing.
6. **Why was detection so low on real faults?** The monitor looks from the database side, so a slow
   network between the app and the database looks healthy to it, and there is no container CPU
   telemetry. The fix is client-side synthetic probes.
7. **How did you handle missing data?** Missing is never zero. Every value carries a quality. Rules
   use three-valued logic: unknown data neither triggers nor clears an alert, and a dead node is
   reported as stale.
8. **How did you test concurrency bugs?** ThreadSanitizer and AddressSanitizer on GCC and Clang,
   stress tests with 4 producers and 4 consumers, all in CI.
9. **How would you scale this to 1,000 databases?** Collect in parallel instead of sequentially,
   move collectors next to the databases and stream with gRPC (deferred until a cross-process
   stream exists), and shard the incident store.
10. **What would you do next?** Client-side probes to close the blind spot, container metrics, TLS,
    automated failover tests, and a repeat of the campaign on other hardware.

## 5. Talking about trade-offs and limitations honestly

- Say the limitation before they find it: "one three-node lab, one campaign, not production."
- Say where a number comes from: "109k requests per second on my M5 Pro over loopback, closed
  loop."
- "Recovery" means PostgreSQL recovering after the fault was removed, not an automated failover.
  Do not call it MTTR.
- On the name: "It started with ML and a simulator in scope. I cut them to go deep on the systems
  side, and the measurements are the part I trust."
- On AI help: say you used AI tools for help and review, like a pair programmer, and that you can
  explain and defend every design choice.

## 6. Checklist before interviews

- [ ] Re-read ADR-0006, 0012, 0023 and 0025; they are the most likely deep-dive topics.
- [ ] Start the lab (`docker compose up -d --wait`) and do one quick chaos run so you can demo it.
- [ ] Optional: re-run the full 74-run campaign on your Mac (about 76 minutes).
