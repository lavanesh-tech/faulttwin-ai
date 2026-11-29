#pragma once

#include <string>

namespace faulttwin::chaos::testing {

/// A complete, valid scenario file; tests edit it to make it invalid.
inline std::string scenario_text(
    const std::string& id = "unit-latency",
    const std::string& faults = R"([{"id":"lat","kind":"network_latency","target":"pg-primary",)"
                                R"("path":"client","params":{"latency_ms":300},)"
                                R"("start_s":0,"duration_s":10}])",
    int baseline = 20, int max_recovery = 60, int tail = 10) {
    return R"({
  "schema": "faulttwin.scenario.v1",
  "id": ")" +
           id + R"(",
  "description": "unit test scenario",
  "category": "network",
  "topology": {"primary": "pg-primary", "replicas": ["pg-replica-1", "pg-replica-2"]},
  "workload": {"clients": 2, "rate_per_client": 5, "payload_bytes": 32},
  "seed": 42,
  "timeline": {"baseline_s": )" +
           std::to_string(baseline) + R"(, "max_recovery_s": )" + std::to_string(max_recovery) +
           R"(, "tail_s": )" + std::to_string(tail) + R"(},
  "faults": )" +
           faults + R"(,
  "ground_truth": {"record": ["fault_applied", "fault_reverted", "failure_onset", "failure_end",
                             "recovered", "detection_fired", "detection_resolved"]},
  "failure_definition": {"write_availability_below": 0.9, "p99_latency_ms_above": 500,
                         "replica_lag_seconds_above": 10, "replica_lag_bytes_above": 16777216,
                         "node_unavailable_s": 5, "sustain_s": 5},
  "invariants": ["no_acknowledged_write_lost", "replicas_converge", "single_primary",
                 "all_faults_reverted"],
  "recovery_criteria": {"within_s": 60, "write_availability_at_least": 0.98,
                        "replica_lag_bytes_below": 1048576, "all_nodes_up": true, "hold_s": 5},
  "expected_outcome": {"failure": true, "reasons": ["write_availability"]}
})";
}

}  // namespace faulttwin::chaos::testing
