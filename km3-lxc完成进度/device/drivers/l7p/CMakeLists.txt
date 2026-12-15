# 雷赛 L7P 爬绳器驱动（Modbus RTU / RS485 半双工）。
#
# 只允许依赖架构层目标，不得横向链接兄弟驱动（tools/check-drivers.sh 第 (a) 条）。
# 型号机械参数不在本文件里：由 driver/l7p_config.cpp 从型号参数文件读取并逐项校验。
#
# 本目录是真实硬件驱动：registration.json 声明 software_only=false，
# 由 cmake/ProductionDriverAllowlist.txt 授权后才进入注册表与 host。
cmake_minimum_required(VERSION 3.20)

get_filename_component(KM3_DRV_MODEL "${CMAKE_CURRENT_SOURCE_DIR}" NAME)

set(KM3_DRV_DEPENDENCIES km3_core km3_hal km3_driver_api)
foreach(dep IN LISTS KM3_DRV_DEPENDENCIES)
  if(dep MATCHES "^km3_drv_")
    message(FATAL_ERROR "驱动 ${KM3_DRV_MODEL} 依赖了兄弟驱动 ${dep}，型号之间只经 km3_driver_api 协同")
  endif()
endforeach()

add_library(km3_drv_${KM3_DRV_MODEL}
  driver/l7p_config.cpp
  driver/l7p_driver.cpp
  driver/l7p_registration.cpp
)
target_include_directories(km3_drv_${KM3_DRV_MODEL} PUBLIC
  ${CMAKE_CURRENT_SOURCE_DIR}/driver
)
target_link_libraries(km3_drv_${KM3_DRV_MODEL} PUBLIC ${KM3_DRV_DEPENDENCIES})
set_target_properties(km3_drv_${KM3_DRV_MODEL} PROPERTIES POSITION_INDEPENDENT_CODE ON)

# 单模块实机台架：直接链本驱动目标，不经过注册表与 Host。
#
# 必须排在 tests 之前：tests/CMakeLists.txt 里也有一份 bench_l7p 定义（供"单独 cmake -S tests"
# 的离线构建用），只是 `if(... AND NOT TARGET bench_l7p)` 守卫。若 tests 先执行，整机构建的
# 台架就会变成链离线测试支撑库（把 HAL 源码重编一遍）的那一份，产物也落在
# <build>/drivers/l7p/tests/ 下，与其它硬件驱动的 <build>/drivers/<型号>/tools/ 不一致。
if(TARGET km3_hal AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tools/bench_l7p.cpp")
  add_subdirectory(tools)
endif()

if(KM3_BUILD_TESTS AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/CMakeLists.txt")
  add_subdirectory(tests)
endif()
