# 单模块实机台架：不经过注册表与 Host，直接链驱动目标并使用共享 HAL 串口实现。
if(NOT TARGET bench_relay)
  add_executable(bench_relay bench_relay.cpp)
  target_link_libraries(bench_relay PRIVATE km3_drv_zs_di0_r_10a_10_r_485)
endif()
