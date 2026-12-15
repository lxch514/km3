# 继电器型号离线测试：伪终端模拟从站，直接驱动真实驱动目标。
# PTY 夹具与测试骨架来自 device/tests，测试体里不出现任何物理串口标识。
add_executable(test_zs_di0_r_10a_10_r_485 test_driver.cpp)
target_include_directories(test_zs_di0_r_10a_10_r_485 PRIVATE ../../../tests)
target_link_libraries(test_zs_di0_r_10a_10_r_485 PRIVATE
  km3_drv_zs_di0_r_10a_10_r_485 km3_hal pthread)
add_test(NAME zs_di0_r_10a_10_r_485 COMMAND test_zs_di0_r_10a_10_r_485)
set_tests_properties(zs_di0_r_10a_10_r_485 PROPERTIES TIMEOUT 120 LABELS "relay;offline;pty")
