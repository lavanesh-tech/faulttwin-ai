# FaultTwin AI — Acceptance Criteria by Phase

Phase numbering follows the owner's master specification (Phases 0–12). A phase is complete only
when every criterion is met, verified by a command whose real output is saved, **and the owner has
approved it after technical review**. Targets marked *(T)* are planning targets from
`docs/evaluation/metric-targets.md`: the criterion is "measured and reported honestly", never "the
target was hit".

Status legend: ✅ met (evidence linked) · ⏳ not yet verified · ❌ not met · — not applicable yet.

## Phase 0 — Architecture and evaluation design
| # | Criterion | Status |
|---|---|---|
| 0.1 | Scope, business problems, MVP boundaries documented (`docs/architecture/requirements.md`) | ✅ |
| 0.2 | Architecture, module boundaries and safety model documented (`docs/architecture/overview.md`) | ✅ |
| 0.3 | Metric definitions, baselines, experiment protocols, targets (`docs/evaluation/`) | ✅ drafted |
| 0.4 | ADRs for decisions with real alternatives (`docs/adr/`) | ✅ |
| 0.5 | Owner approval after review | ✅ approved 2026-11-25 |

## Phase 1 — C++20 engineering foundation
| # | Criterion | Status | Evidence |
|---|---|---|---|
| 1.1 | Root `CMakeLists.txt` and `CMakePresets.json`; in-source builds rejected | ✅ | files |
| 1.2 | C++20 library (`faulttwin_telemetry`) and executable (`faulttwin-synth`) targets | ✅ | `src/` |
| 1.3 | GoogleTest pinned to a commit SHA | ✅ | `cmake/Dependencies.cmake` |
| 1.4 | Debug and Release presets build and pass tests with GCC and Clang on Linux | ✅ | `results/phase-01/{gcc,clang}/{debug,release}.log` |
| 1.5 | Separate ASan+UBSan and TSan presets build and pass tests with GCC and Clang on Linux | ✅ | `results/phase-01/*/{asan-ubsan,tsan}.log` |
| 1.6 | Strict warnings with `-Werror` for first-party code only; build is warning-free | ✅ | build logs |
| 1.7 | Telemetry model has every field required by the specification | ✅ | `telemetry_sample.hpp` |
| 1.8 | Every required validation case has a deterministic unit test | ✅ | `tests/unit/validation_test.cpp`, `node_id_test.cpp`, `node_role_test.cpp` |
| 1.9 | Missing replication lag is distinguishable from zero lag, with tests | ✅ | `MissingLagOnReplicaIsNotZeroLag`, `ZeroLagOnReplicaIsAMeasurement` |
| 1.10 | Synthetic CLI runs, is deterministic for a seed, and self-checks against injected ground truth | ✅ | `cli.deterministic_output`, `cli.ground_truth_matches` |
| 1.11 | clang-format clean; clang-tidy clean on first-party sources with the committed config | ✅ | phase report §12–14 |
| 1.12 | Linux GitHub Actions workflow exists | ✅ | `.github/workflows/ci.yml` |
| 1.13 | **The workflow has actually run green on GitHub** | ✅ run #1 on `b36a903`, 10/10 jobs, 4m 45s | [run 45714766090](https://github.com/lavanesh-tech/faulttwin-ai/actions/runs/45714766090) |
| 1.14 | Builds and tests on the owner's macOS machine | ✅ debug, 57/57, AppleClang 21 | `results/phase-01/macos/appleclang-debug.log` |
| 1.15 | README, ADRs, metric definitions, evaluation plan, evidence ledger with no results | ✅ | `docs/` |
| 1.16 | No AI listed as author/co-author anywhere; no commits made by the assistant | ✅ | phase report §20 |
| 1.17 | Owner approval after independent review | ✅ approved 2026-11-25 ("next") | |

## Phase 2 — Concurrent telemetry ingestion
| # | Criterion | Status | Evidence |
|---|---|---|---|
| 2.1 | Bounded thread-safe queue with explicit overload policies (block with timeout, reject newest, drop oldest) | ✅ implemented, tested | `bounded_queue.hpp`, `bounded_queue_test.cpp` |
| 2.2 | Counters for attempted/accepted/processed/rejected/dropped; nothing discarded silently (refused/evicted/abandoned items handed back) | ✅ tested | `IngestCounters`, `QueueStats`, exactly-once stress tests, `invariant_ok` in every benchmark run |
| 2.3 | Producers/consumers with `std::jthread` and `std::stop_token` | ✅ tested | `pipeline.hpp`, `pipeline_test.cpp` |
| 2.4 | Graceful shutdown with a drain deadline | ✅ tested | `ShutdownDeadlineAbandonsAndReturnsUnprocessedEvents`, `CancelledConsumerHandsBackTheRestOfItsBatch` |
| 2.5 | Cancellation and timeout tests | ✅ tested | `*TimesOut*`, `*Cancelled*` tests |
| 2.6 | Duplicate, invalid and out-of-order policies with tests | ✅ tested | `order_tracker_test.cpp`, `Policies/PipelinePolicyTest.*` |
| 2.7 | Concurrency stress tests pass under TSan (GCC and Clang, Linux) | ✅ tested | `results/phase-02/{gcc,clang}/tsan.log`, `results/phase-02/tsan-repeat/` |
| 2.8 | All presets pass with GCC and Clang on Linux | ✅ tested | `results/phase-02/{gcc,clang}/*.log` |
| 2.9 | Single-threaded baseline implemented with identical work | ✅ tested | `baseline.hpp`, `BaselineTest.MatchesThePipelineOnTheSameInput` |
| 2.10 | Release benchmarks recorded per Experiment 1 with machine-readable output and environment metadata *(T)* | ✅ measured (cloud container only; deviations recorded in `experiment-protocols.md`) | `results/phase-02/benchmarks/` |
| 2.11 | Experiment 2 (overload) recorded *(T)* | ⏳ reduced version only; full protocol out of scope of the trimmed plan (ADR-0026) | `overload-*.json`; full protocol NOT RUN |
| 2.12 | Builds and tests on the owner's macOS machine | ✅ debug 114/114, release 115/115, AppleClang 21 | `results/phase-02/macos/appleclang-{debug,release}.ctest.log` |
| 2.13 | CI green on GitHub with the Phase 2 code | ✅ CI run #3 on `3539c5c` green (4m 59s, seen in the owner's GitHub Actions screenshot) | GitHub Actions run #3 |
| 2.14 | No AI authorship; no assistant commits | ✅ | phase report §20 |
| 2.15 | Owner approval after independent review | ⏳ | |

## Phase 3 — PostgreSQL monitoring
| # | Criterion | Status | Evidence |
|---|---|---|---|
| 3.1 | Docker Compose lab: primary + 2 streaming replicas, PostgreSQL version pinned, isolated network, ports on localhost only | ✅ implemented, tested (Linux container) | `compose.yaml`, ADR-0014, `LabClusterTest.Topology` |
| 3.2 | Least-privilege read-only monitoring role, denials proven on a live server | ✅ tested | `lab/primary/init/10-faulttwin-lab.sh`, `MonitoringRoleIsReadOnlyAndLeastPrivileged` |
| 3.3 | Secrets only in `.env` (git-ignored), `.env.example` committed, no password in argv, logs or `postgresql.auto.conf` | ✅ implemented, checked | `.env.example`, `scripts/lab-init-env.sh`, replica entrypoint check, `cli.monitor_requires_password` |
| 3.4 | Collectors: availability, connections, transaction throughput, query latency, WAL, replication state and lag, replay positions, role, topology | ✅ tested | `pg_collector_test.cpp`, `rates_topology_test.cpp`, `LabClusterTest.*` |
| 3.5 | Linux resource monitoring (CPU, memory, load, disk) | ✅ tested | `linux_resources_test.cpp` |
| 3.6 | Missing, stale, invalid and not-applicable telemetry distinguished from healthy values | ✅ tested | `Reading<T>`, `StalenessIsSeparateFromMissing`, `GarbageValuesAreInvalidNotZero`, `CounterResetIsInvalidNotNegative` |
| 3.7 | Error handling: refused, auth, permission, timeout, unexpected result, missing extension | ✅ tested | `pg_collector_test.cpp`, `LibpqSessionTest.*` |
| 3.8 | Integration test: stopped replica detected as down and recovers | ✅ tested (Linux container) | `StoppedReplicaIsDetectedAsDownAndRecovers`, `results/phase-03/integration/` |
| 3.9 | Integration test: frozen replica costs one deadline, no hang | ✅ tested (Linux container) | `PausedReplicaTimesOutInsteadOfHanging` |
| 3.10 | Integration tests skip cleanly without Docker (`FT_INTEGRATION` unset) | ✅ tested | normal preset runs report 5 tests Skipped |
| 3.11 | All presets pass with GCC and Clang on Linux; clang-tidy and clang-format clean | ✅ tested (Linux container): 4 presets × 2 compilers; tidy and format clean | `results/phase-03/{gcc,clang}/*.log` |
| 3.12 | Collection success, coverage, cost, freshness and throughput impact measured *(T)* | ✅ measured (cloud container only) | `results/phase-03/collection/linux-x86_64-container/` |
| 3.13 | Builds, tests and runs the lab on the owner's Mac (Apple Silicon) | ✅ owner-run on Apple Silicon, AppleClang, libpq 19.0 (Homebrew), Docker 29.6.2 / Compose v5.3.1: debug 179/179 (5 lab tests skipped), integration 7/7, monitor 3 cycles 100 % success | `results/phase-03/integration/macos-arm64.log` |
| 3.14 | CI green with the Phase 3 workflow (including the integration job) | ✅ CI run #6 on `6e23c81` green (5m 17s, seen in the owner's GitHub Actions screenshot); run #5 on `09d2e74` stopped after 1m 38s with a grey "!" status, most likely cancelled when #6 started (not confirmed) | GitHub Actions run #6 |
| 3.15 | No AI authorship; no assistant commits | ✅ | phase report §20 |
| 3.16 | Owner approval after independent review | ✅ approved by the owner ("next", 2026-11-26) | project chat |

## Phase 4 — Time-series features and anomaly detection
| # | Criterion | Status | Evidence |
|---|---|---|---|
| 4.1 | Event-time rolling windows (mean, variance, min, max, rate, slope, missing ratio, age) with documented complexity and numerically stable variance (Welford) | ✅ tested | ADR-0016, `rolling_window_test.cpp`, golden fixture |
| 4.2 | Missing, stale, invalid and not-applicable data handled explicitly (never turned into 0) | ✅ tested | `feature_extractor_test.cpp` |
| 4.3 | Versioned feature schema with pinned fingerprint; deterministic extraction | ✅ tested | `FeatureExtractorTest.*`, `cli.detect_deterministic` |
| 4.4 | Rule baseline: thresholds, sustained violations, hysteresis, cooldown, multi-signal rules, severity and escalation, stale-telemetry detection | ✅ tested | ADR-0017, `rule_engine_test.cpp` |
| 4.5 | Thresholds tuned on validation scenarios only; test splits evaluated once; overlapping splits refused | ✅ tested | `faulttwin-detect evaluate`, `cli.detect_rejects_overlapping_splits` |
| 4.6 | Detection quality measured against ground truth (precision, recall, F1, false alerts/h, latency) with a naive baseline | ✅ measured (synthetic scenarios only) | `results/phase-04/detection/` |
| 4.7 | k-NN and perceptron comparison detectors (owner request), trained and thresholded without test leakage | ✅ tested, measured (synthetic) | ADR-0018, `learned_test.cpp` |
| 4.8 | Online detection on the live lab (`faulttwin-monitor --detect`): stopped replica raises and resolves `telemetry_stale` | ✅ tested (Linux container) | `results/phase-04/integration/` |
| 4.9 | All presets pass with GCC and Clang on Linux; clang-tidy and clang-format clean | ✅ tested (Linux container) | `results/phase-04/{gcc,clang}/` |
| 4.10 | Benchmarks for windows, extraction, rules and learned scoring | ✅ measured (cloud container only) | `results/phase-04/benchmarks/` |
| 4.11 | Builds and tests on the owner's Mac | ✅ owner-run (Apple Silicon, AppleClang): debug 246/246 after a test-only fix (the golden-hash test hashed the raw `system_clock` tick count, which differs between libstdc++ and libc++); integration 8/8; `summary.json` byte-identical to Linux | `results/phase-04/integration/darwin-arm64.log` |
| 4.12 | CI green with the Phase 4 workflow | ✅ CI run #8 on `34879bf` green (6m 4s, seen in the owner's GitHub Actions screenshot), including the step that reproduces the committed detection results byte for byte | GitHub Actions run #8 |
| 4.13 | No AI authorship; no assistant commits | ✅ | phase report §20 |
| 4.14 | Owner approval after independent review | ✅ approved by the owner on 2026-11-28 ("next") | `docs/PROGRESS.md` |

## Phase 5 — Persistence, APIs and observability
| # | Criterion | Status | Evidence |
|---|---|---|---|
| 5.1 | Incident model and lifecycle: open, escalate, resolve, orphans closed at startup, write-once acknowledgement | ✅ tested | `recorder_test.cpp`, contract suite |
| 5.2 | Persistent incident store outside the monitored cluster (own network, volume, least-privilege role), versioned migrations that refuse a newer schema | ✅ tested (integration, Linux container) | ADR-0020, `tests/integration/metadb_test.cpp`, `results/phase-05/integration/` |
| 5.3 | The memory and PostgreSQL stores pass the same contract | ✅ tested (11 cases each) | `incident_store_contract.hpp` |
| 5.4 | Store outages do not lose or reorder accepted detections; the retry queue is bounded and drops are counted | ✅ tested | `RecorderTest.*` |
| 5.5 | Versioned REST API under `/api/v1` with an OpenAPI contract, strict query and body validation, one error format | ✅ tested | ADR-0021, `docs/api/openapi.yaml`, `api_service_test.cpp` |
| 5.6 | Drogon HTTP service; drains and exits 0 on SIGTERM | ✅ tested (e2e) | `scripts/e2e-faulttwind.sh`, `e2e.faulttwind_synthetic`, `integration.faulttwind_metadb` |
| 5.7 | Health and readiness reflect store reachability, monitor progress and draining | ✅ tested | `ApiTest.ReadyzNeedsAMonitorCycleAndAStore` |
| 5.8 | Prometheus metrics with bounded label cardinality; Prometheus and Grafana provisioned | ✅ tested; scrape verified (Linux container) | ADR-0019, `metrics_test.cpp`, `results/phase-05/observability/` |
| 5.9 | Structured JSON logs with secret redaction | ✅ tested | `time_logger_test.cpp` |
| 5.10 | gRPC transport only with a recorded justification | ✅ deferred with a recorded justification | ADR-0022 |
| 5.11 | All presets pass with GCC and Clang on Linux; clang-tidy and clang-format clean; Phase 4 evaluation output unchanged | ✅ tested (Linux container): 8/8 presets, sanitizers clean, Phase 4 output byte-identical | `results/phase-05/{gcc,clang}/`, phase report §14 |
| 5.12 | Builds and tests on the owner's Mac | ✅ owner-run (Apple Silicon, AppleClang, Homebrew OpenSSL 4.1 present but unused): debug 342/342 including the `faulttwind` CLI and end-to-end tests, integration 25/25 with the lab and the meta-db, after the `TRANTOR_USE_TLS=none` build fix | `results/phase-05/integration/darwin-arm64.log` |
| 5.13 | CI green with the Phase 5 workflow | ✅ CI run #10 on `3548ec2` green (8m 18s) and run #11 on `c96a6c4` green (8m 17s), seen in the owner's GitHub Actions screenshot | GitHub Actions runs #10, #11 |
| 5.14 | No AI authorship; no assistant commits; owner approval after independent review | ✅ approved by the owner on 2026-11-28 ("next") | `docs/PROGRESS.md` |

## Phase 6 — Chaos engineering and dataset generation
| # | Criterion | Status | Evidence |
|---|---|---|---|
| 6.1 | Scenario files with all ten Module G fields (id, topology, workload, fault config, seed, ground-truth timestamps, failure definition, invariants, recovery criteria, actual outcome) | ✅ tested | `Scenario.*`, `faulttwin-chaos validate scenarios`, `outcome.json` per run |
| 6.2 | ≥ 30 distinct configurations *(T)* | ✅ 37 files, 37 distinct configuration hashes | `results/phase-06/datasets/campaign.json` |
| 6.3 | Module G fault types: latency, interruption, connection failures, crashes, stalled replication, CPU, memory, disk I/O, workload spikes, telemetry loss, overlapping faults | ✅ in the catalog and run | `scenarios/`, ADR-0023 |
| 6.4 | Environment guards tested negatively: each failing guard causes a refusal | ✅ tested (32 unit cases; over HTTP in the e2e) | `Phase6/EachGuardRefuses.*`, `integration.chaos_e2e` |
| 6.5 | Destructive faults never run against external or production systems | ✅ enforced by the 11 guards, every decision audited | ADR-0023, `faultctl-audit.jsonl` |
| 6.6 | Every fault reverted (deadline reaper, reconciliation at start) | ✅ tested; 74/74 campaign runs end with no active fault | `FaultController.*`, `index.csv` |
| 6.7 | Ground truth from an oracle path separate from the monitored path | ✅ tested | ADR-0024, `oracle.csv` / `observations.csv` |
| 6.8 | Datasets with ground-truth labels and SHA-256 manifests | ✅ 74 runs | `results/phase-06/datasets/` |
| 6.9 | Reproducible orchestration (seeds, schedules, configuration hashes; repeats consistent) | ✅ 37/37 scenarios consistent over 2 repeats (outcomes, not bit-identical data) | `campaign.json` |
| 6.10 | Measures: unique scenarios, independent runs, reproduced incidents, detection coverage, recovery success rate, data integrity | ✅ measured (1 campaign, Linux container) | phase report §12 |
| 6.11 | Invariants: no acknowledged write lost, replicas converge, single primary | ✅ 74/74 runs | `index.csv` |
| 6.12 | All presets pass with GCC and Clang on Linux; tidy and format clean; Phase 4 output unchanged | ✅ tested (Linux container) | `results/phase-06/{gcc,clang}/` |
| 6.13 | Builds and tests on the owner's Mac | ✅ owner's Mac (Apple Silicon, AppleClang): debug 466/466, integration 26/26 on the existing lab volumes after the replica entrypoint port fix, quick chaos run `db-pause-replica-1` matched | `results/phase-06/integration/darwin-arm64.log` |
| 6.14 | CI green with the Phase 6 workflow | ✅ CI run #13 on `da972e4` green (13m 8s), seen in the owner's GitHub Actions screenshot | GitHub Actions run #13 |
| 6.15 | No AI authorship; no assistant commits; owner approval after independent review | ✅ approved by the owner on 2026-11-29 ("next") | `docs/PROGRESS.md` |

## Phase 7 — ML training and native C++ inference
**Dropped by the owner on 2026-11-29** (trimmed plan, software engineering focus; ADR-0025). The
original criteria are kept below for the record.
- Leakage-safe splits per `docs/evaluation/experiment-protocols.md`; LR/RF/GB compared.
- ONNX export; Python↔C++ parity within a stated tolerance; fallback and abstention paths tested.
- Experiment 3 and 6 results recorded, including negative results *(T)*.

## Phase 8 — Custom digital twin
**Dropped by the owner on 2026-11-29** (trimmed plan, ADR-0026). The original criteria are kept
below for the record.
- Priority-queue scheduler with total `(time, sequence)` ordering; logical clock; seeded RNG.
- Determinism test: identical trace hash across repeated runs.
- Calibration scenarios separate from evaluation scenarios; Experiment 5 recorded *(T)*.

## Phase 9 — Recovery evaluation and ranking
Original criteria (not in the trimmed plan): safety filter before ranking; ABSTAIN outcome;
approval records; Experiments 4 and 8 recorded.

Trimmed plan (owner, 2026-11-29; ADR-0025): measure detection and recovery per fault type from
the recorded Phase 6 runs.

| # | Criterion | Status | Evidence |
|---|---|---|---|
| 9.1 | Per-run incident timeline from ground truth: time to detect, time to impact, impact seconds, unalerted impact, write downtime, time to recover, RTO / RPO, unserved writes | ✅ implemented and tested (8 unit tests) | `faulttwin-recovery`, `RecoveryEvalTest.*` |
| 9.2 | Results per fault type (network faults split by path) and per category | ✅ measured, 74 runs | `results/phase-09/recovery/by-fault.csv`, `by-category.csv` |
| 9.3 | Detection counted exactly as in Phase 6 (recomputed coverage matches 28/82 steps, 20/36 episodes) | ✅ tested | `results/phase-09/recovery/summary.json` |
| 9.4 | Business-impact summary: user-impact seconds, the part with no alert, unserved writes, RTO / RPO compliance | ✅ measured | `results/phase-09/recovery/summary.md`, report §12 |
| 9.5 | Byte-identical results on every build (recomputed from the committed datasets) | ✅ tested (Linux) | `cli.recovery_evaluation_reproduces` |
| 9.6 | All presets pass with GCC and Clang on Linux; clang-tidy and clang-format clean | ✅ tested (Linux container): GCC and Clang, 4 presets each, 476/478 tests | `results/phase-09/{gcc,clang}/` |
| 9.7 | Builds and tests on the owner's Mac; CI green | ✅ Mac (owner, AppleClang): debug 476/476 incl. `cli.recovery_evaluation_reproduces` (results byte-identical on macOS); lab integration tests skipped (no lab code changed). Pushed as `7bfbe3a` and `5b55498`. CI run #15 on `5b55498` green (12m 35s); run #14 on `7bfbe3a` was cancelled after 2m 18s by the workflow's `cancel-in-progress` rule when #15 started, and `5b55498` contains all of `7bfbe3a` | `results/phase-09/macos/appleclang-debug.ctest.log`, GitHub Actions runs #14, #15 |
| 9.8 | No AI authorship; no assistant commits; owner approval after independent review | ✅ approved by the owner on 2026-11-29 ("next") | `docs/PROGRESS.md` |

## Phase 10 — AI explanations and dashboard
**Dropped by the owner on 2026-11-29**, including the one-page incident summary that replaced the
dashboard in the trimmed plan (ADR-0026). The original criteria are kept below for the record.
- Structured evidence, citation validation, prompt-injection tests, cost limits, no-key fallback.
- Dashboard distinguishes measured, predicted and illustrative values.

## Phase 11 — Performance optimization and hardening
Original criteria (not in the trimmed plan): profiling-driven optimization rounds, threat model,
security and sanitizer campaigns, final experiment reports.

Trimmed plan (owner, 2026-11-29; ADR-0026): one benchmark pass over the final system, hardening
only where a benchmark exposes something.

| # | Criterion | Status | Evidence |
|---|---|---|---|
| 11.1 | One script measures ingest, detection, the API in process and faulttwind over HTTP, with an environment record, raw JSON and a summary | ✅ implemented and run | `scripts/run-final-benchmarks.sh`, `results/phase-11/benchmarks/` |
| 11.2 | Throughput and latency (p50 / p99 / p99.9) for the HTTP API over loopback, with failed requests counted | ✅ measured (Linux container): 0 failed of about 11.7M | `http.jsonl`, report §16.1 |
| 11.3 | Throughput and latency for ingest and detection on the final code | ✅ measured (Linux container) | `ingest.json`, `detection.json` |
| 11.4 | Any hardening change justified by a benchmark and kept only with a before/after gain | ✅ one experiment (metrics registry lock), no gain, reverted and reported | `results/phase-11/hardening/`, report §16.5 |
| 11.5 | All presets pass with GCC and Clang on Linux; clang-format and clang-tidy clean on new code | ✅ tested (Linux container): GCC and Clang, 4 presets each (debug 477, release 481); clang-format clean; clang-tidy clean except `BENCHMARK_MAIN()` internals | `results/phase-11/{gcc,clang}/` |
| 11.6 | Same benchmark pass on the owner's Mac; tests pass there; CI green | ✅ Mac (owner, Apple M5 Pro, AppleClang 21): debug 477/477, benchmark pass complete, 0 failed of 16.05M HTTP requests. Pushed as `eed7cb2`; CI run #16 green (10m 10s) | `results/phase-11/macos/appleclang-debug.ctest.log`, `results/phase-11/benchmarks/macos-clang/`, GitHub Actions run #16 |
| 11.7 | No AI authorship; no assistant commits; owner approval after independent review | ⏳ pending (owner) | `docs/PROGRESS.md` |

## Phase 12 — Portfolio, documentation and interview preparation
- Every README and resume claim traces to a `MEASURED` (or independently verified) ledger entry.
