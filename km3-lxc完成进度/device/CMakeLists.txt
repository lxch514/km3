cmake_minimum_required(VERSION 3.20)
project(km3_device VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Debug CACHE STRING "" FORCE)
endif()

add_compile_options(-Wall -Wextra -Wpedantic -Wshadow -Wconversion)

# ASan+UBSan 与 TSan 互斥，必须二选一（同时开启会导致 cc1plus 报 incompatible）。
# 开发规范 §3.3 要求 CI 两遍都跑，所以这里做成可切换选项而非写死。
set(KM3_SANITIZER "address" CACHE STRING "Sanitizer: address | thread | none")
set_property(CACHE KM3_SANITIZER PROPERTY STRINGS address thread none)

if(KM3_SANITIZER STREQUAL "address")
  add_compile_options(-g -O0 -fsanitize=address,undefined -fno-omit-frame-pointer)
  add_link_options(-fsanitize=address,undefined)
elseif(KM3_SANITIZER STREQUAL "thread")
  add_compile_options(-g -O1 -fsanitize=thread -fno-omit-frame-pointer)
  add_link_options(-fsanitize=thread)
else()
  if(CMAKE_BUILD_TYPE STREQUAL "Debug")
    add_compile_options(-g -O0)
  else()
    add_compile_options(-O2)
  endif()
endif()

option(KM3_BUILD_TESTS "Build unit tests" ON)
option(KM3_ENABLE_PROTO "Generate protobuf code (needs protobuf)" ON)

# ---- 可选依赖：一律 QUIET，缺失时跳过对应目标，而不是配置失败 ----
include(${CMAKE_CURRENT_SOURCE_DIR}/../common/cmake/Km3Dependencies.cmake)
if(KM3_ENABLE_PROTO)
  km3_find_protobuf()
endif()
find_package(spdlog QUIET)
find_package(fmt QUIET)
find_package(nlohmann_json QUIET)
if(NOT nlohmann_json_FOUND)
  # 交叉编译下的常见情形：头文件在，但 CMake 包不在。
  # nlohmann-json3-dev 把 .hpp 放在 /usr/include，而这套工具链设了
  # CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY（根 = /usr/aarch64-linux-gnu），
  # 于是 find_path 看不见它——而交叉 g++ 的搜索列表末尾含 /usr/include，
  # 实际能编译。CMake 的路径推断与编译器的事实不一致时，以编译器为准：
  # 直接编译一个 #include 探针，问编译器而不是问文件系统。
  include(CheckIncludeFileCXX)
  check_include_file_cxx("nlohmann/json.hpp" KM3_NLOHMANN_JSON_FROM_COMPILER)
  if(KM3_NLOHMANN_JSON_FROM_COMPILER)
    # 头文件在编译器默认搜索路径内，无需再传 include 目录。
    add_library(km3_nlohmann_json INTERFACE)
    add_library(nlohmann_json::nlohmann_json ALIAS km3_nlohmann_json)
    set(nlohmann_json_FOUND TRUE)
    set(KM3_NLOHMANN_JSON_HEADER_ONLY TRUE)
  endif()
endif()
km3_pkg_dependency(ZeroMQ::ZeroMQ ZeroMQ libzmq)
km3_require_compiler_header("zmq.h" KM3_COMPILER_HAS_ZMQ)
find_package(SQLite3 QUIET)
if(CMAKE_CROSSCOMPILING)
  km3_pkg_dependency(OpenSSL::Crypto KM3_CRYPTO libcrypto)
  km3_pkg_dependency(OpenSSL::SSL KM3_SSL libssl)
  km3_require_compiler_header("openssl/evp.h" KM3_COMPILER_HAS_OPENSSL)
  set(OpenSSL_FOUND TRUE)
else()
  find_package(OpenSSL REQUIRED)
endif()
find_package(Threads REQUIRED)

# ---- 共享层（协议 / 错误码）----
if(KM3_BUILD_TESTS)
  enable_testing()
endif()
add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../common ${CMAKE_CURRENT_BINARY_DIR}/common)

# Header-only contract; never pulls the security/network libraries into RT.
add_library(km3_driver_api INTERFACE)
target_include_directories(km3_driver_api INTERFACE
  ${CMAKE_CURRENT_SOURCE_DIR}/include ${CMAKE_CURRENT_SOURCE_DIR}/../common/include)

# ---- 设备端核心：实时原语与运行时类型，无第三方依赖，随时可构建 ----
add_library(km3_core
  src/common/rt_types.cpp
  src/common/clock.cpp
  src/common/deadline.cpp
  src/common/rt_util.cpp
)
target_include_directories(km3_core PUBLIC include)
target_link_libraries(km3_core PUBLIC km3_common Threads::Threads)
set_target_properties(km3_core km3_common PROPERTIES POSITION_INDEPENDENT_CODE ON)

# LYS is an inactive transport library; production factories do not auto-open it.
add_library(km3_lys src/hal/lys_can_device.cpp src/hal/lys_usb_identity.cpp)
target_include_directories(km3_lys PUBLIC include vendor/lys-sdk/include)
target_link_libraries(km3_lys PUBLIC km3_core Threads::Threads)
set_target_properties(km3_lys PROPERTIES POSITION_INDEPENDENT_CODE ON)
if(CMAKE_SYSTEM_PROCESSOR MATCHES "^(aarch64|arm64)$")
  target_compile_definitions(km3_lys PRIVATE KM3_WITH_LYS_SDK=1)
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
  add_library(km3_lys_vendor SHARED IMPORTED GLOBAL)
  set_target_properties(km3_lys_vendor PROPERTIES
    IMPORTED_LOCATION "${CMAKE_CURRENT_SOURCE_DIR}/vendor/lys-sdk/lib/liblyscan.so"
    IMPORTED_NO_SONAME TRUE)
  target_link_libraries(km3_lys PUBLIC
    km3_lys_vendor
    "${KM3_LYS_SYSTEM_LIBUSB}" ${CMAKE_DL_LIBS})
endif()

# ---- 协议代码生成（可选）----
if(KM3_ENABLE_PROTO AND Protobuf_FOUND)
  set(PROTO_GEN_DIR ${CMAKE_CURRENT_BINARY_DIR}/proto-gen)
  add_custom_command(
    OUTPUT ${PROTO_GEN_DIR}/km3.pb.cc ${PROTO_GEN_DIR}/km3.pb.h
    COMMAND ${CMAKE_COMMAND} -E make_directory ${PROTO_GEN_DIR}
    COMMAND protobuf::protoc
            --cpp_out=${PROTO_GEN_DIR}
            --proto_path=${CMAKE_CURRENT_SOURCE_DIR}/proto
            ${CMAKE_CURRENT_SOURCE_DIR}/proto/km3.proto
    DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/proto/km3.proto
    COMMENT "Generating protobuf sources from km3.proto"
  )
  add_library(km3_proto ${PROTO_GEN_DIR}/km3.pb.cc)
  target_include_directories(km3_proto PUBLIC ${PROTO_GEN_DIR})
  target_link_libraries(km3_proto PUBLIC protobuf::libprotobuf)
else()
  message(STATUS "km3: protobuf not found or disabled -> skipping km3_proto "
                 "(install libprotobuf-dev protobuf-compiler)")
endif()

# ---- 配置：加载 + 校验 → RtParams 快照 ----
#
# 单独成库而不是并入 km3_core：km3_core 刻意保持零第三方依赖，
# 这样在一台尚未装全依赖的机器上，实时原语与帧编解码仍可构建与测试。
add_library(km3_config src/common/config.cpp)
target_link_libraries(km3_config PUBLIC km3_core)

# config.cpp 无条件 include <nlohmann/json.hpp>，因此这里的判据是**头文件是否可见**。
# 早期用 KM3_HAVE_JSON 宏做条件编译，但没有任何源码引用它，
# 且 config.cpp 的 include 本就不受它控制——留着只会误导。
if(nlohmann_json_FOUND)
  target_link_libraries(km3_config PUBLIC nlohmann_json::nlohmann_json)
else()
  # 走到这里说明连头文件都没有，km3_config 会编译失败（这正是期望行为：
  # 配置解析缺失时必须显式失败，而不是悄悄退化成一个不读配置的控制进程）。
  message(STATUS "km3: nlohmann/json.hpp not found -> km3_config will not compile"
                 " (install nlohmann-json3-dev)")
endif()

# ---- 硬件抽象层：接口与模拟设备（不依赖硬件，主机可测）----
# 模拟设备是设计的一部分而非权宜：实测中 CAN、RS485、USB-CAN 模块均未接入，
# 没有它们，总线层与上层控制逻辑在硬件到位前完全无法测试。
add_library(km3_hal
  src/hal/mock_devices.cpp
  src/hal/serial_rs485_device.cpp
  src/hal/modbus_codec.cpp
  src/hal/socketcan_device.cpp
  src/common/device_kind.cpp
)
target_link_libraries(km3_hal PUBLIC km3_core)
set_target_properties(km3_hal PROPERTIES POSITION_INDEPENDENT_CODE ON)

# ---- 非实时 CANopen 标准层：有界事务，协议定义与 Python 同源生成 ----
add_library(km3_canopen src/canopen/sync.cpp src/canopen/pdo.cpp)
target_include_directories(km3_canopen PUBLIC include)
target_link_libraries(km3_canopen PUBLIC km3_hal km3_core)
set_target_properties(km3_canopen PROPERTIES POSITION_INDEPENDENT_CODE ON)

# Shared exact arithmetic for C++ and the Python ctypes adapter; no CAN/OD gate.
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/drivers/pmp4010/native/CMakeLists.txt")
  add_subdirectory(drivers/pmp4010/native)
endif()

# ---- 硬件驱动（由 tools/hwdriver/new-driver.sh 追加）----
#
# 这一区由 tools/hwdriver/new-driver.sh 维护：新增型号时它在**结束标记之前**
# 插一行 add_subdirectory(drivers/<型号>)。手工加驱动也应该写在这里，
# 不要另找地方——tools/check-drivers.sh 的第 (c) 条断言会逐个检查
# device/drivers/ 下的目录能否从**本文件**到达，而它认的就是这个标记区。
#
# 路径的基准是**本文件所在目录**（device/），因此写 drivers/<型号>，
# 不是 device/drivers/<型号>。后者会报
# "add_subdirectory given source ... which is not an existing directory"，
# 而那里的目录名看起来是对的，反查过的人才会知道基准不是仓库根。
#
# 为什么需要这条断言：目录存在但没挂进 build 是**静默**的——配置通过、
# 编译通过、测试通过，板上就是没有这个驱动。这类缺陷没有任何其它信号。
#
# 驱动之间的解耦约束（target_link_libraries 白名单、不得跨型号引用）
# 见 device/drivers/_template/CMakeLists.txt 的注释。
#
# pmp4010 —— 机身抬降电机 A（4 台，CANopen，挂逻辑名 can-2）。
#
# Contract availability must not activate the production motor driver. Its OD
# remains deliberately unverified. Keep an explicit target for negative build
# acceptance, while mock tests are registered independently below.
if(TARGET km3_canopen AND TARGET km3_driver_api AND
   EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/drivers/pmp4010/CMakeLists.txt")
  add_subdirectory(drivers/pmp4010)
endif()
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/drivers/p65max_s/CMakeLists.txt")
  add_subdirectory(drivers/p65max_s)
endif()

if(TARGET km3_drv_pmp4010)
  set_target_properties(km3_drv_pmp4010 PROPERTIES POSITION_INDEPENDENT_CODE ON)
endif()

include(cmake/Km3DriverRegistry.cmake)
km3_register_mock_drivers()

# x6_plus、l7p —— 真实硬件驱动，注册表由 registration.json 生成并已进生产白名单，
# 因此这里只做 TARGET 守卫式兜底挂载，避免与生成器重复 add_subdirectory。
if(NOT TARGET km3_drv_x6_plus)
  add_subdirectory(drivers/x6_plus)
endif()
if(NOT TARGET km3_drv_l7p)
  add_subdirectory(drivers/l7p)
endif()
# zs_di0_r_10a_10_r_485 —— 继电器毛刷板，真实硬件驱动，与 l7p 共用逻辑总线 rs485-1。
if(NOT TARGET km3_drv_zs_di0_r_10a_10_r_485)
  add_subdirectory(drivers/zs_di0_r_10a_10_r_485)
endif()

# ---- 硬件驱动结束 ----

# Reuse the native protocol gain quantization for typed-config validation.
# Absence preserves mock-only config support and fails closed for P65 runtime.
if(TARGET km3_drv_p65max_s)
  target_link_libraries(km3_config PRIVATE km3_drv_p65max_s)
  target_compile_definitions(km3_config PRIVATE KM3_CONFIG_HAS_P65_NATIVE=1)
endif()

# Shared lift primitives follow the native model targets and do not depend on the bench.
if(TARGET km3_drv_p65max_s)
  add_subdirectory(src/lift)
endif()

# 辅助硬件运行期（刮条/毛刷抬降、吊点、吊点陀螺仪）。四个型号齐了才编：
# 缺任何一个都会让已经发布的能力表说谎，所以宁可不建这条链路。
if(TARGET km3_drv_ts5009_36b AND TARGET km3_drv_im57ec20 AND TARGET km3_drv_wtgahrs02a
   AND TARGET km3_drv_oid_ei08_tamagawa AND TARGET km3_lift_runtime)
  add_subdirectory(src/aux_hardware)
endif()

if(TARGET km3_drv_pmp4010 AND TARGET km3_drv_p65max_s AND TARGET km3_lys AND
   EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tools/lift_bench/CMakeLists.txt")
  add_subdirectory(tools/lift_bench)
endif()

if(TARGET km3_drv_ts5009_36b AND NOT TARGET km3_ts5009_bench AND
   EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tools/ts5009_bench/CMakeLists.txt")
  add_subdirectory(tools/ts5009_bench)
endif()

# Non-RT owner/IPC runtime. No dependency back into km3_core/RT primitives.
add_library(km3_driver_host src/drivers/driver_host.cpp ${KM3_DRIVER_REGISTRY_SOURCE})
target_include_directories(km3_driver_host PUBLIC include PRIVATE drivers)
target_link_libraries(km3_driver_host PUBLIC km3_driver_api km3_hal km3_config
  PRIVATE ${KM3_REGISTERED_DRIVER_TARGETS})

if(NOT TARGET km3_proto)
  message(FATAL_ERROR "M2 local IPC requires KM3_ENABLE_PROTO=ON")
endif()
add_custom_command(
  OUTPUT ${PROTO_GEN_DIR}/km3_ipc.pb.cc ${PROTO_GEN_DIR}/km3_ipc.pb.h
  COMMAND protobuf::protoc --cpp_out=${PROTO_GEN_DIR}
    --proto_path=${CMAKE_CURRENT_SOURCE_DIR}/proto ${CMAKE_CURRENT_SOURCE_DIR}/proto/km3_ipc.proto
  DEPENDS proto/km3_ipc.proto proto/km3.proto)
add_library(km3_ipc_proto ${PROTO_GEN_DIR}/km3_ipc.pb.cc)
target_include_directories(km3_ipc_proto PUBLIC ${PROTO_GEN_DIR})
target_link_libraries(km3_ipc_proto PUBLIC km3_proto)
add_library(km3_ipc src/middleware/ipc.cpp)
target_include_directories(km3_ipc PUBLIC include)
target_link_libraries(km3_ipc PUBLIC km3_ipc_proto km3_common ZeroMQ::ZeroMQ)
add_library(km3_log_retention src/core/log_retention.cpp)
target_include_directories(km3_log_retention PUBLIC include)
target_link_libraries(km3_log_retention PUBLIC km3_core)
add_library(km3_rt_pipeline src/middleware/runtime_pipeline.cpp src/middleware/estop_latch.cpp)
target_include_directories(km3_rt_pipeline PUBLIC include)
target_link_libraries(km3_rt_pipeline PUBLIC km3_ipc km3_driver_host km3_rt_control km3_security km3_log_retention)
if(TARGET km3_lift_runtime)
  target_link_libraries(km3_rt_pipeline PRIVATE km3_lift_runtime)
  target_compile_definitions(km3_rt_pipeline PRIVATE KM3_HAS_PRODUCTION_LIFT_RUNTIME=1)
endif()
if(TARGET km3_aux_runtime)
  target_link_libraries(km3_rt_pipeline PRIVATE km3_aux_runtime)
  target_compile_definitions(km3_rt_pipeline PRIVATE KM3_HAS_PRODUCTION_AUX_RUNTIME=1)
endif()

# ---- 链路层：帧编解码（不依赖 ZeroMQ，主机上即可测试）----
add_library(km3_link
  src/middleware/frame.cpp
)
target_link_libraries(km3_link PUBLIC km3_core)

# ---- 实时控制律：控制律 + 安全监控（不依赖硬件，主机可测）----
add_library(km3_rt_control
  src/rt-control/motion_controller.cpp
  src/rt-control/safety_monitor.cpp
)
target_include_directories(km3_rt_control PUBLIC include)
target_link_libraries(km3_rt_control PUBLIC km3_hal)

# ---- 中间件层（需要 ZeroMQ）----
if(ZeroMQ_FOUND)
  add_library(km3_middleware src/middleware/placeholder.cpp)
  target_link_libraries(km3_middleware PUBLIC km3_core ZeroMQ::ZeroMQ)
else()
  message(STATUS "km3: ZeroMQ not found -> skipping km3_middleware "
                 "(install libzmq3-dev; zmq.hpp is vendored, see third_party/README.md)")
endif()

# ---- 可执行目标 ----
add_executable(km3-rt-controller src/apps/rt-controller/main.cpp)
target_link_libraries(km3-rt-controller PRIVATE km3_core km3_config km3_canopen km3_rt_pipeline)

km3_find_boost_headers()
add_library(km3_command_security
  src/core/security_state.cpp src/core/command_processor.cpp src/core/protocol_adapter.cpp)
target_include_directories(km3_command_security PUBLIC include)
target_link_libraries(km3_command_security PUBLIC km3_security km3_proto km3_config km3_link)
add_library(km3_safety_journal src/core/safety_journal.cpp)
target_include_directories(km3_safety_journal PUBLIC include)
target_link_libraries(km3_safety_journal PUBLIC km3_security km3_ipc_proto km3_core km3_log_retention)
add_library(km3_device_core_runtime src/core/runtime.cpp)
target_include_directories(km3_device_core_runtime PUBLIC include)
target_link_libraries(km3_device_core_runtime PUBLIC km3_command_security km3_ipc
  km3_boost_headers OpenSSL::SSL OpenSSL::Crypto km3_safety_journal)
add_library(km3_video_catalog src/video/catalog.cpp)
target_include_directories(km3_video_catalog PUBLIC include)
# 目录要把运行期状态与会话占用读出来，所以依赖 km3_video_core。
target_link_libraries(km3_video_catalog PUBLIC km3_log_retention km3_command_security km3_ipc
  km3_video_core)

# ---- 视频：配置 / 稳定编号 / 帧分发 / 会话 / RTSP ----
# 不依赖 GStreamer 与 protobuf：纯逻辑，主机上可跑单测。
add_library(km3_video_core
  src/video/video_types.cpp
  src/video/video_plan.cpp
  src/video/camera_nodes.cpp
  src/video/video_hub.cpp
  src/video/video_session.cpp
  src/video/rtsp_server.cpp
  src/video/video_server.cpp)
target_include_directories(km3_video_core PUBLIC include)
target_link_libraries(km3_video_core PUBLIC km3_core nlohmann_json::nlohmann_json)

add_executable(km3-clear-estop-latch src/apps/rt-controller/clear_estop_latch.cpp)
target_link_libraries(km3-clear-estop-latch PRIVATE km3_rt_pipeline km3_config)
add_executable(km3-core src/apps/core/main.cpp)
target_link_libraries(km3-core PRIVATE km3_core km3_device_core_runtime)

# 采集编码依赖板端 GStreamer + rockchipmpp；缺失时只构建目录/状态部分。
find_package(PkgConfig QUIET)
if(PkgConfig_FOUND)
  pkg_check_modules(GSTREAMER QUIET gstreamer-1.0 gstreamer-app-1.0)
  # UVC 直读：只有 libuvc 才能自己压小每路的等时额度（v4l2src 只能用驱动报的
  # Alt setting，这款摄像头 MJPG 恒为 3072 字节/微帧，一条 480M 总线只跑得动一路）。
  pkg_check_modules(LIBUVC QUIET libuvc)
endif()
if(GSTREAMER_FOUND)
  add_library(km3_video_source src/video/video_source.cpp)
  target_include_directories(km3_video_source PUBLIC include)
  target_include_directories(km3_video_source PRIVATE ${GSTREAMER_INCLUDE_DIRS})
  target_link_directories(km3_video_source PRIVATE ${GSTREAMER_LIBRARY_DIRS})
  target_compile_options(km3_video_source PRIVATE ${GSTREAMER_CFLAGS_OTHER})
  target_compile_definitions(km3_video_source PRIVATE KM3_VIDEO_HAVE_GSTREAMER=1)
  target_link_libraries(km3_video_source PUBLIC km3_video_core ${GSTREAMER_LIBRARIES})
  if(LIBUVC_FOUND)
    target_include_directories(km3_video_source PRIVATE ${LIBUVC_INCLUDE_DIRS})
    target_compile_definitions(km3_video_source PRIVATE KM3_VIDEO_HAVE_UVC=1)
    target_link_libraries(km3_video_source PRIVATE ${LIBUVC_LIBRARIES})
    message(STATUS "km3: libuvc found -> 采集可用 UVC 直读模式")
  else()
    message(STATUS "km3: libuvc not found -> UVC 直读不可用，只剩 V4L2 采集 "
                   "(install libuvc-dev)")
  endif()
  add_executable(km3-video src/apps/video/main.cpp src/video/video_runtime.cpp)
  target_link_libraries(km3-video PRIVATE km3_core km3_config km3_video_core
    km3_video_source km3_video_catalog)
else()
  message(STATUS "km3: GStreamer not found -> km3-video 不构建采集/编码，仅目录与状态")
  add_executable(km3-video src/apps/video/main.cpp src/video/video_runtime.cpp)
  target_compile_definitions(km3-video PRIVATE KM3_VIDEO_NO_GST=1)
  target_link_libraries(km3-video PRIVATE km3_core km3_config km3_video_core km3_video_catalog)
endif()

if(Protobuf_FOUND AND KM3_ENABLE_PROTO)
  target_link_libraries(km3-core PRIVATE km3_proto)
endif()

if(KM3_BUILD_TESTS)
  enable_testing()
  # This fixture injects only its trusted-file source. Never installed/deployed.
  add_executable(km3-core-fixture tests/core_fixture_main.cpp)
  target_compile_definitions(km3-core-fixture PRIVATE KM3_CORE_FIXTURE_TARGET=1)
  target_link_libraries(km3-core-fixture PRIVATE km3_device_core_runtime)
  foreach(spec "driver_host;km3_driver_host" "rs485;km3_hal" "core_security;km3_video_catalog" "core_safety_journal;km3_safety_journal" "ipc_core_shutdown;km3_device_core_runtime" "core_admission;km3_device_core_runtime" "rt_pipeline;km3_rt_pipeline" "estop_latch;km3_rt_pipeline" "stop_correlations;km3_core" "process_log;km3_log_retention" "rt_pipeline_bridge;km3_rt_control")
    list(GET spec 0 name)
    list(GET spec 1 library)
    add_executable(test_${name} tests/test_${name}.cpp)
    target_include_directories(test_${name} PRIVATE tests
      drivers/mock_thruster/driver drivers/mock_climber/driver)
    target_link_libraries(test_${name} PRIVATE ${library})
    add_test(NAME ${name} COMMAND test_${name})
  endforeach()
  target_link_libraries(test_rt_pipeline PRIVATE km3_command_security)
  # 辅助硬件（刮条/吊点/陀螺仪）的整机接入用例：只在链路建起来时存在。
  if(TARGET km3_aux_runtime)
    foreach(name aux_application aux_suspension_imu ts5009_application)
      add_executable(test_${name} tests/test_${name}.cpp)
      target_include_directories(test_${name} PRIVATE tests)
      target_link_libraries(test_${name} PRIVATE km3_aux_runtime km3_drv_im57ec20)
      add_test(NAME ${name} COMMAND test_${name})
      set_tests_properties(${name} PROPERTIES TIMEOUT 20)
    endforeach()
    target_link_libraries(test_aux_application PRIVATE km3_driver_host km3_rt_pipeline)
    target_compile_definitions(test_aux_application PRIVATE
      KM3_REPO_ROOT="${CMAKE_CURRENT_SOURCE_DIR}/..")
  endif()
  if(TARGET km3_lift_runtime)
    add_library(km3_lift_test_plant STATIC tests/lift_test_plant.cpp)
    target_include_directories(km3_lift_test_plant PRIVATE tests src/lift)
    target_link_libraries(km3_lift_test_plant PRIVATE
      km3_lift_helper_backend km3_drv_pmp4010 km3_drv_p65max_s)
    add_executable(km3-lift-pipeline-test-helper
      tests/lift_pipeline_test_helper.cpp src/lift/production_helper.cpp)
    target_compile_definitions(km3-lift-pipeline-test-helper PRIVATE KM3_LIFT_NO_PRODUCTION_MAIN=1)
    target_include_directories(km3-lift-pipeline-test-helper PRIVATE tests src/lift)
    target_link_libraries(km3-lift-pipeline-test-helper PRIVATE
      km3_lift_test_plant km3_lift_helper_backend km3_core km3_drv_pmp4010 km3_drv_p65max_s)
    target_link_options(km3-lift-pipeline-test-helper PRIVATE -Wl,--wrap=recv -Wl,--wrap=send)
    add_executable(test_rt_pipeline_lift tests/test_rt_pipeline_lift.cpp)
    target_include_directories(test_rt_pipeline_lift PRIVATE tests src/lift)
    target_compile_definitions(test_rt_pipeline_lift PRIVATE KM3_REPO_ROOT="${CMAKE_CURRENT_SOURCE_DIR}/..")
    target_link_libraries(test_rt_pipeline_lift PRIVATE km3_rt_pipeline km3_lift_runtime km3_config)
    foreach(call poll send recv pthread_mutex_lock nanosleep waitpid readlink open)
      target_link_options(test_rt_pipeline_lift PRIVATE "-Wl,--wrap=${call}")
    endforeach()
    add_dependencies(test_rt_pipeline_lift km3-lift-pipeline-test-helper)
    add_test(NAME rt_pipeline_lift COMMAND test_rt_pipeline_lift $<TARGET_FILE:km3-lift-pipeline-test-helper>)
    set_tests_properties(rt_pipeline_lift PROPERTIES TIMEOUT 30)
    # P3g A1 test-only child and actual Core/Host boundary fixture. The parent
    # links neither the fake plant nor the helper/vendor SDK backend.
    add_executable(km3-lift-p3g-test-helper tests/lift_p3g_test_helper.cpp src/lift/production_helper.cpp)
    target_compile_definitions(km3-lift-p3g-test-helper PRIVATE KM3_LIFT_NO_PRODUCTION_MAIN=1)
    target_include_directories(km3-lift-p3g-test-helper PRIVATE tests src/lift)
    target_link_libraries(km3-lift-p3g-test-helper PRIVATE km3_lift_test_plant km3_lift_helper_backend km3_core km3_drv_pmp4010 km3_drv_p65max_s)
    target_link_options(km3-lift-p3g-test-helper PRIVATE -Wl,--wrap=recv -Wl,--wrap=send -Wl,--wrap=poll)
    add_library(km3_lift_p3g_fixture STATIC tests/lift_p3g_fixture.cpp tests/lift_p3g_boundary_probe.cpp)
    target_include_directories(km3_lift_p3g_fixture PUBLIC tests src/lift)
    target_compile_definitions(km3_lift_p3g_fixture PRIVATE KM3_REPO_ROOT="${CMAKE_CURRENT_SOURCE_DIR}/..")
    target_link_libraries(km3_lift_p3g_fixture PUBLIC km3_rt_pipeline km3_lift_runtime km3_config km3_device_core_runtime)
    foreach(parent host core sdk sdo p65)
      add_executable(test_lift_p3g_${parent} tests/test_lift_p3g_${parent}.cpp)
      target_link_libraries(test_lift_p3g_${parent} PRIVATE km3_lift_p3g_fixture)
      foreach(call poll send recv pthread_mutex_lock nanosleep waitpid readlink open
          _ZN3km34lift9ModuleIpc11SendOnOwnerEjRKNS_8CanFrameE _ZN3km34lift9ModuleIpc14ReceiveOnOwnerEj
          _ZN3km34core16CommandProcessor5AdmitERKNS_8protocol13SignedCommandENS0_7ChannelE
          _ZN3km34core16ParseTimestampUsERKNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEE
          _ZN3km311WallClockUsEv _ZN3km311MonotonicUsEv
          _ZN3km310middleware11RtIpcServer9SendReplyERKNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEERKNS_3ipc5ReplyE)
        target_link_options(test_lift_p3g_${parent} PRIVATE "-Wl,--wrap=${call}")
      endforeach()
      target_link_options(test_lift_p3g_${parent} PRIVATE "-Wl,-Map=${CMAKE_CURRENT_BINARY_DIR}/test_lift_p3g_${parent}.map")
      add_dependencies(test_lift_p3g_${parent} km3-lift-p3g-test-helper)
    endforeach()
    target_link_options(test_lift_p3g_core PRIVATE -Wl,--wrap=adjtimex)
    set(KM3_P3G_TEST_EVIDENCE_ROOT "${CMAKE_CURRENT_BINARY_DIR}/Testing/p3g" CACHE PATH "Test-only P3g evidence directory")
    # B2: six finite selectors; all subvariants share one absolute deadline.
    add_test(NAME lift_p3g_p65_reply30_oldmid COMMAND test_lift_p3g_p65 --case P01 --helper $<TARGET_FILE:km3-lift-p3g-test-helper> --evidence ${KM3_P3G_TEST_EVIDENCE_ROOT}/P01)
    add_test(NAME lift_p3g_p65_stale100 COMMAND test_lift_p3g_p65 --case P02 --helper $<TARGET_FILE:km3-lift-p3g-test-helper> --evidence ${KM3_P3G_TEST_EVIDENCE_ROOT}/P02)
    add_test(NAME lift_p3g_estop_before_admit COMMAND test_lift_p3g_p65 --case E01 --helper $<TARGET_FILE:km3-lift-p3g-test-helper> --evidence ${KM3_P3G_TEST_EVIDENCE_ROOT}/E01)
    add_test(NAME lift_p3g_estop_after_admit COMMAND test_lift_p3g_p65 --case E02 --helper $<TARGET_FILE:km3-lift-p3g-test-helper> --evidence ${KM3_P3G_TEST_EVIDENCE_ROOT}/E02)
    add_test(NAME lift_p3g_b_enabled_restart COMMAND test_lift_p3g_p65 --case R01 --helper $<TARGET_FILE:km3-lift-p3g-test-helper> --evidence ${KM3_P3G_TEST_EVIDENCE_ROOT}/R01)
    add_test(NAME lift_p3g_aggregate_send_all_unknown COMMAND test_lift_p3g_p65 --case M02 --helper $<TARGET_FILE:km3-lift-p3g-test-helper> --evidence ${KM3_P3G_TEST_EVIDENCE_ROOT}/M02)
    set_tests_properties(lift_p3g_p65_reply30_oldmid lift_p3g_p65_stale100 lift_p3g_estop_before_admit lift_p3g_estop_after_admit lift_p3g_b_enabled_restart lift_p3g_aggregate_send_all_unknown PROPERTIES TIMEOUT 30 RUN_SERIAL TRUE)
    # B1: fourteen finite selectors, each with its original 30-second cap.
    add_test(NAME lift_p3g_sdo_cal_608f_1 COMMAND test_lift_p3g_sdo --case S01 --helper $<TARGET_FILE:km3-lift-p3g-test-helper> --evidence ${KM3_P3G_TEST_EVIDENCE_ROOT}/S01)
    add_test(NAME lift_p3g_sdo_cal_608f_2 COMMAND test_lift_p3g_sdo --case S02 --helper $<TARGET_FILE:km3-lift-p3g-test-helper> --evidence ${KM3_P3G_TEST_EVIDENCE_ROOT}/S02)
    add_test(NAME lift_p3g_sdo_cal_6091_1 COMMAND test_lift_p3g_sdo --case S03 --helper $<TARGET_FILE:km3-lift-p3g-test-helper> --evidence ${KM3_P3G_TEST_EVIDENCE_ROOT}/S03)
    add_test(NAME lift_p3g_sdo_cal_6091_2 COMMAND test_lift_p3g_sdo --case S04 --helper $<TARGET_FILE:km3-lift-p3g-test-helper> --evidence ${KM3_P3G_TEST_EVIDENCE_ROOT}/S04)
    add_test(NAME lift_p3g_pmmp_warning_history COMMAND test_lift_p3g_sdo --case W01 --helper $<TARGET_FILE:km3-lift-p3g-test-helper> --evidence ${KM3_P3G_TEST_EVIDENCE_ROOT}/W01)
    add_test(NAME lift_p3g_pmmp_startup_policy COMMAND test_lift_p3g_sdo --case W02 --helper $<TARGET_FILE:km3-lift-p3g-test-helper> --evidence ${KM3_P3G_TEST_EVIDENCE_ROOT}/W02)
    add_test(NAME lift_p3g_sdo_status_read COMMAND test_lift_p3g_sdo --case S05 --helper $<TARGET_FILE:km3-lift-p3g-test-helper> --evidence ${KM3_P3G_TEST_EVIDENCE_ROOT}/S05)
    add_test(NAME lift_p3g_sdo_position_read COMMAND test_lift_p3g_sdo --case S06 --helper $<TARGET_FILE:km3-lift-p3g-test-helper> --evidence ${KM3_P3G_TEST_EVIDENCE_ROOT}/S06)
    add_test(NAME lift_p3g_sdo_history_read COMMAND test_lift_p3g_sdo --case S07 --helper $<TARGET_FILE:km3-lift-p3g-test-helper> --evidence ${KM3_P3G_TEST_EVIDENCE_ROOT}/S07)
    add_test(NAME lift_p3g_sdo_anchor_write COMMAND test_lift_p3g_sdo --case S08 --helper $<TARGET_FILE:km3-lift-p3g-test-helper> --evidence ${KM3_P3G_TEST_EVIDENCE_ROOT}/S08)
    add_test(NAME lift_p3g_sdo_goal_write COMMAND test_lift_p3g_sdo --case S09 --helper $<TARGET_FILE:km3-lift-p3g-test-helper> --evidence ${KM3_P3G_TEST_EVIDENCE_ROOT}/S09)
    add_test(NAME lift_p3g_sdo_setpoint_control COMMAND test_lift_p3g_sdo --case S10 --helper $<TARGET_FILE:km3-lift-p3g-test-helper> --evidence ${KM3_P3G_TEST_EVIDENCE_ROOT}/S10)
    add_test(NAME lift_p3g_sdo_stop_write COMMAND test_lift_p3g_sdo --case S11 --helper $<TARGET_FILE:km3-lift-p3g-test-helper> --evidence ${KM3_P3G_TEST_EVIDENCE_ROOT}/S11)
    add_test(NAME lift_p3g_one_confirmed_three_fail COMMAND test_lift_p3g_sdo --case M01 --helper $<TARGET_FILE:km3-lift-p3g-test-helper> --evidence ${KM3_P3G_TEST_EVIDENCE_ROOT}/M01)
    set_tests_properties(lift_p3g_sdo_cal_608f_1 lift_p3g_sdo_cal_608f_2
      lift_p3g_sdo_cal_6091_1 lift_p3g_sdo_cal_6091_2 lift_p3g_pmmp_warning_history
      lift_p3g_pmmp_startup_policy lift_p3g_sdo_status_read lift_p3g_sdo_position_read
      lift_p3g_sdo_history_read lift_p3g_sdo_anchor_write lift_p3g_sdo_goal_write
      lift_p3g_sdo_setpoint_control lift_p3g_sdo_stop_write lift_p3g_one_confirmed_three_fail
      PROPERTIES TIMEOUT 30 RUN_SERIAL TRUE)
    # Eight A1 selectors: each case is independently selected and serialized.
    add_test(NAME lift_p3g_core_mm_direct COMMAND test_lift_p3g_core --case C01 --helper $<TARGET_FILE:km3-lift-p3g-test-helper> --evidence ${KM3_P3G_TEST_EVIDENCE_ROOT}/C01)
    add_test(NAME lift_p3g_core_deg_direct COMMAND test_lift_p3g_core --case C02 --helper $<TARGET_FILE:km3-lift-p3g-test-helper> --evidence ${KM3_P3G_TEST_EVIDENCE_ROOT}/C02)
    add_test(NAME lift_p3g_host_pmmp_parameters COMMAND test_lift_p3g_host --case H01 --helper $<TARGET_FILE:km3-lift-p3g-test-helper> --evidence ${KM3_P3G_TEST_EVIDENCE_ROOT}/H01)
    add_test(NAME lift_p3g_host_p65_parameters COMMAND test_lift_p3g_host --case H02 --helper $<TARGET_FILE:km3-lift-p3g-test-helper> --evidence ${KM3_P3G_TEST_EVIDENCE_ROOT}/H02)
    add_test(NAME lift_p3g_core_security_rejects_dedup COMMAND test_lift_p3g_core --case C03 --helper $<TARGET_FILE:km3-lift-p3g-test-helper> --evidence ${KM3_P3G_TEST_EVIDENCE_ROOT}/C03)
    add_test(NAME lift_p3g_core_persist_revalidation_terminal COMMAND test_lift_p3g_core --case C04 --helper $<TARGET_FILE:km3-lift-p3g-test-helper> --evidence ${KM3_P3G_TEST_EVIDENCE_ROOT}/C04)
    add_test(NAME lift_p3g_core_direct_expiry COMMAND test_lift_p3g_core --case C05 --helper $<TARGET_FILE:km3-lift-p3g-test-helper> --evidence ${KM3_P3G_TEST_EVIDENCE_ROOT}/C05)
    add_test(NAME lift_p3g_core_cold_stops_clear COMMAND test_lift_p3g_core --case C06 --helper $<TARGET_FILE:km3-lift-p3g-test-helper> --evidence ${KM3_P3G_TEST_EVIDENCE_ROOT}/C06)
    add_test(NAME lift_p3g_sdk_open_hang COMMAND test_lift_p3g_sdk --case F01 --helper $<TARGET_FILE:km3-lift-p3g-test-helper> --evidence ${KM3_P3G_TEST_EVIDENCE_ROOT}/F01)
    add_test(NAME lift_p3g_sdk_send_hang COMMAND test_lift_p3g_sdk --case F02 --helper $<TARGET_FILE:km3-lift-p3g-test-helper> --evidence ${KM3_P3G_TEST_EVIDENCE_ROOT}/F02)
    add_test(NAME lift_p3g_sdk_recv_hang COMMAND test_lift_p3g_sdk --case F03 --helper $<TARGET_FILE:km3-lift-p3g-test-helper> --evidence ${KM3_P3G_TEST_EVIDENCE_ROOT}/F03)
    add_test(NAME lift_p3g_usb_disconnect_generation COMMAND test_lift_p3g_sdk --case F04 --helper $<TARGET_FILE:km3-lift-p3g-test-helper> --evidence ${KM3_P3G_TEST_EVIDENCE_ROOT}/F04)
    set_tests_properties(lift_p3g_sdk_open_hang lift_p3g_sdk_send_hang lift_p3g_sdk_recv_hang lift_p3g_usb_disconnect_generation PROPERTIES TIMEOUT 30 RUN_SERIAL TRUE)
    set_tests_properties(lift_p3g_core_mm_direct lift_p3g_core_deg_direct lift_p3g_host_pmmp_parameters lift_p3g_host_p65_parameters
      lift_p3g_core_security_rejects_dedup lift_p3g_core_persist_revalidation_terminal lift_p3g_core_direct_expiry lift_p3g_core_cold_stops_clear
      PROPERTIES TIMEOUT 30 RUN_SERIAL TRUE)
  endif()
  target_link_libraries(test_core_admission PRIVATE km3_driver_host)
  target_link_options(test_core_admission PRIVATE -Wl,--wrap=adjtimex)
  target_link_options(test_estop_latch PRIVATE
    -Wl,--wrap=geteuid -Wl,--wrap=getuid -Wl,--wrap=fstat -Wl,--wrap=fstatat -Wl,--wrap=fchown -Wl,--wrap=fsync)
  add_executable(test_rt_pipeline_discipline tests/test_rt_pipeline_discipline.cpp)
  target_include_directories(test_rt_pipeline_discipline PRIVATE tests)
  target_compile_definitions(test_rt_pipeline_discipline PRIVATE KM3_REPO_ROOT="${CMAKE_CURRENT_SOURCE_DIR}/..")
  target_link_libraries(test_rt_pipeline_discipline PRIVATE km3_core km3_config km3_canopen km3_rt_pipeline)
  foreach(call malloc free pthread_mutex_lock write read close open socket send recv
      printf fprintf snprintf puts pthread_setschedparam pthread_getschedparam
      pthread_getaffinity_np mlockall getrandom)
    target_link_options(test_rt_pipeline_discipline PRIVATE "-Wl,--wrap=${call}")
  endforeach()
  add_executable(test_rt_controller_startup tests/test_rt_controller_startup.cpp)
  target_include_directories(test_rt_controller_startup PRIVATE tests)
  target_compile_definitions(test_rt_controller_startup PRIVATE KM3_REPO_ROOT="${CMAKE_CURRENT_SOURCE_DIR}/..")
  target_link_libraries(test_rt_controller_startup PRIVATE km3_rt_pipeline km3_config)
  add_dependencies(test_rt_controller_startup km3-rt-controller)
  add_test(NAME rt_controller_startup COMMAND test_rt_controller_startup $<TARGET_FILE:km3-rt-controller>)
  set_tests_properties(rt_controller_startup PROPERTIES TIMEOUT 30)
  add_test(NAME rt_pipeline_discipline COMMAND test_rt_pipeline_discipline)
  set_tests_properties(rt_pipeline rt_pipeline_discipline PROPERTIES TIMEOUT 30)
  if(KM3_SANITIZER STREQUAL "thread" OR KM3_SANITIZER STREQUAL "address")
    # Sanitizer instrumentation plus the 12000-request/8192-backlog and clear
    # regressions can exceed 30s. Only the runner watchdog changes; every
    # runtime deadline and all existing assertions remain unchanged.
    set_tests_properties(rt_pipeline PROPERTIES TIMEOUT 90)
  endif()
  # 生产驱动仍依赖完整 OD 与标准层；隔离 mock 契约测试不能被依赖守卫静默跳过。
  # 目录可移除，保持驱动可选；旁路宏只定义在 tests/ 自己的 mock 目标上。
  if(NOT TARGET test_pmp4010 AND
     EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/drivers/pmp4010/tests/CMakeLists.txt")
    add_subdirectory(drivers/pmp4010/tests)
  endif()
  if(NOT TARGET test_l7p AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/drivers/l7p/tests/CMakeLists.txt")
    add_subdirectory(drivers/l7p/tests)
  endif()
  # 风机在整机路径下的接入验收：真实集成配置 + 假 CAN 端点，不碰真实总线。
  if(TARGET km3_drv_x6_plus)
    add_executable(test_x6_plus_integration tests/test_x6_plus_integration.cpp)
    target_include_directories(test_x6_plus_integration PRIVATE tests drivers/x6_plus/driver)
    target_compile_definitions(test_x6_plus_integration PRIVATE KM3_REPO_ROOT="${CMAKE_CURRENT_SOURCE_DIR}/..")
    target_link_libraries(test_x6_plus_integration PRIVATE km3_driver_host km3_drv_x6_plus)
    add_test(NAME x6_plus_integration COMMAND test_x6_plus_integration)
  endif()
  if(TARGET km3_drv_pmp4010 AND TARGET km3_drv_p65max_s)
    add_executable(test_m13_offline_registration tests/test_m13_offline_registration.cpp src/drivers/driver_host.cpp)
    target_include_directories(test_m13_offline_registration PRIVATE tests)
    target_link_libraries(test_m13_offline_registration PRIVATE km3_driver_host km3_drv_pmp4010 km3_drv_p65max_s)
    add_test(NAME m13_offline_registration COMMAND test_m13_offline_registration)
  endif()
  add_subdirectory(tests/lys_usb_identity)
  # This loader fixture compiles its own HAL against host fake DSOs. Retain its
  # KM3_LYS_USB_IDENTITY_TEST parent semantics after the mixed transport split;
  # never link the real vendor-backed km3_lys into that fixture.
  if(TARGET lys_identity_backend)
    target_sources(lys_identity_backend PRIVATE
      src/lift/ipc.cpp src/lift/ipc_protocol.cpp src/lift/ipc_trust.cpp
      src/lift/helper_backend.cpp src/lift/helper_legacy.cpp)
    if(TARGET km3_lift_protocol)
      get_target_property(_lift_identity_definitions km3_lift_protocol INTERFACE_COMPILE_DEFINITIONS)
      target_compile_definitions(lys_identity_backend PRIVATE ${_lift_identity_definitions})
    endif()
  endif()
  add_executable(test_lys_can_device tests/test_lys_can_device.cpp)
  target_include_directories(test_lys_can_device PRIVATE tests)
  target_link_libraries(test_lys_can_device PRIVATE km3_lys)
  add_test(NAME lys_can_device COMMAND test_lys_can_device)
  add_executable(test_lys_shared_device tests/test_lys_shared_device.cpp)
  target_include_directories(test_lys_shared_device PRIVATE tests)
  target_link_libraries(test_lys_shared_device PRIVATE km3_lys)
  add_test(NAME lys_shared_device COMMAND test_lys_shared_device)

  add_executable(test_driver_api tests/test_driver_api.cpp)
  target_include_directories(test_driver_api PRIVATE tests)
  target_link_libraries(test_driver_api PRIVATE km3_driver_api)
  add_test(NAME driver_api COMMAND test_driver_api)

  if(TARGET km3_proto)
    add_executable(test_proto_contract tests/test_proto_contract.cpp)
    target_include_directories(test_proto_contract PRIVATE tests)
    target_link_libraries(test_proto_contract PRIVATE km3_proto km3_link)
    add_test(NAME proto_contract COMMAND test_proto_contract)
  endif()

  add_executable(test_spsc_ring tests/test_spsc_ring.cpp)
  target_include_directories(test_spsc_ring PRIVATE tests)
  target_link_libraries(test_spsc_ring PRIVATE km3_core)
  add_test(NAME spsc_ring COMMAND test_spsc_ring)

  add_executable(test_error_code tests/test_error_code.cpp)
  target_include_directories(test_error_code PRIVATE tests)
  target_link_libraries(test_error_code PRIVATE km3_common)
  add_test(NAME error_code COMMAND test_error_code)

  add_executable(test_frame tests/test_frame.cpp)
  target_include_directories(test_frame PRIVATE tests)
  target_link_libraries(test_frame PRIVATE km3_link)
  add_test(NAME frame COMMAND test_frame)

  # 实时原语：时基是实时性缺陷的主要来源，必须有确定性测试覆盖
  if(nlohmann_json_FOUND)
    add_executable(test_config tests/test_config.cpp)
    target_include_directories(test_config PRIVATE tests)
    target_link_libraries(test_config PRIVATE km3_config)
    # 把仓库根编译进测试。有些用例需要读仓库里的真实文件（例如出厂配置模板），
    # 若用相对路径则会依赖运行目录：从仓库根跑通过、从构建目录跑（ctest 的默认行为）失败。
    # 编译期注入绝对路径后，二进制在任何 CWD 下行为一致。
    target_compile_definitions(test_config PRIVATE
      KM3_REPO_ROOT="${CMAKE_CURRENT_SOURCE_DIR}/..")
    add_test(NAME config COMMAND test_config)
    if(TARGET km3_lift_runtime_config)
      add_executable(test_lift_runtime_config tests/test_lift_runtime_config.cpp)
      target_include_directories(test_lift_runtime_config PRIVATE tests)
      target_link_libraries(test_lift_runtime_config PRIVATE km3_lift_runtime_config)
      target_compile_definitions(test_lift_runtime_config PRIVATE KM3_REPO_ROOT="${CMAKE_CURRENT_SOURCE_DIR}/..")
      add_test(NAME lift_runtime_config COMMAND test_lift_runtime_config)
    endif()
  endif()

  add_executable(test_hal tests/test_hal.cpp)
  target_include_directories(test_hal PRIVATE tests)
  target_link_libraries(test_hal PRIVATE km3_hal)
  add_test(NAME hal COMMAND test_hal)

  # 视频：配置/编号/队列/会话，不依赖 GStreamer。
  add_executable(test_video tests/test_video.cpp)
  target_include_directories(test_video PRIVATE tests)
  target_link_libraries(test_video PRIVATE km3_video_core)
  add_test(NAME video COMMAND test_video)
  set_tests_properties(video PROPERTIES TIMEOUT 30)

  add_executable(test_socketcan tests/test_socketcan.cpp)
  target_include_directories(test_socketcan PRIVATE tests)
  target_link_libraries(test_socketcan PRIVATE km3_hal)
  # Deterministic Linux syscall seam; production targets keep real syscalls.
  foreach(call socket close bind setsockopt sendto poll recvmsg send recv if_nametoindex)
    target_link_options(test_socketcan PRIVATE "-Wl,--wrap=${call}")
  endforeach()
  add_test(NAME socketcan COMMAND test_socketcan)

  add_executable(test_pdo tests/test_pdo.cpp)
  target_include_directories(test_pdo PRIVATE tests)
  target_compile_definitions(test_pdo PRIVATE KM3_ALLOW_UNVERIFIED_OD=1)
  target_link_libraries(test_pdo PRIVATE km3_canopen)
  add_test(NAME canopen_pdo COMMAND test_pdo)
  set_tests_properties(canopen_pdo PROPERTIES TIMEOUT 15)

  add_executable(test_sync tests/test_sync.cpp)
  target_include_directories(test_sync PRIVATE tests)
  target_link_libraries(test_sync PRIVATE km3_canopen)
  add_test(NAME canopen_sync COMMAND test_sync)
  set_tests_properties(canopen_sync PROPERTIES TIMEOUT 15)
  find_package(Python3 COMPONENTS Interpreter REQUIRED)
  add_test(NAME sync_config_cli COMMAND ${Python3_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_sync_cli.py
    $<TARGET_FILE:km3-rt-controller>
    ${CMAKE_CURRENT_SOURCE_DIR}/config/validate-config.sh)
  set_tests_properties(sync_config_cli PROPERTIES TIMEOUT 45)

  add_executable(test_clock tests/test_clock.cpp)
  target_include_directories(test_clock PRIVATE tests)
  # pthread_* 直接调用，需显式链接
  target_link_libraries(test_clock PRIVATE km3_core Threads::Threads)
  add_test(NAME clock COMMAND test_clock)

  add_executable(test_rt_control tests/test_rt_control.cpp)
  target_include_directories(test_rt_control PRIVATE tests)
  target_link_libraries(test_rt_control PRIVATE km3_rt_control)
  add_test(NAME rt_control COMMAND test_rt_control)
endif()

message(STATUS "km3 device configuration:")
message(STATUS "  build type    : ${CMAKE_BUILD_TYPE}")
message(STATUS "  protobuf      : ${Protobuf_FOUND}")
message(STATUS "  zeromq        : ${ZeroMQ_FOUND}")
message(STATUS "  spdlog        : ${spdlog_FOUND}")
message(STATUS "  sqlite3       : ${SQLite3_FOUND}")
