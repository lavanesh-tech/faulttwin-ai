# Fault injection (Phase 6, ADR-0023): the fault model, the lab allow-list, the environment
# guards, the audit trail, the controller and its Docker/Toxiproxy backend. No libpq and no
# HTTP framework here; the docker CLI is run through ProcessRunner (no shell) and the
# Toxiproxy admin API through a loopback-only HTTP client, so every path is unit-tested
# with fakes.
add_library(faulttwin_faults
  process.cpp
  http_client.cpp
  fault.cpp
  lab_config.cpp
  guards.cpp
  backend.cpp
  controller.cpp)
add_library(faulttwin::faults ALIAS faulttwin_faults)
target_include_directories(faulttwin_faults PUBLIC "${PROJECT_SOURCE_DIR}/include")
target_compile_features(faulttwin_faults PUBLIC cxx_std_20)
target_link_libraries(faulttwin_faults PUBLIC faulttwin::core faulttwin::telemetry)
faulttwin_set_project_warnings(faulttwin_faults)

# ft-faultctl's REST routes as plain C++ (like faulttwind's ApiService); the Drogon adapter
# lives in src/faultctl.
add_library(faulttwin_faults_service controller_service.cpp)
add_library(faulttwin::faults_service ALIAS faulttwin_faults_service)
target_link_libraries(faulttwin_faults_service PUBLIC faulttwin::faults faulttwin::api)
faulttwin_set_project_warnings(faulttwin_faults_service)
