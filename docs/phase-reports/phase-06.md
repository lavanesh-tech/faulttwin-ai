# Phase 6 Implementation Report — Chaos Engineering and Dataset Generation

Date: 2026-11-28 · Prepared for independent technical review · Status: **In review, not complete.**

Terminology: *implemented* means code exists. *Tested* means automated tests ran and passed.
*Measured* means a metric was recorded under a protocol. *Independently verified* means someone
other than the implementer reproduced it.

In Phase 6, everything was built, tested and run **by the AI assistant in one Linux cloud
container**: the code, the unit and integration tests, the lab with Toxiproxy, and the chaos
campaign. Nothing has run on the owner's Mac or in CI yet, and nothing is independently
verified.

Base: the owner's `main` at `b4536a4` (Phase 5 plus the Mac and CI follow-up). All Phase 6
changes are uncommitted in the owner's working tree. The assistant ran no git command that
changes anything in the owner's repository.

---

## 1. Phase objective
The master spec §19 gives the Phase 6 scope: "Toxiproxy experiments, database failure scenarios,
resource pressure, ground-truth labeling, dataset generation and repeatable orchestration."
Module G lists the fault types (latency, interruption, connection failures, crashes, stalled
replication, CPU, memory and disk-I/O pressure, workload spikes, telemetry loss, overlapping
faults), the ten parts of a scenario, the measurements (unique scenarios, independent runs,
reproduced incidents, detection coverage, recovery success rate, data integrity), and one hard
rule: never run destructive faults against external or production systems.

Concretely, this phase adds:
- a **lab fault controller**, `ft-faultctl`, that applies and always reverts faults, behind
  eleven environment guards, with an append-only audit log (ADR-0023);
- **Toxiproxy** in the lab, on three separate paths: client, replication and monitoring;
- **37 scenario files** with all ten Module G parts;
- an **experiment runner**, `faulttwin-chaos`, that runs scenarios against the lab with a
  seeded load generator, labels every second from a ground-truth path the faults do not touch,
  replays the Phase 4 detector on what the monitor saw, checks data integrity, and writes one
  dataset per run with a SHA-256 manifest (ADR-0024);
- a campaign script that runs the whole catalog repeatedly and summarises it.

Out of scope: training a model on the datasets (Phase 7), the digital twin (Phase 8), recovery
actions (Phase 9), and running the controller in its own container (Phase 11).

## 2. Business problem addressed
Phase 4 measured detection on synthetic data only, and Phase 5 stored incidents that nobody had
caused on purpose. Neither answers the questions that matter before trusting a monitor or a
model: *which real failures does it see, how early, and how often does it raise an alert when
nothing is wrong?* Answering them needs failures that happen on demand, with exact timestamps,
on a real cluster, without any risk to a real system.

Phase 6 addresses this in four ways:
- **Safe, repeatable fault injection.** A fault is applied only when every guard passes, is
  registered for revert before it is applied, and is reverted at its deadline even if the
  caller disappears.
- **Ground truth that the monitor cannot corrupt.** Labels come from direct connections and the
  load generator's acknowledgements, not from the telemetry the detector sees. A monitoring
  outage is therefore never labelled as a database failure.
- **Datasets that Phase 7 can trust.** Every run has a manifest with file hashes, seeds, the
  commit, the feature-schema and rule-set versions and the label definition, and says which
  unit to split on.
- **Honest outcomes.** Each scenario states its expected outcome *before* it runs. The campaign
  reports how often reality matched, how many fault steps the current detector saw, whether the
  cluster recovered, and whether any acknowledged write was lost.

## 3. Architecture decisions
1. **ADR-0023: lab fault controller and environment guards.**
   - One privileged process, `ft-faultctl`, runs `docker` and talks to Toxiproxy. The runner has
     no Docker access and asks for faults over a loopback REST API with a Bearer lab token.
   - Eleven guards run on every request: `lab_environment`, `lab_token`, `known_target`,
     `target_label`, `compose_project`, `lab_network`, `lab_guc`, `toxiproxy`, `duration`,
     `one_fault_per_target` and `active_limit`.
   - Facts are gathered (docker inspect, `SHOW faulttwin.lab`, proxy upstream) only after the
     environment and token pass.
   - Revert is registered before apply; a reaper reverts at the deadline and retries; shutdown
     reverts everything newest first; startup reconciles leftover `ft-*` toxics.
   - Every request, with every guard result, is audited. The token is never written.
2. **ADR-0024: chaos datasets and ground-truth labels.**
   - Scenario schema `faulttwin.scenario.v1`, strict parsing, configuration hash for counting
     distinct configurations.
   - Two observation paths per node per second: monitored (through Toxiproxy) and oracle
     (direct).
   - Failure labels from the oracle and the load generator only; onsets back-dated to the
     first failing tick; `onset_within_<H>s` as the prediction target.
   - Integrity is checked per run; a run that cannot be carried out is *invalid*, with a reason.
   - The split unit is the run.
3. **Toxiproxy on three paths.** The client proxy carries application writes to the primary.
   The replication proxies carry each replica's WAL stream. The monitor proxies carry the
   collectors' connections. This separates "the database is unreachable" from "the monitor
   cannot see the database", which is what makes telemetry-loss scenarios meaningful.
4. **Replicas stream through Toxiproxy without a volume reset.** The replica entrypoint now
   rewrites `primary_conninfo` (host and port, quoted or not) and the passfile on every start,
   then verifies the result. An existing Phase 5 lab was upgraded in place and tested.
5. **The detector is replayed offline.** The runner stores the monitored snapshots per tick and
   replays them through the Phase 4 `OnlineDetector` after the run. The live run therefore does
   not depend on the detector, and the same dataset can be re-scored by later detectors.
6. **No new C++ dependency.** SHA-256 is implemented in-tree (`faulttwin_core`, tested against
   the FIPS 180-4 vectors). The loopback HTTP client for Toxiproxy and the controller is a small
   in-tree HTTP/1.1 client.

## 4. Files created and modified
New (100 files, plus evidence under `results/phase-06/`):
- **Faults** (`include/faulttwin/faults/`, `src/faults/`):
  - `fault.hpp/.cpp`: the 13 fault kinds, parameters, validation and the request JSON format;
  - `lab_config.hpp/.cpp`: the allow-list format (`faulttwin.lab-targets.v1`);
  - `guards.hpp/.cpp`: the eleven guards as one pure function;
  - `controller.hpp/.cpp`: registration, apply, revert, reaper, reconciliation, audit;
  - `controller_service.hpp/.cpp`: the `/v1/faults` and `/v1/healthz` REST rules;
  - `backend.hpp/.cpp`: Docker and Toxiproxy operations, burner scripts;
  - `http_client.hpp/.cpp`: loopback-only HTTP/1.1 client;
  - `process.hpp/.cpp`: `posix_spawnp` runner with timeout and bounded output.
- **Controller binary:** `src/faultctl/{main.cpp,faultctl_options.hpp,faultctl_options.cpp}`
  (`ft-faultctl`).
- **Chaos** (`include/faulttwin/chaos/`, `src/chaos/`):
  - `scenario.hpp/.cpp`: the scenario schema, parser, serializer, configuration hash, seeds;
  - `catalog.hpp/.cpp`: loading a directory of scenarios, distinct-configuration count;
  - `loadgen.hpp/.cpp`: the seeded load generator with acknowledgement log;
  - `analysis.hpp/.cpp`: oracle ticks, labels, episodes, recovery, detection coverage,
    integrity;
  - `fault_client.hpp/.cpp`: the runner's REST client for `ft-faultctl`;
  - `experiment.hpp/.cpp`: one run end to end, and the campaign files.
- **Runner binary:** `src/chaos_cli/{main.cpp,chaos_options.hpp,chaos_options.cpp}`
  (`faulttwin-chaos`).
- **Core:** `include/faulttwin/core/{sha256,json_writer}.hpp`, `src/core/sha256.cpp`.
- **Lab:** `lab/toxiproxy/toxiproxy.json` (6 proxies), `lab/faultctl/lab-targets.json`.
- **Scenarios:** `scenarios/*.json` (37 files), `tests/integration/scenarios/e2e-replay-pause.json`.
- **Scripts:** `scripts/e2e-chaos.sh` (the live guard and dataset test),
  `scripts/run-chaos-campaign.sh` (the campaign).
- **Tests:** `tests/unit/faults/*` (5 files), `tests/unit/chaos/*` (7 files),
  `tests/unit/core/sha256_test.cpp`.
- **Docs:** ADR-0023, ADR-0024, this report, `ci.phase-06.yml` at the repository root.

Modified:
- `compose.yaml`: the `toxiproxy` service (digest-pinned, `FT_TOXIPROXY_IMAGE` override); the
  replicas now replicate through it and depend on it being healthy.
- `lab/replica/replica-entrypoint.sh`: re-points `primary_conninfo` on every start.
- `.env.example`, `scripts/lab-init-env.sh`: Phase 6 keys; the script also creates the lab token
  `.lab/faultctl.token` (mode 600). `.gitignore` ignores `.lab/`.
- `src/server/main.cpp`: Drogon's upload directory moved to the temp directory (it was created
  in the working directory at startup); same change in `ft-faultctl`.
- `CMakeLists` (`src/`, `src/core/`, `tests/`), `scripts/verify-presets.sh`,
  `scripts/run-integration-tests.sh` (results phase `phase-06`).
- Docs listed in §19.

## 5. Dependencies introduced and justification
| Dependency | Pin | Why | Licence |
|---|---|---|---|
| Toxiproxy image | `ghcr.io/shopify/toxiproxy:2.12.0@sha256:9378ed52…` (override `FT_TOXIPROXY_IMAGE`) | Network faults on separate client, replication and monitor paths, named by the spec | MIT |
| Docker CLI | the host's `docker` (29.9.3 here) | `ft-faultctl` inspects, pauses, stops, kills, starts, updates and execs into lab containers | Apache-2.0 |

No library is added to the C++ build. In this container the official image could not be pulled
(the registry's blob host was blocked by the network policy). A local image was built from the
2.12.0 release binaries and used through `FT_TOXIPROXY_IMAGE=faulttwin-local/toxiproxy:2.12.0`.
The Mac and CI use the official multi-arch image.

## 6. Algorithms and data structures
- **Guards.** `evaluate_guards(config, input, request)` is a pure function over gathered facts.
  It always returns every guard's result, so the audit log shows all reasons, not only the
  first. The controller applies a fault only if all pass.
- **Fault table.** A vector of `ActiveFault` (id, request, revert plan, deadline, status) under a
  mutex. A second "operation" mutex serialises apply and revert, so a revert never races an
  apply on the same target. Reverts run newest first.
- **Schedule.** Each step becomes an apply and a revert event at `baseline + start` and
  `baseline + start + duration`, sorted by time with reverts first on ties, so back-to-back
  steps on one target never overlap. The controller deadline is the step duration plus a 10 s
  margin, as a safety net only.
- **Sampling.** One `std::jthread` per (node, path) samples at each 1 s tick. If the previous
  collection is still running (for example a paused node holding a connection), the tick stays
  empty, as for a monitor that falls behind. Empty monitored ticks are replayed as
  "unreachable" snapshots.
- **Load generator.** `clients` writer threads, each at `rate_per_client` slots per second,
  offset so they do not fire in lock-step. A slot that starts more than one interval late is
  counted as offered but not attempted. Payloads are a SplitMix64 function of (seed, client,
  seq). Connection-level errors make a write *in doubt*; other errors are failures.
- **Labels.** Five raw conditions per tick (write availability, p99 write latency, primary
  unavailable, replica unavailable, replica lag), each held for `sustain_s` (or
  `node_unavailable_s` for the two availability ones). The onset is the first tick of the held
  stretch. Episodes are maximal runs of failing ticks. A tick's phase and active steps use
  interval overlap: a tick `[at, at + 1 s)` is in the fault phase if any fault window overlaps
  it.
- **Recovery.** The first tick after the last revert from which `hold_s` consecutive ticks are
  healthy (write availability, all nodes up if required, every replica's lag below the byte
  threshold, primary out of recovery). It counts as recovered if that happens within
  `within_s`.
- **Detection coverage.** A step is detected if a rule fires between its apply time and its
  revert time plus a 30 s grace. An episode is detected if a rule fires within 30 s of it, and
  the lead time is reported. Alerts fired during the baseline are counted separately.
- **Integrity.** Set operations over `(client, seq)`: acknowledged rows missing on the primary,
  in-doubt rows that did commit, and rows on the primary that are neither acknowledged nor in
  doubt.
- **SHA-256.** FIPS 180-4, streaming over 64 KiB blocks for files.

## 7. Time and space complexity
- Guards: O(nodes + networks) per request; the expensive part is the 3-4 `docker` processes and
  one `psql` exec to gather facts (tens of milliseconds each).
- Controller: O(active faults) per operation, at most 4 active faults.
- One run: O(nodes × ticks) snapshots kept in memory twice (monitored and oracle). With 3 nodes
  and at most about 200 ticks, that is about 1,200 snapshots.
- Load generator: O(writes) acknowledgement memory per run (for example 4 × 20/s × 150 s =
  12,000 sequence numbers), and at most 20,000 latency samples per second.
- Labels: O(reasons × ticks). Episodes: O(ticks). Coverage: O(detections log detections +
  steps × detections). Integrity: O(rows log rows).
- Campaign summary: O(runs).

## 8. Memory ownership decisions
- `ft-faultctl` `main` owns, in order: logger, lab config, process runner, backend, audit sink,
  controller, service, then the reaper `std::jthread` and the signal `std::jthread`, which are
  stopped and joined before the objects they use are destroyed.
- `FaultController` holds references to the backend, the audit sink and the clock, all owned by
  `main` and outliving it.
- `run_experiment` owns everything of one run on its stack: the two tick tables, the load
  generator (which owns its writer threads), the sampler threads and the step log. Samplers are
  stopped and joined before the tables go out of scope. Helper functions receive short-lived
  view structs (`RunContext`, `RunRecord`) holding references to these locals; they never
  outlive the call.
- `PgNodeCollector`s are shared (`std::shared_ptr`) between the sampler closure and the runner,
  one per (node, path), because a collector keeps its connection between ticks.
- The runner's signal thread is a joined `std::jthread`, not a detached thread (NFR-3).

## 9. Thread-safety considerations
- `FaultController`:
  - `apply`, `revert`, `revert_all` and `reap` take the operation mutex, so at most one
    Docker or Toxiproxy change runs at a time;
  - the fault table has its own mutex, held only to read or update entries, never during a
    `docker` call, so `GET /v1/faults` stays responsive while a revert runs;
  - the reaper is a `std::jthread` that waits on a `condition_variable_any` with its
    `stop_token`.
- `ControllerService::handle` runs on Drogon's single I/O thread (`setThreadNum(1)`); request ids
  use an atomic counter.
- Signals: both binaries block SIGINT and SIGTERM before any thread starts and take them on one
  thread with `sigwait`. `posix_spawnp` children get an empty signal mask and default
  dispositions, so `docker` children are not left with signals blocked.
- Runner: sampler threads write to a `TickTable` under a mutex; the load generator's writer
  threads update per-second statistics and the acknowledgement log under one mutex. The
  experiment thread reads copies.
- ThreadSanitizer: the `tsan` presets run every unit test, including the full fake experiment
  (6 sampler threads, 2 writer threads and the experiment thread for about 21 s) and the
  controller tests with the reaper running. §15 has the results.

## 10. Failure scenarios handled
| Scenario | Behaviour | Test |
|---|---|---|
| Controller started outside the lab | Refuses to start (exit 2), no listener | `cli.faultctl_refuses_without_lab_env`, `scripts/e2e-chaos.sh` |
| Listen address not loopback | Refuses to start | `cli.faultctl_refuses_remote_listen` |
| Token file readable by others, missing, short, owned by someone else | `lab_token` fails, 401 | `Phase6/EachGuardRefuses.*`, e2e (mode 644) |
| No token or wrong token | 401 before any fact is gathered | e2e, `ControllerService.*` |
| Target not in the allow-list (the meta-db) | `known_target` fails, 403, audited | e2e |
| Container with lab labels but no lab GUC (impostor) | `lab_guc` fails, 403 | e2e (real impostor container) |
| Impostor on a second network | `lab_network` fails, 403 | e2e |
| Proxy that forwards elsewhere | `toxiproxy` fails | `Guards.MonitorProxyMustForwardToTheTargetItself` |
| Duration over the maximum, second fault on a target, too many faults | refused | `Phase6/EachGuardRefuses.*` |
| Apply fails half-way | revert attempted at once; entry removed; `apply_failed` audited | `FaultController.*` |
| Caller disappears | reaper reverts at the deadline; audited | `FaultController.*`, e2e (latency toxic auto-removed) |
| Revert fails | retried by the reaper; status `revert_failed`; shutdown exits 1 if anything is left | `FaultController.*` |
| Controller restarted with leftover toxics | reconciled at startup, audited | `Backend.ReconcileRemovesLeftoverToxicsAndReenablesProxies` |
| Pressure burner outlives the controller | ends by itself after duration + 5 s | `Backend.BurnerScriptsEndOnTheirOwn` |
| Run starts with a fault still active, or an unhealthy cluster | run invalid with a reason, no fault applied | `Experiment.RefusesToStartWhileAFaultIsActive` |
| Fault refused or not revertable during a run | schedule stops, applied faults reverted, run invalid | `experiment.cpp` design; covered by the invalid-run test |
| Paused node blocks a collection | the tick stays empty and is replayed as unreachable | sampler design, campaign |
| Connection lost mid-write | write recorded as in doubt, not as lost or as committed | `LoadGenerator.*`, `Integrity.*` |
| SIGINT/SIGTERM during a campaign | the current run finishes (its faults revert on schedule), then stop; a second signal exits at once | runner design |

## 11. Security considerations
- **Never against external or production systems.** The controller:
  - refuses to start unless `FAULTTWIN_ENV=lab`;
  - listens on 127.0.0.0/8 only;
  - acts only on containers it finds itself by Compose project and service labels, never on a
    name or address the caller supplies;
  - requires the lab label, the Compose project `faulttwin-lab`, attachment to the lab network
    only with a private address, and `faulttwin.lab = on` reported by the PostgreSQL server
    itself;
  - talks to Toxiproxy's admin API on loopback only, and checks each proxy's upstream.

  The meta-db, Prometheus and Grafana are not in the allow-list and carry
  `faulttwin.role: observer`.
- **Tested negatively against the live lab** (`scripts/e2e-chaos.sh`): outside the lab, bad
  token file mode, no token, wrong token, the meta-db, an impostor container with lab labels but
  no GUC, and the same impostor on a second network are all refused, and each refusal is in the
  audit log. The unit suite makes each of the eleven guards fail alone (32 cases).
- **Secrets.** The lab token is 64 hex characters from `openssl rand`, in a mode-600 file under
  `.lab/` (git-ignored). It is compared in constant time and never logged; the e2e test greps
  the audit log for it. PostgreSQL passwords come from the environment only.
- **No shell injection.** `docker` runs through `posix_spawnp` with an argument vector. The only
  shell is the burner script, built from enum constants, validated integers and the
  controller-generated fault id. Identifiers in requests must match `[A-Za-z0-9._-]{1,64}`.
- **Bounded inputs.** Request bodies at most 16 KiB, strict JSON with duplicate keys rejected,
  unknown fields rejected, durations capped.
- **Known gap.** The Docker CLI gives the controller root-equivalent access to the host. In this
  lab the controller runs as the same user as the runner; the separation is of capability (token,
  guards, audit), not of OS user. Phase 11 should run it in its own container with only the
  socket.

## 12. Results of the new functionality
One campaign, all 37 scenarios × 2 repeats, run once in the Linux container (2026-11-28,
22:21–23:37 UTC, 75 min 43 s). Command in §13; files in `results/phase-06/datasets/`
(`campaign.json`, `index.csv`, one directory per run).

| Measure | Value |
|---|---|
| Scenario files / distinct configurations (configuration hash) | 37 / 37, all run |
| Independent runs / valid runs | 74 / 74 |
| Runs whose outcome matched the prediction | 72 / 74 (97.3 %) |
| Scenarios with the same outcome in both repeats | 37 / 37 |
| Runs that reproduced a failure (by the failure definition) | 36 |
| Fault steps detected by the Phase 4 rules (monitored path) | 28 / 82 (34.1 %) |
| Failure episodes detected | 20 / 36 (55.6 %) |
| Alerts during the baseline (false alarms before any fault) | 0 |
| Runs recovered within their recovery criteria | 74 / 74 (median 1.0 s, max 15.4 s after the last revert) |
| Runs with no acknowledged write lost / replicas converged / one primary / all faults reverted | 74 / 74 each |
| Acknowledged writes checked / in doubt (all resolved) | 83,533 / 58 |

By category (runs, outcome matched, steps detected, episodes detected):

| Category | Runs | Matched | Steps detected | Episodes detected |
|---|---|---|---|---|
| database (crash, stop, pause) | 14 | 14 | 12/14 | 12/12 |
| network (client path) | 16 | 16 | 0/16 | 0/8 |
| replication | 16 | 16 | 4/16 | 4/8 |
| resource (CPU, memory, I/O) | 10 | 10 | 0/10 | 0/2 |
| telemetry (monitor path) | 6 | 6 | 4/6 | – (no failure) |
| workload spike | 4 | 4 | 0/4 | – (no failure) |
| overlap (two faults) | 8 | 6 | 8/16 | 4/6 |

Findings (reported, not tuned away; the predictions and rules were not edited after the run):
1. **The one mismatch:** `ovl-read-spike-under-cpu-limit` predicted a write-availability
   failure; in both runs writes stayed at 100 % (1,320 offered, 1,320 ok) and p99 stayed under
   500 ms. Half a CPU plus a 2M-row read spike was not enough pressure at 20 writes/s. The
   prediction was wrong, consistently.
2. **Client-path faults are invisible to the detector** (0/16 steps, 0/8 episodes), as expected
   for a database-side monitor: PostgreSQL statistics stay normal while clients fail.
3. **Replication faults are detected only while the standby link exists.** A replay pause
   (link up, lag reported) is detected; a partition or reset (link gone, so the primary reports
   no lag row) produces a real lag episode that no rule sees (`repl-partition-30s-r1`,
   `repl-reset-r2`, `ovl-partition-and-primary-cpu`). This is the clearest gap for Phase 7.
4. **Resource faults are not detected** (0/10): there is no per-container CPU telemetry, and the
   throttled-primary failure showed up only as client write latency.
5. Telemetry-path faults (loss, interruption) fire `telemetry_stale` with no workload failure,
   which is the intended behaviour; latency on the monitor path at the configured level did not.


## 13. Actual build and test commands
Environment:
- Ubuntu 24.04 container, Linux 6.18 x86_64, 4 vCPUs (Intel Xeon @ 2.10 GHz);
- GCC 13.3.0, Clang 18.1.3, CMake 3.28.3, Ninja 1.11.1;
- libpq 16.15; Docker 29.9.3, Compose v5.7.1; PostgreSQL 17.12 in the lab;
- Toxiproxy 2.12.0, local image (§5).

```
scripts/lab-init-env.sh
FT_TOXIPROXY_IMAGE=faulttwin-local/toxiproxy:2.12.0 docker compose up -d --wait
scripts/verify-presets.sh gcc
scripts/verify-presets.sh clang
FT_TOXIPROXY_IMAGE=faulttwin-local/toxiproxy:2.12.0 FAULTTWIN_RESULTS_LABEL=linux-x86_64-container scripts/run-integration-tests.sh build/debug
FT_TOXIPROXY_IMAGE=faulttwin-local/toxiproxy:2.12.0 FAULTTWIN_RESULTS_LABEL=linux-x86_64-container scripts/run-chaos-campaign.sh build/debug --repeat 2
build/debug/src/chaos_cli/faulttwin-chaos validate scenarios
build/debug/src/detect/faulttwin-detect evaluate --out /tmp/detect
for f in summary.json summary.md tuning-tuned.csv tuning-naive.csv tuning-knn.csv tuning-perceptron.csv alerts-test.csv alerts-test_shifted.csv; do cmp /tmp/detect/$f results/phase-04/detection/linux-x86_64-container/$f; done
find include src tests bench -name '*.cpp' -o -name '*.hpp' | xargs clang-format-18 --dry-run --Werror
cmake --preset debug -B build/tidy -DCMAKE_C_COMPILER=clang-18 -DCMAKE_CXX_COMPILER=clang++-18
find src -name '*.cpp' | xargs clang-tidy-18 -p build/tidy --quiet --warnings-as-errors='*'
```
`build/debug` is the debug preset configured with g++.

## 14. Test results
| Compiler | debug | release | asan-ubsan | tsan |
|---|---|---|---|---|
| GCC 13.3.0 | 466/466 pass | 468/468 pass | 466/466 pass | 466/466 pass |
| Clang 18.1.3 | 466/466 pass | 468/468 pass | 466/466 pass | 466/466 pass |

Release has the two benchmark smoke tests in addition. Integration tests report `Skipped`
without `FT_INTEGRATION`. The matrix was run after the last code change (an earlier run was
discarded because code changed while it ran).

New since Phase 5 (342 → 466 in debug): 119 unit tests, 4 CLI tests and 1 integration test.
- Unit, by suite: Backend 11, ChaosOptions 3, ControllerService 8, Coverage 1, Csv 1,
  DockerInspect 3, Experiment 3, FaultController 12, FaultModel 3, FaultctlOptions 2, Guards 6,
  HttpClient 3, Integrity 1, LabConfig 2, Labels 4, Latency 1, LoadGenerator 4, OracleTick 1,
  Recovery 2, Scenario 8, ScenarioCatalog 2, Sha256 3, and **Phase6/EachGuardRefuses: 32
  negative cases**, at least one per guard, each checking that the request is refused, nothing
  is applied and the refusal is audited.
- `integration.chaos_e2e` (`scripts/e2e-chaos.sh`): the real `ft-faultctl` against the lab.
  It must refuse to start outside the lab and with a token file readable by others; requests
  with a missing or wrong token, for the meta-db, and for impostor containers (no
  `faulttwin.lab=on`, or on a second network) are refused; real faults are applied and
  auto-reverted with audit records; and `faulttwin-chaos` produces a complete dataset whose
  manifest hashes are checked.

**Integration run** (`FT_INTEGRATION=1`, GCC debug, lab with Toxiproxy and meta-db up):
**26/26 passed** on the final code. An earlier attempt in this session gave 25/26 because port
58476 was in use by a previous controller; it passed after that process exited. Log:
`results/phase-06/integration/linux-x86_64-container.log`.

**Phase 4 determinism:** `faulttwin-detect evaluate` output matches all 8 committed files byte
for byte.

**Lint:** clang-format 18 clean. clang-tidy 18 (warnings as errors) clean over `src/`, after
83 findings in the new code were fixed, mostly by splitting functions under the complexity limit
and by optional and pointer checks the analyser can follow. Remaining suppressions, each
commented: `*-pro-type-vararg` on `fcntl`, the POSIX `environ` declaration,
`bugprone-bad-signal-to-kill-thread` on the `pthread_kill(SIGTERM)` that wakes the signal
thread, `concurrency-mt-unsafe` on `getenv` at startup, the `g_stop` flag, and
`avoid-const-or-ref-data-members` on read-only view structs.

**Found on the owner's Mac and fixed (2026-11-29).** With replica volumes created before
Phase 6, both replicas exited at start: the entrypoint's `sed` rewrote `host=` to `toxiproxy`
but not `port=`, because the pattern `port=''?[0-9]+` required a quote that an unquoted
`port=5432` does not have. The entrypoint then refused to start (by design). Reproduced in the
container with a Phase 5 volume, fixed (`port=('')?[0-9]+('')?`), and re-checked: both replicas
stream through Toxiproxy from the old volumes. Fresh volumes were never affected.

**GCC release -Wnull-dereference and TSan -Wshadow** failed compiles in 5 files (4 tests, one
old `lab_config` line) and one (`analysis.cpp`). All fixed before the final matrix.

## 15. Sanitizer results
Every unit and CLI test ran under ASan+UBSan and TSan with GCC and Clang, including the
experiment runner with its load-generator, sampler and replay threads, and the controller's
reaper. No AddressSanitizer, UndefinedBehaviorSanitizer or ThreadSanitizer report in any of the
8 logs (`grep`). The integration test and the campaign ran under GCC debug only, not under a
sanitizer.

Found during the phase and fixed: the runner's signal thread was detached (against NFR-3); it
is now a joined `std::jthread` woken with `pthread_kill`.

## 16. Benchmark results
No performance benchmark was run in Phase 6. The campaign measures functional outcomes
(reproduction, detection coverage, recovery, integrity), not throughput or latency of
FaultTwin itself. The campaign took 75 min 43 s for 74 runs (about 61 s per run, mostly the real timeline), one run.

## 17. Baseline comparison
There is no performance baseline in this phase. For detection, the baseline is the Phase 4 rule
set exactly as committed (`rule_set_version` in every manifest), replayed unchanged on the
monitored telemetry. Phase 7 is the first comparison against it on these datasets.

## 18. Raw evidence artifact locations
- `results/phase-06/{gcc,clang}/`: environment and full log per preset.
- `results/phase-06/integration/linux-x86_64-container.log`: the 26/26 integration run.
- `results/phase-06/datasets/` (8.6 MB, 596 files): `campaign.json`, `index.csv`,
  `faultctl-audit.jsonl` (every guard decision), `faultctl.log`, and per run
  `<scenario>/run-NN/` with `scenario.json`, `observations.csv`, `oracle.csv`, `labels.csv`,
  `events.jsonl`, `detections.jsonl`, `outcome.json` and `manifest.json` (SHA-256 of the other
  seven). No token or password is in any of them (checked with `grep`).
- The `git_commit` in the files is `b4536a4-dirty`: the owner's base plus uncommitted changes.

## 19. Updated evidence ledger
`docs/resume/evidence-ledger.md` gains a Phase 6 functional table. Every row is TESTED
(container) or MEASURED (1 campaign, container). No resume metric is added. Also updated:
`docs/evaluation/verified-results.md`, `docs/evaluation/limitations.md`,
`docs/architecture/acceptance-criteria.md` (6.1–6.15), `docs/architecture/overview.md` (§6.9,
§10), `docs/architecture/requirements.md`, `docs/PROGRESS.md`, `README.md`.

## 20. Git status and commit SHA
- **Base:** `b4536a4` on `main`. The assistant ran only read-only git commands (`status`,
  `log`). All Phase 6 files are uncommitted: 100 new files outside `results/`, the modified files
  listed in §4 and the docs in §19, and `results/phase-06/`.
- **Never commit** `.env` or `.lab/` (token and audit log); both are ignored.
- **CI file:** `ci.phase-06.yml` at the repository root, to be moved to
  `.github/workflows/ci.yml` (the file tool cannot write into `.github/`). Changes: paths move to
  `phase-06`; the integration job's lab now includes Toxiproxy (from `compose.yaml`), its
  suite includes `integration.chaos_e2e`, and its timeout is 30 minutes. The full campaign is
  not run in CI.
- **Authorship:** no file names Claude, Anthropic or any AI as author or co-author.

Suggested commit message (for the owner to review and commit):
```
Phase 6: guarded fault injection, chaos scenarios and labelled datasets

- faults: 13 fault kinds, ft-faultctl controller (loopback REST, lab
  token, 11 guards, audit log, deadline reaper, reconciliation),
  Docker and Toxiproxy backends, loopback HTTP client, posix_spawn runner
- lab: Toxiproxy 2.12.0 (digest-pinned) on the client, monitor and
  replication paths; replicas stream through it
- chaos: scenario schema with ten fields, catalog of 37 scenarios,
  seeded load generator with acknowledgement log, oracle and monitored
  telemetry, labels, episodes, recovery, integrity, SHA-256 manifests,
  faulttwin-chaos validate/run and the campaign script
- tests: unit, 32 negative guard cases, chaos e2e integration
- campaign datasets (37 scenarios x 2 runs), ADR-0023, ADR-0024, docs
```

## 21. Known bugs and limitations
No known bugs. Limitations (full list in `docs/evaluation/limitations.md`):
1. One campaign, in one 4-vCPU container, with lab, Toxiproxy, controller and load generator on
   the same host. Not independently reproduced; not run on the Mac.
2. The detector sees no client-path fault, no partitioned or reset replica, and no resource
   fault (§12). These are reported as findings for Phase 7, not tuned.
3. One prediction was wrong in both runs (`ovl-read-spike-under-cpu-limit`).
4. Orchestration is reproducible; the data is not bit-identical between runs.
5. `ft-faultctl` runs as the same OS user as the runner and uses the root-equivalent Docker
   socket; a crash mid-apply can leave a node fault in place.
6. Docker cannot remove a CPU limit; it is restored to the host CPU count.
7. In this container Toxiproxy was a locally built image of the 2.12.0 release.

## 22. Incomplete requirements
- **Still to do by the owner:** run on the Mac; move `ci.phase-06.yml` into place and a green
  CI run; review and approval.
- **NOT RUN:** the campaign on macOS; the integration test and campaign under sanitizers.
- **Not implemented (by design for now):** per-container CPU and memory telemetry; upstream
  Toxiproxy latency; running the controller in its own container (Phase 11).

## 23. Questions requiring architecture review
1. **Datasets in git.** The campaign output is 8.6 MB in 596 files. Commit it all (my
   recommendation: it is the ground truth Phase 7 trains on, and it is small), or only
   `campaign.json` and `index.csv` plus a release archive?
2. **Replica partition blindness.** Should the monitor add a "standby missing from
   `pg_stat_replication`" signal now, or leave it for Phase 7 to show the gap with a model first?
   I recommend leaving the rules frozen for Phase 7's comparison and fixing it after.
3. **The wrong prediction.** Keep `ovl-read-spike-under-cpu-limit` as is (a documented negative
   result), or add a harsher variant as a new scenario? I recommend keeping it and adding a
   variant in Phase 7 only if needed.
4. **Controller isolation.** Is same-user plus token and guards acceptable until Phase 11?

## 24. Practical learning exercises
1. Start `ft-faultctl`, then `chmod 644 .lab/faultctl.token` and send a fault request. Which
   guard fails, what HTTP status comes back, and what does the audit line contain? Why is the
   token not checked first and alone?
2. Add a container with `faulttwin.role=lab-target` and the Compose labels to the lab network,
   without `faulttwin.lab=on`. Point a request at it by editing the allow-list. Which guard stops
   it, and why is a server-side setting harder to fake than a label?
3. Kill `ft-faultctl` with SIGKILL while a 60 s latency toxic is active. What is left in
   Toxiproxy, and what happens on the next start? Repeat with a CPU fault and check
   `docker inspect --format '{{.HostConfig.NanoCpus}}' <primary>`.
4. Run `tel-loss-primary`. Why is it labelled "no failure" while the detector fires
   `telemetry_stale`? What would a model learn if labels came from the monitored path?
5. Change `sustain_s` from 3 to 1 in one scenario and re-run it. How do the episodes and the
   back-dated onsets change, and what does that do to "detection lead time"?
6. Split a dataset by tick instead of by run, train any classifier, and compare it with a split
   by run. Why is the first number too good?

## 25. Interview questions with explanations
1. **How do you make sure a chaos tool cannot hit production?** Layered guards that each check
   something independent: how the tool was started (environment), who is asking (a private
   token), what the target is (an allow-list, labels and Compose project found by the tool
   itself), where it is (an isolated network with private addresses) and what the target says
   about itself (a server setting production would not have). Refuse by default, gather facts
   only after the cheap checks pass, and audit every decision.
2. **Why register the revert before applying a fault?** If the process dies between applying
   and recording, nothing knows the fault exists. Recording first means a deadline reaper, a
   shutdown handler or the next start can always find and undo it. Burners that end by
   themselves cover the case where even the controller is gone.
3. **Why label failures from a separate path?** Labels must describe what users experienced, not
   what the monitor saw. If a monitoring outage produced "failure" labels, a model would learn to
   predict its own blind spots, and detection coverage would look better than it is.
4. **What is an in-doubt write?** A request whose connection broke after it was sent but before
   the reply arrived. The client cannot know whether it committed. Counting it as lost or as
   committed would both be wrong; the integrity check looks it up on the primary afterwards.
5. **Why split datasets by run, not by row?** Consecutive seconds of one run are almost the
   same. A row-level split puts near-duplicates on both sides and measures memorisation.
6. **Why is reproducible orchestration not the same as reproducible data?** Seeds and schedules
   fix what is done and when, but a real cluster's timing (scheduling, I/O, network) varies. The
   honest answer is to record everything, repeat runs and report the spread.
7. **What does `docker pause` do to PostgreSQL, and why does it look different from a crash?**
   It freezes the processes (cgroup freezer). Connections stay open, so clients and monitors see
   timeouts rather than refused connections; after unpause, work continues without crash
   recovery. A crash closes connections at once and the server runs WAL recovery on start.

## 26. Phase acceptance criteria and current status
From `docs/architecture/acceptance-criteria.md`:

| # | Criterion | Status |
|---|---|---|
| 6.1 | Scenario files with all ten Module G fields, validated by the parser | ✅ tested (`Scenario.*`, `faulttwin-chaos validate scenarios`) |
| 6.2 | ≥ 30 distinct configurations | ✅ 37 files, 37 distinct configuration hashes |
| 6.3 | All Module G fault types covered (latency, interruption, connection failures, crashes, stalled replication, CPU, memory, disk I/O, workload spikes, telemetry loss, overlaps) | ✅ in the catalog and run |
| 6.4 | Environment guards tested negatively: each failing guard causes a refusal | ✅ tested (32 cases, and over HTTP in `integration.chaos_e2e`) |
| 6.5 | Faults only against the local lab; never external or production systems | ✅ by guards (allow-list, labels, loopback, lab GUC, environment, token) |
| 6.6 | Every fault reverted, with a deadline reaper and reconciliation | ✅ tested; 74/74 campaign runs ended with no active fault |
| 6.7 | Ground-truth timestamps and labels from an oracle path separate from the monitor | ✅ tested; in every run |
| 6.8 | Datasets with labels and SHA-256 manifests | ✅ 74 runs (`results/phase-06/datasets/`) |
| 6.9 | Reproducible orchestration: seeds, schedules and configuration hashes recorded; repeats consistent | ✅ 37/37 scenarios gave the same outcome in both repeats |
| 6.10 | Measures: unique scenarios, independent runs, reproduced incidents, detection coverage, recovery success rate, data integrity | ✅ measured (1 campaign, container), §12 |
| 6.11 | Invariants checked: no acknowledged write lost, replicas converge, single primary | ✅ 74/74 |
| 6.12 | All presets pass with GCC and Clang on Linux; tidy and format clean; Phase 4 output unchanged | ✅ tested (Linux container) |
| 6.13 | Builds and tests on the owner's Mac | ⏳ not run |
| 6.14 | CI green with the Phase 6 workflow | ⏳ not run |
| 6.15 | No AI authorship; no assistant commits; owner approval after review | ⏳ approval |

**Phase 6 is not complete.** Open: the Mac run (6.13), CI (6.14) and your review and approval
(6.15). Phase 7 has not been started.
