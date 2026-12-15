cmake_minimum_required(VERSION 3.20)

# 可单独配置，也可由 device/CMakeLists.txt 注册；只链接隔离假设备。
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
  project(km3_pmp4010_mock_tests LANGUAGES CXX)
  enable_testing()
  set(CMAKE_CXX_STANDARD 17)
  set(CMAKE_CXX_STANDARD_REQUIRED ON)
  set(CMAKE_CXX_EXTENSIONS OFF)
  set(KM3_SANITIZER "address" CACHE STRING "Sanitizer: address | thread | none")
  set_property(CACHE KM3_SANITIZER PROPERTY STRINGS address thread none)
  add_compile_options(-Wall -Wextra -Wpedantic -Wshadow -Wconversion)
  if(KM3_SANITIZER STREQUAL "address")
    add_compile_options(-g -O0 -fsanitize=address,undefined -fno-omit-frame-pointer)
    add_link_options(-fsanitize=address,undefined)
  elseif(KM3_SANITIZER STREQUAL "thread")
    add_compile_options(-g -O1 -fsanitize=thread -fno-omit-frame-pointer)
    add_link_options(-fsanitize=thread)
  elseif(NOT KM3_SANITIZER STREQUAL "none")
    message(FATAL_ERROR "Unknown KM3_SANITIZER: ${KM3_SANITIZER}")
  endif()
endif()

get_filename_component(PMP4010_REPO_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../../.." ABSOLUTE)
find_package(Threads REQUIRED)
if(NOT TARGET pmp4010_velocity)
  add_subdirectory(../native "${CMAKE_CURRENT_BINARY_DIR}/velocity-native")
endif()

# Isolated mock target. M13 no longer needs any verification override macro.
add_library(km3_pmp4010_mock STATIC
  ../driver/pmp4010_driver.cpp
  ../driver/pmp4010_linear.cpp
  ../driver/pmp4010_registration.cpp
  ${PMP4010_REPO_ROOT}/device/src/hal/mock_devices.cpp
  ${PMP4010_REPO_ROOT}/device/src/hal/modbus_codec.cpp
  ${PMP4010_REPO_ROOT}/device/src/common/device_kind.cpp
  ${PMP4010_REPO_ROOT}/device/src/common/clock.cpp
  ${PMP4010_REPO_ROOT}/common/src/error_code.cpp
)
target_include_directories(km3_pmp4010_mock PUBLIC
  ${PMP4010_REPO_ROOT}/device/include
  ${PMP4010_REPO_ROOT}/common/include
)
target_link_libraries(km3_pmp4010_mock PUBLIC Threads::Threads pmp4010_velocity)

add_executable(test_pmp4010 test_pmp4010.cpp)
target_include_directories(test_pmp4010 PRIVATE ${PMP4010_REPO_ROOT}/device/tests)
target_link_libraries(test_pmp4010 PRIVATE km3_pmp4010_mock)
add_test(NAME pmp4010_mock_contract COMMAND test_pmp4010)

# Independent compilation proves this model builds without verification overrides.
add_test(NAME pmp4010_production_od_guard
  COMMAND ${CMAKE_COMMAND}
    "-DPMP4010_CXX_COMPILER=${CMAKE_CXX_COMPILER}"
    "-DPMP4010_REPO_ROOT=${PMP4010_REPO_ROOT}"
    -P ${CMAKE_CURRENT_SOURCE_DIR}/test_od_guard.cmake
)
set_tests_properties(pmp4010_mock_contract pmp4010_production_od_guard
  PROPERTIES LABELS "pmp4010;mock" TIMEOUT 30)

# A separate binary exercises real protocol/state paths with a fixed-memory fake.
add_executable(test_pmp4010_verified
  test_pmp4010_verified.cpp
  ../driver/pmp4010_driver.cpp
  ${PMP4010_REPO_ROOT}/device/src/common/clock.cpp
)
target_include_directories(test_pmp4010_verified PRIVATE
  ${PMP4010_REPO_ROOT}/device/include
  ${PMP4010_REPO_ROOT}/common/include
  ${PMP4010_REPO_ROOT}/device/tests
)
target_link_libraries(test_pmp4010_verified PRIVATE Threads::Threads pmp4010_velocity)
add_test(NAME pmp4010_verified_fixture COMMAND test_pmp4010_verified)
set_tests_properties(pmp4010_verified_fixture PROPERTIES LABELS "pmp4010;mock" TIMEOUT 30)

# Fail CI when either language wire metadata/golden fixture or OD access metadata drifts.
find_package(Python3 REQUIRED COMPONENTS Interpreter)
add_custom_command(OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/velocity_vectors_generated.hpp"
  COMMAND ${Python3_EXECUTABLE} "${CMAKE_CURRENT_SOURCE_DIR}/gen_velocity_vectors.py"
    "${CMAKE_CURRENT_SOURCE_DIR}/velocity_vectors.json"
    "${CMAKE_CURRENT_BINARY_DIR}/velocity_vectors_generated.hpp"
  DEPENDS velocity_vectors.json gen_velocity_vectors.py)
add_executable(test_pmp4010_velocity test_pmp4010_velocity.cpp
  "${CMAKE_CURRENT_BINARY_DIR}/velocity_vectors_generated.hpp")
target_include_directories(test_pmp4010_velocity PRIVATE
  "${CMAKE_CURRENT_BINARY_DIR}" "${PMP4010_REPO_ROOT}/device/tests")
target_link_libraries(test_pmp4010_velocity PRIVATE pmp4010_velocity)
add_test(NAME pmp4010_velocity_shared_vectors COMMAND test_pmp4010_velocity)
add_test(NAME pmp4010_protocol_generated_check
  COMMAND ${Python3_EXECUTABLE} ${PMP4010_REPO_ROOT}/tools/hwdriver/gen-canopen.py --check)
add_test(NAME pmp4010_access_generated_check
  COMMAND ${Python3_EXECUTABLE} ${PMP4010_REPO_ROOT}/tools/hwdriver/gen-pmp4010-access.py --check)
set_tests_properties(pmp4010_protocol_generated_check pmp4010_access_generated_check
  PROPERTIES LABELS "pmp4010;mock" TIMEOUT 30)

add_executable(test_pmp4010_linear test_pmp4010_linear.cpp)
target_include_directories(test_pmp4010_linear PRIVATE ${PMP4010_REPO_ROOT}/device/tests)
target_link_libraries(test_pmp4010_linear PRIVATE km3_pmp4010_mock)
add_test(NAME pmp4010_linear_session COMMAND test_pmp4010_linear)
set_tests_properties(pmp4010_linear_session PROPERTIES LABELS "pmp4010;mock" TIMEOUT 30)
