# FaultTwin

FaultTwin is a PostgreSQL reliability platform written in C++20. It monitors a primary and two
streaming replicas, detects failures with a rule engine, stores incidents behind a REST API, and
runs controlled failure experiments to measure data loss, recovery time and monitoring blind
spots.

I designed and built it on my own, from requirements to benchmarks. All results below come from
files committed in `results/`.

## Problem

When a database cluster fails, a business needs to know two things: was any customer data lost,
and how long were customers affected before an engineer was alerted? Most teams find the gaps in
their monitoring during a real outage. FaultTwin finds them beforehand. It breaks a lab cluster
on purpose and compares what the monitor reported with what actually happened.

## Results

| Area | Result |
| --- | --- |
| Data safety | 0 of 83,533 acknowledged writes lost across 74 failure experiments (37 scenarios, run twice) |
| Recovery | All 74 runs recovered within the 60-second target; median 1.0 s after the fault was removed |
| Monitoring gap | 60% of user-impact time (445 of 739 s) had no alert; client-side network faults were never detected |
| API performance | 109,000 requests/s on `/api/v1/nodes` with 0.27 ms p99 latency and 0 failures in 16,050,143 requests |
| Concurrency | Ingest pipeline 5x faster than a single thread for CPU-heavy events |
| Testing | 477 tests on GCC, Clang and AppleClang; clean under AddressSanitizer, UBSan and ThreadSanitizer; GitHub Actions CI |

The monitoring gap is the most useful finding. The monitor watches the database, so it cannot see
a slow or broken network between the application and the database. The fix is to add client-side
health probes, and the experiments show which failure types need them.

Test setup: a three-node Docker lab on one host. API and ingest numbers were measured on an
Apple M5 Pro over loopback. The failure experiments ran in a Linux container. These numbers
describe this lab, not a production system.

## What I built

- Designed a bounded multi-producer, multi-consumer queue with three overload policies (block,
  reject, drop oldest) and exact accounting, so no telemetry is lost silently under load.
- Wrote a PostgreSQL collector on libpq with connection and query deadlines and a read-only,
  least-privilege database role. A frozen server costs one timeout instead of hanging the monitor.
- Built feature extraction over rolling time windows (90 features per node) and a rule engine
  with sustain, hysteresis and cooldown to reduce false alerts. Missing data is never treated as
  zero.
- Built `faulttwind`, a service that records incidents in a separate PostgreSQL database and
  serves them over a versioned REST API, with Prometheus metrics and structured JSON logs.
- Built a fault controller that injects 13 kinds of failures (node crash, stop and pause, network
  latency, bandwidth limits, connection resets, partitions, replication pause, CPU, memory and
  disk pressure) through Docker and Toxiproxy. It runs 11 safety checks before every fault,
  writes an audit log and reverts each fault automatically.
- Wrote 37 failure scenarios and a runner that records both the monitor's view and a ground-truth
  view of the cluster, so detection gaps can be measured.
- Wrote a recovery evaluator that reports time to detect, time to recover, user-impact time, RTO
  and RPO for each failure type. Its output is identical on Linux and macOS and is checked in CI.
- Benchmarked the full system with Google Benchmark and a custom HTTP load generator.
- Set up CMake presets with sanitizers, clang-tidy, clang-format and a GitHub Actions pipeline,
  and recorded 26 design decisions as ADRs.

## Architecture

```
Application load --> Toxiproxy --> PostgreSQL primary --> 2 streaming replicas
                        ^
Fault controller -------+   (13 fault types, 11 safety checks, audit log)

Collector (read-only role) --> ingest queue --> features --> rule engine
                                                                 |
                                                                 v
                           faulttwind: incident store (PostgreSQL), REST API, metrics

Experiment runner --> recorded runs --> recovery evaluator (detect time, recover time, RTO, RPO)
```

## Tech stack

C++20, CMake, GoogleTest, Google Benchmark, PostgreSQL 17, libpq, Drogon, Docker Compose,
Toxiproxy, Prometheus, Grafana, GitHub Actions, Linux, macOS.

## Build and test

Requirements: CMake 3.25 or newer, Ninja, GCC 13+ or Clang 18+ (AppleClang 21 on macOS), and
Docker with Compose v2 for the lab. The PostgreSQL parts need libpq (`brew install libpq` or
`apt-get install libpq-dev`), and the service needs jsoncpp. Without them those targets are
skipped and everything else still builds.

```bash
cmake --preset debug          # also: release, asan-ubsan, tsan
cmake --build --preset debug
ctest --preset debug
```

## Run the lab

```bash
scripts/lab-init-env.sh                     # creates .env with random passwords (git-ignored)
docker compose up -d --wait                 # primary + 2 replicas on 127.0.0.1:55432-55434
set -a; . ./.env; set +a
./build/debug/src/monitor/faulttwin-monitor --cycles 10 --detect
scripts/run-integration-tests.sh build/debug
```

Start the service and query it:

```bash
./build/debug/src/server/faulttwind --source postgres --store postgres
curl -s '127.0.0.1:8080/api/v1/incidents?state=open&limit=10'
```

The API contract is in `docs/api/openapi.yaml`.

## Run the failure experiments

```bash
./build/debug/src/chaos_cli/faulttwin-chaos validate scenarios
scripts/run-chaos-campaign.sh build/debug --only db-pause-replica-1 --out /tmp/chaos-quick
scripts/run-chaos-campaign.sh build/debug --repeat 2        # full run, about 76 minutes
./build/debug/src/recovery_cli/faulttwin-recovery results/phase-06/datasets /tmp/recovery
```

The fault controller only works inside the lab. It refuses unless the lab environment, its
private token and an allow-listed, labelled lab target all check out.

## Run the benchmarks

```bash
scripts/run-final-benchmarks.sh clang
```

## Repository layout

```
include/faulttwin/, src/   Libraries and programs: concurrency, ingest, collectors, features,
                           detection, storage, api, observability, faults, chaos, eval
scenarios/                 37 failure scenarios
tests/                     Unit tests, lab integration tests, CLI checks
bench/                     Benchmarks and the HTTP load generator
compose.yaml, lab/, infra/ PostgreSQL lab, Toxiproxy, Prometheus and Grafana
results/                   Raw logs and measurements
docs/                      Design decisions (ADRs), architecture, evaluation, reports
```

## Documentation

- [Project walkthrough](docs/project-walkthrough.md): the full story from design to results
- [Verified results](docs/evaluation/verified-results.md) and [limitations](docs/evaluation/limitations.md)
- [Architecture](docs/architecture/overview.md) and [design decisions](docs/adr/)
- [Progress by phase](docs/PROGRESS.md) and [phase reports](docs/phase-reports/)

## Limitations

- One three-node lab on one host. The results describe this setup, not production.
- Detection is rule-based. It caught 28 of 82 injected fault steps. It never detected client-side
  network faults, resource pressure (CPU, memory, disk) or workload spikes.
- Recovery means PostgreSQL recovering after a fault is removed. There is no automatic failover.
- Benchmarks use loopback without TLS, with the client and server on the same machine.

## Development process

I own the design, review every change, and build, test and commit it myself. I used an AI coding
assistant for implementation help. Results are reported only when they have been measured.

## License

Not yet chosen. Third-party components keep their own licenses (GoogleTest: BSD-3-Clause; Google
Benchmark: Apache-2.0; libpq and the PostgreSQL image: PostgreSQL License; Drogon: MIT; Trantor:
BSD-3-Clause; jsoncpp: MIT; Prometheus and Grafana: Apache-2.0 and AGPL-3.0, used as separate
services).
