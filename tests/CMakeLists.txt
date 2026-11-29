include(GoogleTest)

add_executable(faulttwin_unit_tests
  unit/node_id_test.cpp
  unit/node_role_test.cpp
  unit/validation_test.cpp
  unit/synthetic_test.cpp
  unit/cli_options_test.cpp
  unit/cli_report_test.cpp
  unit/bounded_queue_test.cpp
  unit/queue_stress_test.cpp
  unit/order_tracker_test.cpp
  unit/pipeline_test.cpp
  unit/collectors/primitives_test.cpp
  unit/collectors/pg_collector_test.cpp
  unit/collectors/rates_topology_test.cpp
  unit/collectors/linux_resources_test.cpp
  unit/features/rolling_window_test.cpp
  unit/features/feature_extractor_test.cpp
  unit/detection/rule_engine_test.cpp
  unit/detection/scenario_evaluation_test.cpp
  unit/detection/detect_options_test.cpp
  unit/detection/online_detector_test.cpp
  unit/detection/learned_test.cpp
  unit/core/json_test.cpp
  unit/core/time_logger_test.cpp
  unit/core/metrics_test.cpp
  unit/storage/memory_store_test.cpp
  unit/storage/recorder_test.cpp
  unit/api/api_service_test.cpp
  unit/core/sha256_test.cpp
  unit/faults/guards_test.cpp
  unit/faults/controller_test.cpp
  unit/faults/backend_test.cpp
  unit/faults/fault_model_test.cpp
  unit/chaos/scenario_test.cpp
  unit/chaos/analysis_test.cpp
  unit/chaos/loadgen_test.cpp
  unit/chaos/experiment_test.cpp
  unit/chaos/chaos_options_test.cpp
  unit/eval/recovery_test.cpp)
# faulttwin_cli_lib links faulttwin::telemetry PUBLICly, so the telemetry library
# arrives transitively. Listing it again duplicates it on the link line, which
# Apple's linker reports as "ignoring duplicate libraries".
# faulttwin::ingest brings faulttwin::concurrency with it (PUBLIC), and both share
# faulttwin::telemetry with faulttwin_cli_lib; CMake de-duplicates static libraries
# that arrive through different direct dependencies.
# faulttwin_monitor_lib also brings faulttwin::collectors; it is no longer listed directly
# because faulttwin_detect_lib provides it in every configuration.
# faulttwin_detect_lib brings faulttwin::detection, faulttwin::features and
# faulttwin::collectors with it (PUBLIC).
# faulttwin::api brings faulttwin::storage, faulttwin::observability and faulttwin::core.
# Phase 6: faulttwin::chaos brings faulttwin::faults; faulttwin_faultctl_lib and
# faulttwin_chaos_cli_lib are the option parsers of ft-faultctl and faulttwin-chaos.
# Phase 9: faulttwin::eval (recovery evaluation) brings faulttwin::chaos with it.
target_link_libraries(faulttwin_unit_tests PRIVATE faulttwin_cli_lib faulttwin::ingest
                                                   faulttwin_detect_lib faulttwin::api
                                                   faulttwin::chaos faulttwin::faults_service
                                                   faulttwin_faultctl_lib faulttwin_chaos_cli_lib
                                                   faulttwin::eval GTest::gtest_main)
target_compile_definitions(faulttwin_unit_tests PRIVATE FAULTTWIN_SOURCE_DIR="${PROJECT_SOURCE_DIR}")
if(FAULTTWIN_HAVE_LIBPQ)
  target_sources(faulttwin_unit_tests PRIVATE unit/monitor_cli_test.cpp
                                             unit/server/daemon_options_test.cpp)
  target_link_libraries(faulttwin_unit_tests PRIVATE faulttwin_monitor_lib faulttwin_server_lib)
endif()
faulttwin_set_project_warnings(faulttwin_unit_tests)

# PRE_TEST discovery lists tests when ctest runs rather than at build time, so a
# sanitizer runtime problem surfaces as a test failure instead of a build error.
gtest_discover_tests(faulttwin_unit_tests DISCOVERY_MODE PRE_TEST)

# ---- CLI tests: run the real executable ---------------------------------------
add_test(NAME cli.help COMMAND faulttwin-synth --help)
set_tests_properties(cli.help PROPERTIES PASS_REGULAR_EXPRESSION "Usage: ")

add_test(NAME cli.rejects_unknown_option COMMAND faulttwin-synth --bogus)
set_tests_properties(cli.rejects_unknown_option PROPERTIES WILL_FAIL TRUE)

add_test(NAME cli.rejects_out_of_range_fraction COMMAND faulttwin-synth --invalid-fraction 1.5)
set_tests_properties(cli.rejects_out_of_range_fraction PROPERTIES WILL_FAIL TRUE)

add_test(NAME cli.ground_truth_matches
         COMMAND faulttwin-synth --nodes 5 --samples-per-node 400 --seed 7
                 --invalid-fraction 0.3 --quiet)
set_tests_properties(cli.ground_truth_matches PROPERTIES PASS_REGULAR_EXPRESSION
                     "ground-truth mismatches   0\n")

add_test(NAME cli.deterministic_output
         COMMAND ${CMAKE_COMMAND}
                 -DCLI=$<TARGET_FILE:faulttwin-synth>
                 -DOUT_DIR=${CMAKE_CURRENT_BINARY_DIR}
                 -P ${CMAKE_CURRENT_SOURCE_DIR}/cli/check_deterministic.cmake)

# ---- faulttwin-detect (Phase 4) ---------------------------------------------------------
add_test(NAME cli.detect_help COMMAND faulttwin-detect --help)
set_tests_properties(cli.detect_help PROPERTIES PASS_REGULAR_EXPRESSION "validation scenarios only")

add_test(NAME cli.detect_rejects_overlapping_splits
         COMMAND faulttwin-detect evaluate --validation-seeds 1-10 --test-seeds 5-20)
set_tests_properties(cli.detect_rejects_overlapping_splits PROPERTIES WILL_FAIL TRUE)

add_test(NAME cli.detect_scenario COMMAND faulttwin-detect scenario --seed 3 --format jsonl)
set_tests_properties(cli.detect_scenario PROPERTIES PASS_REGULAR_EXPRESSION
                     "\"type\":\"episode\".*\"type\":\"detection\"")

add_test(NAME cli.detect_deterministic
         COMMAND ${CMAKE_COMMAND}
                 -DCLI=$<TARGET_FILE:faulttwin-detect>
                 -DOUT_DIR=${CMAKE_CURRENT_BINARY_DIR}
                 -P ${CMAKE_CURRENT_SOURCE_DIR}/cli/check_detect_deterministic.cmake)

# ---- Phase 9: recovery evaluation ----------------------------------------------------
# Recomputes the committed recovery results from the committed Phase 6 datasets and
# requires byte-identical output (millisecond precision, platform independent).
add_test(NAME cli.recovery_evaluation_reproduces
         COMMAND ${CMAKE_COMMAND} -DTOOL=$<TARGET_FILE:faulttwin-recovery>
                 -DDATASETS=${PROJECT_SOURCE_DIR}/results/phase-06/datasets
                 -DEXPECTED=${PROJECT_SOURCE_DIR}/results/phase-09/recovery
                 -DOUT=${CMAKE_CURRENT_BINARY_DIR}/recovery-check
                 -P ${PROJECT_SOURCE_DIR}/tests/cli/recovery_reproduces.cmake)
add_test(NAME cli.recovery_usage COMMAND faulttwin-recovery)
set_tests_properties(cli.recovery_usage PROPERTIES WILL_FAIL TRUE)

# ---- Integration tests (need libpq; cluster tests also need FT_INTEGRATION=1) ----------
# Tests that need the Docker Compose lab skip unless FT_INTEGRATION=1, so plain `ctest` stays
# green without Docker. They share one cluster and stop/pause its containers, so they hold a
# common resource lock and never run in parallel with each other.
if(FAULTTWIN_HAVE_LIBPQ)
  add_executable(faulttwin_integration_tests integration/lab_test.cpp integration/metadb_test.cpp)
  target_link_libraries(faulttwin_integration_tests PRIVATE faulttwin::collectors_pg
                                                            faulttwin::detection
                                                            faulttwin::storage_pg GTest::gtest_main)
  target_compile_definitions(faulttwin_integration_tests
                             PRIVATE FAULTTWIN_SOURCE_DIR="${PROJECT_SOURCE_DIR}")
  faulttwin_set_project_warnings(faulttwin_integration_tests)
  gtest_discover_tests(faulttwin_integration_tests DISCOVERY_MODE PRE_TEST
                       TEST_PREFIX "integration."
                       PROPERTIES LABELS integration RESOURCE_LOCK faulttwin_lab TIMEOUT 180)

  if(TARGET faulttwind)
    add_test(NAME cli.faulttwind_help COMMAND faulttwind --help)
    set_tests_properties(cli.faulttwind_help PROPERTIES PASS_REGULAR_EXPRESSION "FT_METADB_PASSWORD")
    add_test(NAME cli.faulttwind_refuses_remote_listen COMMAND faulttwind --listen 0.0.0.0:0)
    set_tests_properties(cli.faulttwind_refuses_remote_listen PROPERTIES WILL_FAIL TRUE)
    add_test(NAME cli.faulttwind_rejects_short_api_key COMMAND ${CMAKE_COMMAND} -E env
             FT_API_KEY=short $<TARGET_FILE:faulttwind>)
    set_tests_properties(cli.faulttwind_rejects_short_api_key PROPERTIES WILL_FAIL TRUE)
    add_test(NAME cli.faulttwind_rejects_unknown_option COMMAND faulttwind --bogus)
    set_tests_properties(cli.faulttwind_rejects_unknown_option PROPERTIES WILL_FAIL TRUE)
    add_test(NAME e2e.faulttwind_synthetic
             COMMAND "${PROJECT_SOURCE_DIR}/scripts/e2e-faulttwind.sh" $<TARGET_FILE:faulttwind> 18180)
    set_tests_properties(e2e.faulttwind_synthetic PROPERTIES LABELS e2e TIMEOUT 60)
    add_test(NAME integration.faulttwind_metadb
             COMMAND "${PROJECT_SOURCE_DIR}/scripts/e2e-faulttwind.sh" $<TARGET_FILE:faulttwind> 18181
                     --store postgres)
    set_tests_properties(integration.faulttwind_metadb PROPERTIES
                         LABELS integration RESOURCE_LOCK faulttwin_lab TIMEOUT 60
                         SKIP_RETURN_CODE 77)
  endif()

  # ---- Phase 6: ft-faultctl and faulttwin-chaos ----------------------------------------
  add_test(NAME cli.chaos_validate_scenarios
           COMMAND faulttwin-chaos validate "${PROJECT_SOURCE_DIR}/scenarios")
  set_tests_properties(cli.chaos_validate_scenarios PROPERTIES PASS_REGULAR_EXPRESSION
                       "fault kinds covered \\(13/13\\)")
  add_test(NAME cli.chaos_run_needs_lab_settings COMMAND ${CMAKE_COMMAND} -E env
           --unset=FT_CHAOS_MONITOR_NODES $<TARGET_FILE:faulttwin-chaos> run
           "${PROJECT_SOURCE_DIR}/scenarios")
  set_tests_properties(cli.chaos_run_needs_lab_settings PROPERTIES WILL_FAIL TRUE)
  if(TARGET ft-faultctl)
    add_test(NAME cli.faultctl_refuses_without_lab_env COMMAND ${CMAKE_COMMAND} -E env
             --unset=FAULTTWIN_ENV $<TARGET_FILE:ft-faultctl>)
    set_tests_properties(cli.faultctl_refuses_without_lab_env PROPERTIES WILL_FAIL TRUE)
    add_test(NAME cli.faultctl_refuses_remote_listen COMMAND ${CMAKE_COMMAND} -E env
             FAULTTWIN_ENV=lab $<TARGET_FILE:ft-faultctl> --listen 0.0.0.0:58475)
    set_tests_properties(cli.faultctl_refuses_remote_listen PROPERTIES WILL_FAIL TRUE)
    add_test(NAME integration.chaos_e2e
             COMMAND "${PROJECT_SOURCE_DIR}/scripts/e2e-chaos.sh" $<TARGET_FILE:ft-faultctl>
                     $<TARGET_FILE:faulttwin-chaos> 58476)
    set_tests_properties(integration.chaos_e2e PROPERTIES
                         LABELS integration RESOURCE_LOCK faulttwin_lab TIMEOUT 300
                         SKIP_RETURN_CODE 77)
  endif()

  add_test(NAME cli.monitor_help COMMAND faulttwin-monitor --help)
  set_tests_properties(cli.monitor_help PROPERTIES PASS_REGULAR_EXPRESSION "FT_MONITOR_NODES")
  add_test(NAME cli.monitor_requires_password COMMAND ${CMAKE_COMMAND} -E env
           --unset=FT_MONITOR_PASSWORD FT_MONITOR_NODES=a=127.0.0.1:1 $<TARGET_FILE:faulttwin-monitor>)
  set_tests_properties(cli.monitor_requires_password PROPERTIES WILL_FAIL TRUE)
endif()
