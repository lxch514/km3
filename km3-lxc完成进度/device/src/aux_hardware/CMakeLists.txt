# This library owns production endpoint workers. Native model libraries only
# depend on the generic model binding seam, never on each other or this runtime.
add_library(km3_aux_runtime STATIC
  runtime.cpp classic_bus.cpp ts5009_axis.cpp suspension_axis.cpp imu_axis.cpp)
target_link_libraries(km3_aux_runtime PUBLIC km3_config km3_lift_runtime km3_hal PRIVATE
  km3_drv_ts5009_36b km3_drv_im57ec20 km3_drv_wtgahrs02a km3_drv_oid_ei08_tamagawa)
