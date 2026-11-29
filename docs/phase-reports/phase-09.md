# Phase 9 Implementation Report — Recovery Evaluation (trimmed plan)

Date: 2026-11-29 · Prepared for independent technical review · Status: **In review, not complete.**

Terminology: *implemented* means code exists. *Tested* means automated tests ran and passed.
*Measured* means a metric was recorded under a protocol. *Independently verified* means someone
other than the implementer reproduced it.

Plan change: on 2026-11-29 the owner dropped Phase 7 (ML) because they are targeting a software
engineering role, and asked for the recovery evaluation next (ADR-0025). Phase 8 (simulator),
the one-page incident summary, Phase 11 (one benchmark pass) and Phase 12 (resume and interview
pack) follow in trimmed form.

Everything in this phase was built and tested **by the AI assistant in one Linux cloud
container**. The measurements come from the 74 Phase 6 runs that are already committed, so no
lab run was needed. The owner then built and tested it on their Mac (debug 476/476, results
byte-identical) and pushed it as `7bfbe3a`. CI has not been checked yet, and nothing is
independently verified.

Base: the owner's `main` at `da972e4` (Phase 6). The change set also contains the Phase 6
close-out (criteria 6.13 to 6.15 in `acceptance-criteria.md` and `PROGRESS.md`) and removes the
empty file `main` that was committed by mistake at the repository root. The assistant ran no git
command in the owner's repository.

---

## 1. Phase objective
Answer, for every kind of fault the lab injects: how long until the monitoring notices, how long
users are affected, how much of that time nobody is alerted, how long the database takes to
recover, and whether recovery meets the RTO and RPO. Use recorded ground truth only, and make the
result reproducible on every build.

## 2. Business problem addressed
An incident costs money for as long as users are affected. That time is roughly time to detect
plus time to act plus time to recover. Teams usually measure MTTR, but the expensive part is often
the stretch before anyone is alerted. This phase measures that stretch per fault type, so the
engineering effort goes to the fault types with the most unalerted user impact, not to the ones
that are already caught in 4 seconds.

## 3. Architecture decisions
ADR-0025 (new): evaluate the recorded runs instead of re-running the lab; define the metrics; group
by fault kind and network path; take detection from the live rule alerts; output rounded to
milliseconds so that it is byte-identical on every platform; ML dropped. Reuses ADR-0024 (ground
truth from the oracle path) and the Phase 6 coverage function `chaos::detection_coverage`
unchanged, so detection is counted exactly as in Phase 6.

## 4. Files created and modified
New:
- `include/faulttwin/eval/dataset.hpp`, `src/eval/dataset.cpp`: loads one dataset run (index.csv,
  scenario.json, labels.csv, oracle.csv, outcome.json, detections.jsonl) with column lookup by
  header name and a quoting-aware CSV splitter.
- `include/faulttwin/eval/recovery.hpp`, `src/eval/recovery.cpp`: the incident timeline of a run,
  group statistics, median, mean and max.
- `src/eval/CMakeLists.txt` (library `faulttwin::eval`), `src/recovery_cli/` (`faulttwin-recovery`).
- `tests/unit/eval/recovery_test.cpp` (8 tests), `tests/cli/recovery_reproduces.cmake`.
- `results/phase-09/recovery/` (runs.csv, by-fault.csv, by-category.csv, summary.json, summary.md),
  `results/phase-09/{gcc,clang}/` (preset logs).
- `docs/adr/0025-recovery-evaluation-from-recorded-chaos-runs.md`, this report.

Modified: `src/CMakeLists.txt`, `tests/CMakeLists.txt` (2 CLI tests),
`docs/evaluation/metric-definitions.md` (REC-TTI, REC-IMPACT, REC-BLIND, REC-TTR, REC-UNSERVED),
`docs/architecture/acceptance-criteria.md`, `docs/PROGRESS.md`, `docs/evaluation/verified-results.md`,
`docs/resume/evidence-ledger.md`, `README.md`.

Deleted: `main` (empty, committed by mistake in `da972e4`).

## 5. Dependencies introduced and justification
None. The evaluator uses the existing in-tree JSON parser and the Phase 6 chaos library. It does
not need libpq.

## 6. Algorithms and data structures
For each run: the first fault apply and the last revert come from the controller timestamps.
Detection coverage is `chaos::detection_coverage` (Phase 6), with any rule alert from the apply
until 30 s after the revert counting for a step, and from 30 s before an onset until 30 s after
its end counting for an episode. The unalerted impact of an episode is
`clamp(first alert − onset, 0, duration)`, or the whole duration when no alert came. The workload
figures are sums over the one-second oracle rows from the first apply onwards. Groups are
`std::map`s keyed by fault group and category, so output order is deterministic.

## 7. Time and space complexity
Loading is linear in the dataset size (8.6 MB, about 0.1 s). A timeline is O(F·D + E·D + T)
for F fault steps, E episodes, D alerts and T ticks. The whole evaluation takes well under a
second.

## 8. Memory ownership decisions
All values are owned: `RunData` holds vectors of plain structs, and the timelines are copied
into the `Evaluation` result. There are no raw owning pointers and no shared state.

## 9. Thread-safety considerations
Single-threaded, pure functions over loaded data. No locks are needed.

## 10. Failure scenarios handled
A missing file, a missing column, a short row, a bad number or time, invalid JSON and missing
outcome sections each produce an error that names the run and the file. Nothing is silently
treated as zero. Runs marked invalid in the index are skipped (none are invalid in this campaign).
A run without faults yields an empty timeline.

## 11. Security considerations
The tool only reads local files, and they are parsed with bounded JSON limits (4 MiB, depth 32).
It opens no network connection and needs no credentials.

## 12. Results of the new functionality
**MEASURED (from the Phase 6 campaign, 74 runs, Linux container lab).** Full tables:
`results/phase-09/recovery/summary.md`.

| | value |
|---|---|
| runs with user impact | 36 / 74 |
| impact runs where an alert fired | 20 / 36 |
| user-impact seconds | 739.0 |
| user-impact seconds before any alert | **445.0 (60.2%)** |
| time to detect, mean / median (detected runs) | 6.8 / 3.8 s |
| time to recover after the revert, mean / median / max | 1.1 / 1.0 / 15.4 s |
| recovered within RTO (60 s) | 74 / 74 |
| RPO = 0 (no acknowledged write lost) | 74 / 74 |
| writes offered after the first fault / not served | 57,860 / 5,579 (9.6%) |

By category (impact seconds, of which unalerted):
- database (crash, stop, pause): 209 s, of which 44 s unalerted. Every impact run alerted, median
  time to detect 3.6 s.
- network, client path: 184 s, **all unalerted** (0 of 8 impact runs alerted), 2,405 writes not
  served. These faults sit between the application and the database, and the monitor talks to
  the database directly, so it never sees them.
- replication: 165 s, of which 88 s unalerted (partitions and resets of the replication path:
  0 alerts; bandwidth limit and replay stall: alerted after about 16 s).
- resource (CPU, memory, I/O pressure): 59 s, all unalerted. The CPU-throttled primary is the only
  resource fault with user impact.
- overlap: 122 s, of which 70 s unalerted.

What this means:
1. Detection, not recovery, dominates the user impact in this lab. PostgreSQL recovers within
   about 1 s of the fault being removed (crash recovery included), but 60% of the impact had no
   alert at all.
2. The biggest single gap is the client path: 41% of all unalerted impact (184 of 445 s), and
   none of it is visible to a database-side monitor. The fix is an application-side signal, such
   as a synthetic write probe or an SLO alert on client write success and latency. That is a
   recommendation, not a measured result.
3. The rules are already fast for node failures (about 3.5 s), so tuning them further buys little.

Not measured: recovery with an operator or automated failover (the lab reverts faults on a
schedule and never fails over), production workloads, and repeated campaigns (the whole data is
one campaign, 2 runs per scenario).

## 13. Actual build and test commands
```
cmake --preset release && cmake --build build/release --target faulttwin-recovery
build/release/src/recovery_cli/faulttwin-recovery results/phase-06/datasets results/phase-09/recovery
FAULTTWIN_RESULTS_PHASE=phase-09 scripts/verify-presets.sh gcc
FAULTTWIN_RESULTS_PHASE=phase-09 scripts/verify-presets.sh clang
clang-tidy-18 -p <debug build> --warnings-as-errors='*' src/eval/*.cpp src/recovery_cli/main.cpp
```

## 14. Test results
Linux container, `scripts/verify-presets.sh` (logs in `results/phase-09/{gcc,clang}/`):

| Compiler | debug | release | asan-ubsan | tsan |
|---|---|---|---|---|
| GCC 13.3 | 476/476 | 478/478 | 476/476 | 476/476 |
| Clang 18.1 | 476/476 | 478/478 | 476/476 | 476/476 |

Phase 6 had 466/468; the 10 new tests are 8 `RecoveryEvalTest.*` unit tests and 2 CLI tests
(`cli.recovery_evaluation_reproduces`, `cli.recovery_usage`). clang-tidy 18 (CI flags) and
clang-format 18 are clean on the new files. Integration tests were not re-run: no lab code changed.

owner's Mac (Apple Silicon, AppleClang, debug preset, 2026-11-29): 476/476 passed, including
`cli.recovery_evaluation_reproduces`, so the recovery results are byte-identical on macOS and
Linux. The lab integration tests were skipped (FT_INTEGRATION not set). Log:
`results/phase-09/macos/appleclang-debug.ctest.log`.

## 15. Sanitizer results
ASan + UBSan and TSan presets pass with GCC and Clang (table above). No new suppressions.

## 16. Benchmark results
None in this phase (Phase 11).

## 17. Baseline comparison
The baseline is the Phase 6 coverage: the recomputed coverage matches it exactly (28/82 steps,
20/36 episodes), which checks that the loader and the coverage definition are the same.

## 18. Raw evidence artifact locations
`results/phase-09/recovery/` (results), `results/phase-09/{gcc,clang}/` (preset logs). The input
is `results/phase-06/datasets/` (SHA-256 manifests per run).

## 19. Updated evidence ledger
Rows REC-BLIND, MON-DETLAT, REC-TTR, REC-RTO/RPO and REC-UNSERVED were added to
`docs/resume/evidence-ledger.md`, all MEASURED (container lab), none independently verified.

## 20. Git status and commit SHA
Base `da972e4`. The owner committed and pushed the change set as `7bfbe3a`. This Mac-run
record is a follow-up commit.

## 21. Known bugs and limitations
- One lab, one host, one campaign, 2 runs per scenario: the numbers describe this lab only.
- "Time to recover" is the database's own recovery after the controller removes the fault. It is
  not an end-to-end MTTR, because no human or automated remediation is involved.
- Time to restore (fault start to recovered) is mostly the scripted fault duration.
- Time to impact can be slightly negative (down to −0.26 s), because onsets are one-second ticks
  that can start just before the apply timestamp.
- Write downtime counts whole one-second ticks.

## 22. Incomplete requirements
From the original Phase 9 plan, not done under the trimmed plan: the safety filter, the
ABSTAIN outcome, approval records, Experiment 4 (recovery policy comparison) and Experiment 8
(safety evaluation). Phase 7 (ML) was dropped.

## 23. Questions requiring architecture review
- Should the next lab change add an application-side write probe as a monitored signal? The
  data says that is where most unalerted impact is.
- Should a failover policy be added to the lab, so that a future campaign can measure real
  remediation time?

## 24. Practical learning exercises
1. Change the grace window to 10 s (`--grace-seconds 10`) and explain which detections disappear.
2. Add a "time to first alert after onset" percentile column per fault group.
3. Compute how many unserved writes each alerted second would have saved if remediation took 30 s.

## 25. Interview questions with explanations
- *Why measure unalerted impact instead of MTTR?* Because MTTR hides the detection gap: a fault
  that nobody is alerted to has no clock running until a user complains. Here it was 60% of the
  impact.
- *How do you know the monitor did not cheat?* The impact comes from a separate path (direct
  oracle connections and the load generator's acknowledgements), not from the monitored
  telemetry (ADR-0024).
- *Why are the results byte-identical across platforms?* libstdc++ and libc++ use different
  clock resolutions, so raw doubles from time differences can differ in the last bit. Rounding
  to milliseconds with integer arithmetic removes that.

## 26. Phase acceptance criteria and current status
See `docs/architecture/acceptance-criteria.md`, Phase 9 (trimmed): 9.1 to 9.8.
