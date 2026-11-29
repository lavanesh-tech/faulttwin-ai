# faulttwin-recovery: incident timelines and recovery metrics from the Phase 6 datasets.
add_executable(faulttwin-recovery main.cpp)
target_link_libraries(faulttwin-recovery PRIVATE faulttwin::eval)
faulttwin_set_project_warnings(faulttwin-recovery)
