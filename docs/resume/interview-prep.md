# Interview Prep

Practise the pitch out loud until it fits in 60 seconds, then learn the STAR story and the ten
questions. Every answer uses only numbers from the [walkthrough](../project-walkthrough.md).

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
