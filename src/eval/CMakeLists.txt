# Recovery evaluation on the Phase 6 chaos datasets (ADR-0025): dataset loading and incident
# timelines (time to detect, impact, time to recover, RTO / RPO). No libpq needed.
add_library(faulttwin_eval
  dataset.cpp
  recovery.cpp)
add_library(faulttwin::eval ALIAS faulttwin_eval)
target_include_directories(faulttwin_eval PUBLIC "${PROJECT_SOURCE_DIR}/include")
target_compile_features(faulttwin_eval PUBLIC cxx_std_20)
target_link_libraries(faulttwin_eval PUBLIC faulttwin::chaos faulttwin::detection
                                            faulttwin::core)
faulttwin_set_project_warnings(faulttwin_eval)
