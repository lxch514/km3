# Keep the complete runtime TU in the DSO: unreferenced C ABI exports must survive.
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/multi_runtime.cpp")
  add_library(km3_lift_bench_runtime OBJECT multi_runtime.cpp)
  set_target_properties(km3_lift_bench_runtime PROPERTIES POSITION_INDEPENDENT_CODE ON)
  # Preserve the original DSO compilation context, including standalone ARM/SDK
  # definitions and sanitizer options. The source itself remains unchanged.
  target_compile_features(km3_lift_bench_runtime PRIVATE
    $<TARGET_PROPERTY:km3_lift_bench,COMPILE_FEATURES>)
  target_include_directories(km3_lift_bench_runtime PRIVATE
    $<TARGET_PROPERTY:km3_lift_bench,INCLUDE_DIRECTORIES>)
  target_compile_definitions(km3_lift_bench_runtime PRIVATE
    $<TARGET_PROPERTY:km3_lift_bench,COMPILE_DEFINITIONS>)
  target_compile_options(km3_lift_bench_runtime PRIVATE
    $<TARGET_PROPERTY:km3_lift_bench,COMPILE_OPTIONS>)
  target_link_libraries(km3_lift_bench_runtime PRIVATE km3_lift_bus Threads::Threads)
  target_sources(km3_lift_bench PRIVATE $<TARGET_OBJECTS:km3_lift_bench_runtime>)
endif()
foreach(_multi_test transport p65 runtime)
  if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_multi_${_multi_test}.cpp")
    add_executable(test_lift_multi_${_multi_test} "tests/test_multi_${_multi_test}.cpp")
    target_include_directories(test_lift_multi_${_multi_test} PRIVATE "${KM3_DEVICE_ROOT}/tests")
    target_link_libraries(test_lift_multi_${_multi_test} PRIVATE km3_lift_bench Threads::Threads)
    add_test(NAME lift_bench_multi_${_multi_test} COMMAND test_lift_multi_${_multi_test})
  endif()
endforeach()

# Same driver fixture runs against the standalone bench DSO, without hardware.
add_executable(test_lift_p65_driver "${KM3_DEVICE_ROOT}/drivers/p65max_s/tests/test_driver.cpp")
target_include_directories(test_lift_p65_driver PRIVATE "${KM3_DEVICE_ROOT}/tests")
target_link_libraries(test_lift_p65_driver PRIVATE km3_lift_bench Threads::Threads)
add_test(NAME lift_bench_p65_driver COMMAND test_lift_p65_driver)
