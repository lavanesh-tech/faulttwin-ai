# ADR-0025: Recovery evaluation from recorded chaos runs; ML phase dropped

- Status: Accepted (Phase 9, trimmed plan). Supersedes the Phase 7 parts of ADR-0008.
- Date: 2026-11-29

## Context
On 2026-11-29 the owner trimmed the remaining plan to fit the time left and their target role
(software engineering, not machine learning). They dropped Phase 7 (ML training and native
inference) and asked for the recovery evaluation next: for each kind of fault, how long until
it is detected, how long users are affected, and how long recovery takes, with
business-impact numbers.

The Phase 6 campaign already recorded everything needed for this, and it has ground truth that
does not depend on the monitored path (ADR-0024): fault apply and revert times from the fault
controller, failure episodes from the oracle and the load generator, the live rule alerts, the
recovery check and the four invariants. A new lab campaign would cost about 75 minutes and
give the same kind of data.

## Decision
1. **Evaluate recorded runs, do not re-run the lab.** `faulttwin-recovery` reads the committed
   datasets (`results/phase-06/datasets/`, 74 runs) and computes one incident timeline per
   run. The same inputs always give byte-identical output: numbers are rounded to milliseconds
   with integer arithmetic, so libstdc++ (nanosecond clock) and libc++ (microsecond clock)
   agree. A CTest case (`cli.recovery_evaluation_reproduces`) recomputes the committed results
   on every build, on Linux, macOS and CI.
2. **Metrics per run** (definitions in `docs/evaluation/metric-definitions.md` §6):
   time to detect (MON-DETLAT: first rule alert for a fault step minus the first fault apply,
   with the Phase 6 30 s grace after a revert), time to impact (first failure onset minus first
   apply), impact seconds (episode durations), **impact seconds with no alert yet** (each episode
   up to its first alert, or the whole episode), write downtime (REC-DT: seconds where writes
   were offered and none were acknowledged), time to recover after the revert, RTO compliance
   (the scenario's 60 s window), RPO = 0 compliance (no acknowledged write lost), and writes
   offered and not served after the first fault.
3. **Grouping.** Single-fault runs are grouped by fault kind, and network faults also by path
   (`network_latency@client` and `network_latency@replication` are different incidents).
   Runs with several faults form the `overlap` group, so no run is counted twice.
4. **Detection source.** The live Phase 4 rule alerts recorded in `detections.jsonl`. Recomputed
   coverage matches Phase 6 exactly (28/82 steps, 20/36 episodes).
5. **ML dropped.** No model is trained. A prototype (gradient-boosted trees, C++ inference) was
   started and set aside outside the repository. One finding from it matters for any future model:
   every Phase 6 run has the same timeline (20 s baseline, then the fault), so a "fault active"
   label can be learned from elapsed time alone. Any future model must train on the failure label
   and drop features that track elapsed time.

## Consequences
- The results describe this lab: one host, a fixed 20 writes/s workload, faults reverted by the
  controller after a fixed duration. "Time to recover" is PostgreSQL's own recovery after the
  fault is removed. It is not the time an operator or an automated failover would need, because
  this lab never fails over. "Time to restore" (first apply to recovered) is dominated by the
  fault's scripted duration, so it is reported but not used as an MTTR claim.
- Experiment 4 (comparing recovery policies, at least 10 runs each) and Experiment 8 (safety
  evaluation) are not run. Both need recovery actions that the lab does not have yet.
- The evaluator has no lab dependency. It builds without libpq and runs in CI in under a
  second.
