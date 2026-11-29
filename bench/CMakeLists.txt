# Benchmarks. Only meaningful in Release builds (the `release` preset enables
# them); sanitizer and Debug numbers must never be reported (ADR-0011).
if(NOT CMAKE_BUILD_TYPE STREQUAL "Release")
  message(WARNING "FAULTTWIN_BUILD_BENCHMARKS is ON in a ${CMAKE_BUILD_TYPE} build; "
                  "results from this build are not valid measurements.")
endif()

add_executable(faulttwin_bench ingest_bench.cpp)
target_link_libraries(faulttwin_bench PRIVATE faulttwin::ingest benchmark::benchmark)
faulttwin_set_project_warnings(faulttwin_bench)

# Phase 4: features and detection.
add_executable(faulttwin_detection_bench detection_bench.cpp)
target_link_libraries(faulttwin_detection_bench PRIVATE faulttwin::detection benchmark::benchmark)
faulttwin_set_project_warnings(faulttwin_detection_bench)

# Phase 11: the HTTP API in process (no sockets), and a closed-loop load generator for a
# running faulttwind (scripts/run-final-benchmarks.sh starts one).
add_executable(faulttwin_api_bench api_bench.cpp)
target_link_libraries(faulttwin_api_bench PRIVATE faulttwin::api benchmark::benchmark)
faulttwin_set_project_warnings(faulttwin_api_bench)

find_package(Threads REQUIRED)
add_executable(faulttwin_http_load http_load.cpp)
target_link_libraries(faulttwin_http_load PRIVATE faulttwin::faults Threads::Threads)
faulttwin_set_project_warnings(faulttwin_http_load)

# Smoke test: the benchmark binary starts, runs the cheapest benchmark once and
# exits 0. It checks that the binary works, not how fast anything is.
if(FAULTTWIN_BUILD_TESTS)
  add_test(NAME bench.smoke
           COMMAND faulttwin_bench --benchmark_filter=BM_BoundedQueuePushPop
                   --benchmark_min_time=1x --benchmark_repetitions=1)
  add_test(NAME bench.detection_smoke
           COMMAND faulttwin_detection_bench --benchmark_filter=BM_RuleEngineEvaluate
                   --benchmark_min_time=1x --benchmark_repetitions=1)
  add_test(NAME bench.api_smoke
           COMMAND faulttwin_api_bench --benchmark_filter=BM_Api
                   --benchmark_min_time=1x --benchmark_repetitions=1)
  add_test(NAME bench.http_load_usage COMMAND faulttwin_http_load --endpoint 10.0.0.1:80)
  set_tests_properties(bench.http_load_usage PROPERTIES WILL_FAIL TRUE)
endif()
