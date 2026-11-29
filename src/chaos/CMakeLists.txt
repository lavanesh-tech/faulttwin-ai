# Chaos experiments and dataset generation (Phase 6, ADR-0024): scenario files, the load
# generator, ground-truth labelling, recovery and integrity checks, the fault-controller
# client and the experiment runner. Database access goes through collectors::SqlSession, so
# the library builds and is unit-tested without libpq.
add_library(faulttwin_chaos
  scenario.cpp
  loadgen.cpp
  analysis.cpp
  fault_client.cpp
  experiment.cpp
  catalog.cpp)
add_library(faulttwin::chaos ALIAS faulttwin_chaos)
target_include_directories(faulttwin_chaos PUBLIC "${PROJECT_SOURCE_DIR}/include")
target_compile_features(faulttwin_chaos PUBLIC cxx_std_20)
target_link_libraries(faulttwin_chaos
  PUBLIC faulttwin::faults faulttwin::collectors faulttwin::features faulttwin::detection
         faulttwin::core)
faulttwin_set_project_warnings(faulttwin_chaos)
target_compile_options(faulttwin_chaos PRIVATE -ffp-contract=off)
