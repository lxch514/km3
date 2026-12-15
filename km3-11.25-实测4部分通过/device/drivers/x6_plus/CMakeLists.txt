# 推进风扇 ESC（好盈 HW-UAVCAN）驱动。
#
# 只允许依赖架构层目标，不得横向链接兄弟驱动（tools/check-drivers.sh 第 (a) 条）。
# 本目录是真实硬件驱动，**刻意不带** registration.json：物理型号的描述文件当前只对
# 少数已审核的离线台架型号例外放行。理由与门禁判据见 CONTRACT.md 第 7 节。
cmake_minimum_required(VERSION 3.20)

get_filename_component(KM3_DRV_MODEL "${CMAKE_CURRENT_SOURCE_DIR}" NAME)

set(KM3_DRV_DEPENDENCIES km3_core km3_hal km3_driver_api)
foreach(dep IN LISTS KM3_DRV_DEPENDENCIES)
  if(dep MATCHES "^km3_drv_")
    message(FATAL_ERROR "驱动 ${KM3_DRV_MODEL} 依赖了兄弟驱动 ${dep}，型号之间只经 km3_driver_api 协同")
  endif()
endforeach()

add_library(km3_drv_${KM3_DRV_MODEL}
  driver/x6_plus_protocol.cpp
  driver/x6_plus_driver.cpp
  driver/x6_plus_registration.cpp
  runtime/bus_issuer.cpp
  runtime/bus_issuer_registry.cpp
)
target_include_directories(km3_drv_${KM3_DRV_MODEL} PUBLIC
  ${CMAKE_CURRENT_SOURCE_DIR}/driver
  ${CMAKE_CURRENT_SOURCE_DIR}/runtime
  ${CMAKE_CURRENT_SOURCE_DIR}/ramp
)
target_link_libraries(km3_drv_${KM3_DRV_MODEL} PUBLIC ${KM3_DRV_DEPENDENCIES})
set_target_properties(km3_drv_${KM3_DRV_MODEL} PROPERTIES POSITION_INDEPENDENT_CODE ON)

if(KM3_BUILD_TESTS)
  add_subdirectory(tests)
endif()

# 单模块实机台架：直接链本驱动目标，不经过注册表与 Host。
if(TARGET km3_hal)
  add_subdirectory(tools)
endif()
