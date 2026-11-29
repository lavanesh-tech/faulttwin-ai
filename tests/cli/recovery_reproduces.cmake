# Runs faulttwin-recovery on the committed Phase 6 datasets and fails unless every output
# file is byte-identical to the committed Phase 9 results.
file(REMOVE_RECURSE "${OUT}")
execute_process(COMMAND "${TOOL}" "${DATASETS}" "${OUT}" OUTPUT_QUIET RESULT_VARIABLE rc)
if(NOT rc EQUAL 0)
  message(FATAL_ERROR "faulttwin-recovery exited with ${rc}")
endif()
foreach(name runs.csv by-fault.csv by-category.csv summary.json summary.md)
  file(SHA256 "${OUT}/${name}" got)
  file(SHA256 "${EXPECTED}/${name}" want)
  if(NOT got STREQUAL want)
    message(FATAL_ERROR "${name} differs from results/phase-09/recovery/${name}")
  endif()
endforeach()
