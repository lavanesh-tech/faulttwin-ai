# ADR-0024: Chaos datasets and ground-truth labels

- Status: Accepted (Phase 6). Feeds Phase 7 (ML training) and Phase 9 (recovery evaluation).
- Date: 2026-11-28

## Context
Phase 7 trains a model on labelled telemetry, so Phase 6 must produce data whose labels mean
something. Two traps matter most:
- **Labelling from the data the model sees.** If "failure" were defined from the monitored
  telemetry, a monitoring outage (telemetry loss) would be labelled as a database failure, and
  a model would learn to predict its own blind spots.
- **Leakage across splits.** Seconds of one run are strongly correlated. Splitting one run
  across train and test inflates every metric.

## Decision
1. **Scenario files** (`scenarios/*.json`, schema `faulttwin.scenario.v1`) carry the ten Module G
   parts: id, topology, workload, fault configuration (1-4 steps, which may overlap on different
   targets), seed, ground-truth events to record, failure definition, invariants, recovery
   criteria and expected outcome. Parsing is strict: every field is required, unknown fields
   and out-of-range values are errors, and a file's name must be its id. The configuration hash
   (SHA-256 of topology, workload, timeline, faults and failure definition, excluding id, seed
   and expectations) counts distinct configurations.
2. **Two observation paths.** The runner samples every node twice per 1 s tick:
   - the **monitored path**, through the monitor proxies, the way `faulttwin-monitor` sees the
     cluster. These snapshots become `observations.csv` (the Phase 4 feature observations) and
     feed the Phase 4 rule detector, replayed offline;
   - the **oracle path**, direct connections that no fault touches. Together with the load
     generator's own counters these give the ground truth (`oracle.csv`).
3. **Failure labels come only from the oracle and the load generator.** A tick fails when a
   condition holds for `sustain_s` (or `node_unavailable_s` for unreachable nodes):
   write availability (acknowledged / scheduled writes) below the threshold, p99 write latency
   above it, primary unreachable or in recovery, a replica unreachable, or replica lag (seconds
   or bytes) above it. The onset is back-dated to the first tick of the sustained stretch, not
   the tick where the sustain window completes. Episodes are
   maximal runs of failing ticks. `onset_within_<H>s` marks ticks with an episode starting
   within the horizon (prediction target).
4. **Replica lag in seconds** uses the primary's `pg_stat_replication.replay_lag` when the link
   exists; zero when the replica has replayed everything; otherwise the replica's own time since
   last replay while WAL is pending (a partitioned replica has no link on the primary).
5. **Integrity is checked, not assumed.** Writers record every acknowledged `(client, seq)`; a
   request cut by a connection loss or timeout is *in doubt*. After the run, every
   acknowledged row must be on the primary, rows that are neither acknowledged nor in doubt are
   unexplained, and replicas must converge to the primary's row count after replay catches up.
   Also checked: exactly one node out of recovery, and no fault still active on the controller.
6. **Files per run** (`<out>/<scenario>/run-NN/`): `scenario.json`, `observations.csv`,
   `oracle.csv`, `labels.csv`, `events.jsonl` (ground-truth timestamps: fault applied/reverted,
   failure onset/end, recovered, detection fired/resolved), `detections.jsonl`, `outcome.json`
   (the scenario plus the actual outcome, invariants, recovery and detection coverage) and
   `manifest.json` (schema `faulttwin.dataset.v1`: SHA-256 and row count of every file, the
   feature-schema and rule-set versions, the label definition, seeds, git commit and
   environment). A campaign adds `index.csv` and `campaign.json`.
7. **Split unit is the run.** The manifest says so; Phase 7 must split by `run_id` (and should
   also hold out whole scenarios).
8. **Reproducible orchestration, not reproducible data.** The schedule, workload and seeds are
   fixed, and every run records its seed and commit, but timing on a real cluster varies. Runs
   are repeated (`--repeat`) and the campaign reports how consistently each scenario produced
   its expected outcome.
9. **A run that cannot be carried out is invalid, not missing.** Preflight (no active fault,
   cluster healthy, replicas caught up), refused or failed faults, and failed reverts mark the
   run invalid with a reason. Invalid runs are listed and excluded from the rates.

## Alternatives considered
- **Labels from the injected fault windows ("fault active = failure"):** simple, but wrong: a
  100 ms latency fault harms nothing, and a crash harms writes for longer than the fault lasts.
  Fault windows are recorded as their own columns (`active_steps`) instead.
- **Labels from the Phase 4 detector:** circular for Phase 7 and it would hide the detector's
  misses, which the campaign is meant to measure.
- **Parquet output:** smaller, but it needs Arrow in the C++ build. CSV and JSON lines with
  SHA-256 manifests are enough at this size and readable by every tool.

## Consequences
- The per-container CPU and memory of the database nodes are not in the observations: the
  monitor reads PostgreSQL only. Resource-pressure scenarios are therefore hard to detect from
  these features; this is reported, not hidden.
- Expected outcomes are the author's predictions written before the campaign. Mismatches are
  findings and are reported as such; expectations are not edited to match.
