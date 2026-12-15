cmake_minimum_required(VERSION 3.20)
add_library(km3_drv_<代号> driver/<代号>_driver.cpp)
target_include_directories(km3_drv_<代号> PUBLIC driver)
target_link_libraries(km3_drv_<代号> PUBLIC km3_driver_api)
