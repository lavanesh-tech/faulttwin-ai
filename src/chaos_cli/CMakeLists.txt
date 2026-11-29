# faulttwin-chaos (Phase 6, ADR-0024): runs scenarios against the lab and writes datasets.
# The options library builds everywhere (unit tests); the executable needs libpq.
add_library(faulttwin_chaos_cli_lib chaos_options.cpp)
target_include_directories(faulttwin_chaos_cli_lib PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(faulttwin_chaos_cli_lib PUBLIC faulttwin::faults faulttwin::collectors
                                                     faulttwin::core)
faulttwin_set_project_warnings(faulttwin_chaos_cli_lib)

if(FAULTTWIN_HAVE_LIBPQ)
  add_executable(faulttwin-chaos main.cpp)
  target_link_libraries(faulttwin-chaos PRIVATE faulttwin_chaos_cli_lib faulttwin::chaos
                                                faulttwin::collectors_pg)
  faulttwin_set_project_warnings(faulttwin-chaos)
endif()
