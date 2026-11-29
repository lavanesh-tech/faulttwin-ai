# Resume Bullets

Every number below was re-checked against the committed result files on 2026-11-29 (commit
`19a5105`). The source of each one is in the Phase 12 section of
[`evidence-ledger.md`](evidence-ledger.md). Structure: action + problem + solution + measured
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
- 109k requests/s and 16M requests are from the owner's Mac (Apple M5 Pro, loopback, closed loop).
- The chaos numbers come from one 74-run campaign in a Linux container lab. Re-running it on the
  Mac (`scripts/run-chaos-campaign.sh build/debug --repeat 2 --out <dir>`, about 76 minutes) would
  make it owner-reproduced.
- Not claimed: ML, prediction, AI, production use, or a downtime reduction. None were measured.
