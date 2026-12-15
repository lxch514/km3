if(NOT PMP4010_CXX_COMPILER OR NOT PMP4010_REPO_ROOT)
  message(FATAL_ERROR "Compiler and repository root are required")
endif()
# The user-approved pmp4010 exception compiles without verification overrides.
# Template negative compilation is tested independently by the generator policy test.
execute_process(COMMAND "${PMP4010_CXX_COMPILER}" -std=c++17 -fsyntax-only
  "-I${PMP4010_REPO_ROOT}/device/include" "-I${PMP4010_REPO_ROOT}/common/include"
  "${PMP4010_REPO_ROOT}/device/drivers/pmp4010/driver/pmp4010_driver.cpp"
  RESULT_VARIABLE result ERROR_VARIABLE error TIMEOUT 20)
if(NOT "${result}" STREQUAL "0")
  message(FATAL_ERROR "pmp4010 production compile failed: ${result}\n${error}")
endif()
message(STATUS "pmp4010 production driver compiles without OD overrides")
