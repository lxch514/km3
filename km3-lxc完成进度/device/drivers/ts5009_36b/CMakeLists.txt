cmake_minimum_required(VERSION 3.20)
get_filename_component(KM3_DRV_MODEL "${CMAKE_CURRENT_SOURCE_DIR}" NAME)
add_library(km3_drv_ts5009_36b
  driver/ts5009_36b_protocol.cpp
  driver/ts5009_36b_driver.cpp
  driver/ts5009_36b_controller.cpp)
set_target_properties(km3_drv_ts5009_36b PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_include_directories(km3_drv_ts5009_36b PUBLIC driver)
target_link_libraries(km3_drv_ts5009_36b PUBLIC km3_driver_api)
if(KM3_BUILD_TESTS)
  add_subdirectory(tests)
endif()
