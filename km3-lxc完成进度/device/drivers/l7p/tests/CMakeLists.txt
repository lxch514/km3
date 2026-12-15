# L7P 离线测试构建：可单独 cmake -S 本目录，也可作为整机子目录被引入。
cmake_minimum_required(VERSION 3.20)
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
  project(km3_l7p_offline LANGUAGES CXX)
  enable_testing()
  set(CMAKE_CXX_STANDARD 17)
  set(CMAKE_CXX_STANDARD_REQUIRED ON)
  set(KM3_SANITIZER "none" CACHE STRING "none/address/thread")
  add_compile_options(-Wall -Wextra -Wpedantic -Wconversion -Wshadow)
  if(KM3_SANITIZER STREQUAL "address")
    add_compile_options(-g -O0 -fsanitize=address,undefined -fno-omit-frame-pointer)
    add_link_options(-fsanitize=address,undefined)
  elseif(KM3_SANITIZER STREQUAL "thread")
    add_compile_options(-g -O1 -fsanitize=thread -fno-omit-frame-pointer)
    add_link_options(-fsanitize=thread)
  elseif(NOT KM3_SANITIZER STREQUAL "none")
    message(FATAL_ERROR "Unknown sanitizer")
  endif()
endif()
get_filename_component(L7P_REPO_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../../.." ABSOLUTE)
find_package(Threads REQUIRED)
add_library(km3_l7p_offline_test_support STATIC
  ../driver/l7p_driver.cpp
  ../driver/l7p_config.cpp
  ${L7P_REPO_ROOT}/device/src/hal/serial_rs485_device.cpp
  ${L7P_REPO_ROOT}/device/src/hal/modbus_codec.cpp
  ${L7P_REPO_ROOT}/device/src/common/clock.cpp
  ${L7P_REPO_ROOT}/device/src/common/device_kind.cpp
  ${L7P_REPO_ROOT}/common/src/error_code.cpp)
target_include_directories(km3_l7p_offline_test_support PUBLIC
  ${L7P_REPO_ROOT}/device/include ${L7P_REPO_ROOT}/common/include
  ${L7P_REPO_ROOT}/device/tests ${CMAKE_CURRENT_SOURCE_DIR}/../driver
  ${CMAKE_CURRENT_SOURCE_DIR}/../tools)
target_link_libraries(km3_l7p_offline_test_support PUBLIC Threads::Threads)
add_executable(test_l7p test_l7p.cpp)
target_link_libraries(test_l7p PRIVATE km3_l7p_offline_test_support)
# 整机形态联调：需要 DriverHost。它由上一级 device/CMakeLists.txt 在更后面创建，
# 所以不能在这里用 if(TARGET ...) 判断（配置到本行时目标还不存在），改为看是否独立构建。
if(NOT CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
  target_link_libraries(test_l7p PRIVATE km3_driver_host)
  target_compile_definitions(test_l7p PRIVATE KM3_L7P_HOST_TEST=1)
endif()
add_test(NAME l7p_offline_pty_contract COMMAND test_l7p)
set_tests_properties(l7p_offline_pty_contract PROPERTIES TIMEOUT 30 LABELS "l7p;offline;pty")
# 台架门禁回归：同样的 PTY 夹具，验证只读路径零写帧。
add_executable(test_l7p_bench test_l7p_bench.cpp ../tools/bench_l7p_session.cpp)
target_link_libraries(test_l7p_bench PRIVATE km3_l7p_offline_test_support)
target_compile_definitions(test_l7p_bench PRIVATE
  KM3_L7P_EXAMPLE_PATH="${CMAKE_CURRENT_SOURCE_DIR}/../driver/l7p.conf.example")
add_test(NAME l7p_bench_read_only_guard COMMAND test_l7p_bench)
set_tests_properties(l7p_bench_read_only_guard PROPERTIES TIMEOUT 30 LABELS "l7p;bench;pty")
if(EXISTS "${L7P_REPO_ROOT}/device/tests/test_port_modbus.cpp" AND NOT TARGET test_port_modbus)
  add_executable(test_port_modbus ${L7P_REPO_ROOT}/device/tests/test_port_modbus.cpp)
  target_link_libraries(test_port_modbus PRIVATE km3_l7p_offline_test_support)
  add_test(NAME port_modbus_pty_contract COMMAND test_port_modbus)
  set_tests_properties(port_modbus_pty_contract PROPERTIES TIMEOUT 30 LABELS "modbus;offline;pty")
endif()
# 台架在这里只编译不注册为测试：它要真实端点，离线夹具不覆盖。
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/../tools/bench_l7p.cpp" AND NOT TARGET bench_l7p)
  add_executable(bench_l7p ../tools/bench_l7p.cpp ../tools/bench_l7p_session.cpp
                 ../tools/bench_serial_port.cpp)
  target_link_libraries(bench_l7p PRIVATE km3_l7p_offline_test_support)
endif()
