# FaultTwin: Project Walkthrough (Phases 0 to 11)

FaultTwin is a C++20 reliability platform that watches a PostgreSQL cluster, injects real failures
into it in a safe lab, and measures how fast each failure is detected and recovered. Its headline
finding: in 74 chaos runs no acknowledged write was lost, but 60% of the seconds where users were
hurt raised no alert at all.

Companion documents: [resume bullets](resume/resume-bullets.md),
[interview prep](resume/interview-prep.md), [evidence ledger](resume/evidence-ledger.md),
[verified results](evaluation/verified-results.md), [limitations](evaluation/limitations.md).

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
- **Give on-call engineers a fast API.** The incident API served 109.0k requests per second on the
  owner's Mac with 0 failures across 16,050,143 requests.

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
| HTTP API | 109.0k req/s on `/api/v1/nodes`, 160.8k on `/healthz`; p99 0.27 / 0.16 ms; 0 failed of 16,050,143 | Owner's Mac, Apple M5 Pro, AppleClang 21 | `results/phase-11/benchmarks/macos-clang/` |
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

On 2026-11-29 the owner cut three planned phases to focus on software engineering roles: Phase 7
(ML failure prediction with C++ inference), Phase 8 (a digital-twin replay simulator) and Phase 10
(an AI incident summary and dashboard). The repository name still says "AI" because that was the
original plan; the project is best described as a reliability and chaos-engineering platform.
