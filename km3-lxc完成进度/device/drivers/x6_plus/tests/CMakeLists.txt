# 推进风扇 ESC 驱动的离线测试目标。
#
# 复用仓库自带的零依赖测试骨架 device/tests/test_harness.hpp，不引入 GoogleTest。
# 虚拟 CAN 只验证软件逻辑，不产生任何物理证据。
cmake_minimum_required(VERSION 3.20)

add_executable(test_${KM3_DRV_MODEL} test_x6_plus.cpp)
target_include_directories(test_${KM3_DRV_MODEL} PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/../../../tests
)
target_link_libraries(test_${KM3_DRV_MODEL} PRIVATE km3_drv_${KM3_DRV_MODEL})
add_test(NAME ${KM3_DRV_MODEL} COMMAND test_${KM3_DRV_MODEL})
