add_executable(test_p65max_s test_driver.cpp)
target_include_directories(test_p65max_s PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../../../tests")
target_link_libraries(test_p65max_s PRIVATE km3_drv_p65max_s)
add_test(NAME p65max_s COMMAND test_p65max_s)
