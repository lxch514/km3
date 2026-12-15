# 推进风扇 ESC 单模块台架：一个可执行程序，直接链本驱动目标。
#
# 用途：整机注册表/传输工厂还没接通时，把驱动本体（Submit / RequestStop / ReadSnapshot /
# 接收分发）跑到真实 CAN 上，与整机同一条代码路径。链路置位仍由人执行，台架不做 ip link set。
add_executable(bench_x6_plus bench_x6_plus.cpp)
target_include_directories(bench_x6_plus PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/../driver
)
target_link_libraries(bench_x6_plus PRIVATE
  km3_drv_${KM3_DRV_MODEL}
  km3_hal
)
