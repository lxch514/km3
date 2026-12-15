cmake_minimum_required(VERSION 3.20)
# Optional model. Only HAL, core types and driver API; no CANopen or sibling model dependency.
set(KM3_DRV_DEPENDENCIES km3_core km3_hal km3_driver_api)
foreach(dep IN LISTS KM3_DRV_DEPENDENCIES)
  if(dep MATCHES "^km3_drv_")
    message(FATAL_ERROR "Sibling model dependency forbidden")
  endif()
endforeach()
add_library(km3_drv_p65max_s
  driver/p65max_s_protocol.cpp
  driver/p65max_s_driver.cpp
  driver/p65max_s_registration.cpp)
target_include_directories(km3_drv_p65max_s PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/driver")
target_link_libraries(km3_drv_p65max_s PUBLIC ${KM3_DRV_DEPENDENCIES})
set_target_properties(km3_drv_p65max_s PROPERTIES POSITION_INDEPENDENT_CODE ON)
if(KM3_BUILD_TESTS)
  add_subdirectory(tests)
endif()
