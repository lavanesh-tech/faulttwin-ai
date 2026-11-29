# ft-faultctl (Phase 6, ADR-0023): the privileged lab fault controller. Options live in a
# library for unit tests; the executable needs Drogon (it reuses faulttwind's adapter).
add_library(faulttwin_faultctl_lib faultctl_options.cpp)
target_include_directories(faulttwin_faultctl_lib PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(faulttwin_faultctl_lib PUBLIC faulttwin::faults faulttwin::core)
faulttwin_set_project_warnings(faulttwin_faultctl_lib)

if(FAULTTWIN_HAVE_DROGON)
  add_executable(ft-faultctl main.cpp "${PROJECT_SOURCE_DIR}/src/server/drogon_adapter.cpp")
  target_include_directories(ft-faultctl PRIVATE "${PROJECT_SOURCE_DIR}/src/server")
  target_link_libraries(ft-faultctl PRIVATE faulttwin_faultctl_lib faulttwin::faults_service drogon)
  faulttwin_set_project_warnings(ft-faultctl)
endif()
