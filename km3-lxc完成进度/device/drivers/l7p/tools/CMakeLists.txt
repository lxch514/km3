# 单模块实机台架：不经过注册表与 Host，直接链驱动目标。
# bench_serial_port.cpp 是台架私有的串口实现，不设内核 485 方向控制。
if(NOT TARGET bench_l7p)
  add_executable(bench_l7p bench_l7p.cpp bench_l7p_session.cpp bench_serial_port.cpp)
  target_link_libraries(bench_l7p PRIVATE km3_drv_l7p)
endif()
