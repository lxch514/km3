cmake_minimum_required(VERSION 3.20)
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
  project(km3_lift_bench LANGUAGES CXX)
  enable_testing()
endif()
get_filename_component(KM3_DEVICE_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
get_filename_component(KM3_ROOT "${KM3_DEVICE_ROOT}/.." ABSOLUTE)
find_package(Threads REQUIRED)
set(BENCH_SOURCES lift_bench.cpp isolated_can.cpp discovery.cpp
  ${KM3_DEVICE_ROOT}/src/lift/helper_legacy.cpp)
if(TARGET km3_lys AND TARGET km3_drv_pmp4010 AND TARGET km3_drv_p65max_s)
  set(BENCH_PARENT_BUILD TRUE)
else()
  list(APPEND BENCH_SOURCES
  ${KM3_DEVICE_ROOT}/src/hal/lys_can_device.cpp
  ${KM3_DEVICE_ROOT}/src/hal/lys_usb_identity.cpp
  ${KM3_DEVICE_ROOT}/src/common/clock.cpp
  ${KM3_DEVICE_ROOT}/drivers/pmp4010/driver/pmp4010_driver.cpp
  ${KM3_DEVICE_ROOT}/drivers/pmp4010/driver/pmp4010_linear.cpp
  ${KM3_DEVICE_ROOT}/drivers/pmp4010/driver/pmp4010_velocity.cpp
  ${KM3_DEVICE_ROOT}/drivers/p65max_s/driver/p65max_s_driver.cpp
  ${KM3_DEVICE_ROOT}/drivers/p65max_s/driver/p65max_s_protocol.cpp)
endif()
if(NOT TARGET km3_lift_bus)
  add_subdirectory("${KM3_DEVICE_ROOT}/src/lift" "${CMAKE_CURRENT_BINARY_DIR}/lift_bus")
endif()
add_library(km3_lift_bench SHARED ${BENCH_SOURCES})
target_compile_features(km3_lift_bench PUBLIC cxx_std_17)
target_include_directories(km3_lift_bench PUBLIC
  ${CMAKE_CURRENT_SOURCE_DIR} ${KM3_DEVICE_ROOT}/include ${KM3_ROOT}/common/include
  ${KM3_DEVICE_ROOT}/drivers/pmp4010/driver ${KM3_DEVICE_ROOT}/drivers/p65max_s/driver
  ${KM3_DEVICE_ROOT}/vendor/lys-sdk/include)
target_link_libraries(km3_lift_bench PRIVATE Threads::Threads km3_lift_bus km3_lift_ipc km3_lift_helper_backend)
if(BENCH_PARENT_BUILD)
  target_link_libraries(km3_lift_bench PRIVATE km3_lys km3_drv_pmp4010 km3_drv_p65max_s)
endif()
target_compile_options(km3_lift_bench PRIVATE -Wall -Wextra -Wpedantic)
set_target_properties(km3_lift_bench PROPERTIES VERSION 2.0.0 SOVERSION 2)
if(NOT BENCH_PARENT_BUILD AND CMAKE_SYSTEM_PROCESSOR MATCHES "^(aarch64|arm64)$")
  target_compile_definitions(km3_lift_bench PRIVATE KM3_WITH_LYS_SDK=1)
  # Use only a versioned target shared library; never vendor's non-PIC .a.
  set(KM3_LYS_SYSTEM_LIBUSB "" CACHE FILEPATH "Target libusb-1.0.so.0 override")
  if(NOT KM3_LYS_SYSTEM_LIBUSB)
    set(_km3_usb_triplet "${CMAKE_LIBRARY_ARCHITECTURE}")
    if(NOT _km3_usb_triplet)
      execute_process(COMMAND "${CMAKE_CXX_COMPILER}" -dumpmachine
        OUTPUT_VARIABLE _km3_usb_triplet OUTPUT_STRIP_TRAILING_WHITESPACE
        RESULT_VARIABLE _km3_usb_triplet_result)
      if(NOT _km3_usb_triplet_result EQUAL 0)
        message(FATAL_ERROR "Cannot determine target compiler triplet for libusb")
      endif()
    endif()
    if(NOT _km3_usb_triplet MATCHES "^aarch64[-_]")
      message(FATAL_ERROR "Unexpected ARM library triplet: ${_km3_usb_triplet}")
    endif()
    find_file(_km3_system_libusb NAMES libusb-1.0.so.0
      PATHS "/usr/lib/${_km3_usb_triplet}" "/lib/${_km3_usb_triplet}"
      NO_CMAKE_FIND_ROOT_PATH NO_DEFAULT_PATH)
    set(KM3_LYS_SYSTEM_LIBUSB "${_km3_system_libusb}" CACHE FILEPATH
      "Target libusb-1.0.so.0 override" FORCE)
  endif()
  if(NOT EXISTS "${KM3_LYS_SYSTEM_LIBUSB}" OR
     NOT KM3_LYS_SYSTEM_LIBUSB MATCHES "\\.so\\.0$")
    message(FATAL_ERROR "KM3_LYS_SYSTEM_LIBUSB must point to target libusb-1.0.so.0")
  endif()
  target_link_libraries(km3_lift_bench PRIVATE
    ${KM3_DEVICE_ROOT}/vendor/lys-sdk/lib/liblyscan.so "${KM3_LYS_SYSTEM_LIBUSB}" ${CMAKE_DL_LIBS})
endif()
add_executable(km3-lift-can-helper can_helper.cpp)
target_link_libraries(km3-lift-can-helper PRIVATE km3_lift_bench)
set_target_properties(km3-lift-can-helper PROPERTIES BUILD_RPATH "$ORIGIN" INSTALL_RPATH "$ORIGIN")
set(KM3_BENCH_SANITIZER "none" CACHE STRING "none, address or thread")
if(KM3_BENCH_SANITIZER STREQUAL "address")
  set(BENCH_SAN_FLAGS -fsanitize=address,undefined -fno-omit-frame-pointer)
elseif(KM3_BENCH_SANITIZER STREQUAL "thread")
  set(BENCH_SAN_FLAGS -fsanitize=thread -fno-omit-frame-pointer)
  set(KM3_BENCH_TSAN_RUNTIME_DIR "" CACHE PATH
    "Optional directory containing a libtsan.so with pthread_cond_clockwait interception")
  if(KM3_BENCH_TSAN_RUNTIME_DIR)
    set(_bench_tsan_runtime "${KM3_BENCH_TSAN_RUNTIME_DIR}/libtsan.so")
    if(NOT EXISTS "${_bench_tsan_runtime}")
      message(FATAL_ERROR
        "KM3_BENCH_TSAN_RUNTIME_DIR must contain libtsan.so: ${_bench_tsan_runtime}")
    endif()
    # GCC 11's runtime misses this wait's mutex release/reacquire, producing
    # false double-lock/race reports for libstdc++ steady-clock timed waits.
    # Select a complete newer runtime rather than suppressing those reports or
    # changing the production clock/locking semantics. PUBLIC keeps every
    # linked executable/helper on the same selected runtime as the DSO.
    execute_process(COMMAND "${CMAKE_NM}" -D --defined-only "${_bench_tsan_runtime}"
      OUTPUT_VARIABLE _bench_tsan_symbols ERROR_VARIABLE _bench_tsan_symbol_error
      RESULT_VARIABLE _bench_tsan_symbol_result)
    if(NOT _bench_tsan_symbol_result EQUAL 0 OR
       NOT _bench_tsan_symbols MATCHES "__interceptor_pthread_cond_clockwait")
      message(FATAL_ERROR
        "Selected libtsan.so lacks pthread_cond_clockwait interception or cannot be inspected; "
        "choose a complete supported TSan runtime: ${_bench_tsan_runtime}. "
        "${_bench_tsan_symbol_error}")
    endif()
    target_link_directories(km3_lift_bench BEFORE PUBLIC "${KM3_BENCH_TSAN_RUNTIME_DIR}")
    # CMake can omit a directory recorded as implicit during an earlier compiler
    # check. Keep the explicit selection effective when reusing such a cache.
    target_link_options(km3_lift_bench BEFORE PUBLIC "-L${KM3_BENCH_TSAN_RUNTIME_DIR}")
    message(STATUS "Lift bench TSan runtime directory: ${KM3_BENCH_TSAN_RUNTIME_DIR}")
  else()
    message(STATUS
      "Lift bench uses the compiler's default TSan runtime; for libstdc++ clockwait, "
      "ensure it intercepts pthread_cond_clockwait or set KM3_BENCH_TSAN_RUNTIME_DIR")
  endif()
elseif(NOT KM3_BENCH_SANITIZER STREQUAL "none")
  message(FATAL_ERROR "Unknown KM3_BENCH_SANITIZER")
endif()
if(BENCH_SAN_FLAGS)
  foreach(_target km3_lift_bus km3_lift_ipc km3_lift_protocol km3_lift_helper_backend)
    target_compile_options(${_target} PRIVATE ${BENCH_SAN_FLAGS})
  endforeach()
  target_compile_options(km3_lift_bench PUBLIC ${BENCH_SAN_FLAGS})
  target_link_options(km3_lift_bench PUBLIC ${BENCH_SAN_FLAGS})
endif()
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_bench.cpp")
  add_executable(test_lift_bench tests/test_bench.cpp)
  target_link_libraries(test_lift_bench PRIVATE km3_lift_bench Threads::Threads)
  add_test(NAME lift_bench_concurrency COMMAND test_lift_bench $<TARGET_FILE:km3-lift-can-helper>)
  if(NOT CMAKE_CROSSCOMPILING AND CMAKE_SYSTEM_NAME STREQUAL "Linux")
    find_package(Python3 COMPONENTS Interpreter REQUIRED)
    add_test(NAME lift_bench_helper_signals
      COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_helper_signals.py"
              --test $<TARGET_FILE:test_lift_bench> --helper $<TARGET_FILE:km3-lift-can-helper>)
    set_tests_properties(lift_bench_helper_signals PROPERTIES TIMEOUT 45)
  endif()
endif()
add_executable(test_lift_helper_ipc tests/test_helper_ipc.cpp)
target_link_libraries(test_lift_helper_ipc PRIVATE km3_lift_bench Threads::Threads)
add_test(NAME lift_bench_helper_ipc COMMAND test_lift_helper_ipc
  $<TARGET_FILE:km3-lift-can-helper> "${CMAKE_CURRENT_BINARY_DIR}/helper-ipc-evidence")
set_tests_properties(lift_bench_helper_ipc PROPERTIES TIMEOUT 30)
add_executable(test_lift_discovery tests/test_discovery.cpp)
target_link_libraries(test_lift_discovery PRIVATE km3_lift_bench Threads::Threads)
add_test(NAME lift_bench_discovery COMMAND test_lift_discovery $<TARGET_FILE:km3-lift-can-helper>)
include(multi_targets.cmake)
# The unified Python frontend keeps separate AB/USB and TS/SocketCAN owners.
# Build both DSOs in one tree without coupling their load-time dependencies.
if(NOT TARGET km3_ts5009_bench)
  add_subdirectory("${KM3_DEVICE_ROOT}/tools/ts5009_bench"
                   "${CMAKE_CURRENT_BINARY_DIR}/ts5009_bench")
  set_target_properties(km3_ts5009_bench PROPERTIES
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}")
  # TS is a child here, so its standalone-only sanitizer block does not run.
  # The device-root build already applies KM3_SANITIZER globally; the lift
  # standalone build must explicitly propagate its own sanitizer to both the
  # PIC DSO and the separately compiled native test sources.
  if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR AND BENCH_SAN_FLAGS)
    foreach(_ts_target km3_ts5009_bench test_ts5009_bench)
      if(TARGET ${_ts_target})
        target_compile_options(${_ts_target} PRIVATE ${BENCH_SAN_FLAGS})
        target_link_options(${_ts_target} PRIVATE ${BENCH_SAN_FLAGS})
        if(KM3_BENCH_TSAN_RUNTIME_DIR AND KM3_BENCH_SANITIZER STREQUAL "thread")
          target_link_directories(${_ts_target} BEFORE PRIVATE "${KM3_BENCH_TSAN_RUNTIME_DIR}")
          target_link_options(${_ts_target} BEFORE PRIVATE "-L${KM3_BENCH_TSAN_RUNTIME_DIR}")
        endif()
      endif()
    endforeach()
  endif()
endif()
install(TARGETS km3_lift_bench km3-lift-can-helper LIBRARY DESTINATION . RUNTIME DESTINATION .)
