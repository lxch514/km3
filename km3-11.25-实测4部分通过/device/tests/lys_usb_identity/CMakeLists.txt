# Only fake DSOs run on host. No vendor AArch64 DSO or system libusb is linked.
if(CMAKE_SYSTEM_PROCESSOR MATCHES "^(aarch64|arm64)$")
  return()
endif()
add_library(lys_identity_fake_usb SHARED fake_usb.cpp)
set_target_properties(lys_identity_fake_usb PROPERTIES OUTPUT_NAME usb-1.0 SOVERSION 0)
add_library(lys_identity_fake_foreign SHARED foreign.cpp)
target_link_libraries(lys_identity_fake_foreign PRIVATE lys_identity_fake_usb)
add_library(lys_identity_fake_sdk SHARED fake_sdk.cpp)
target_include_directories(lys_identity_fake_sdk PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../../vendor/lys-sdk/include)
target_link_libraries(lys_identity_fake_sdk PRIVATE lys_identity_fake_foreign lys_identity_fake_usb Threads::Threads)
set_target_properties(lys_identity_fake_sdk PROPERTIES OUTPUT_NAME lyscan)
add_library(lys_identity_backend SHARED
  ../../src/hal/lys_can_device.cpp ../../src/hal/lys_usb_identity.cpp
  ../../src/common/clock.cpp ../../tools/lift_bench/isolated_can.cpp test_exports.cpp)
target_include_directories(lys_identity_backend PRIVATE ../../tools/lift_bench ../../drivers/pmp4010/driver)
target_include_directories(lys_identity_backend PUBLIC ../../include ../../vendor/lys-sdk/include ../../../common/include)
target_compile_definitions(lys_identity_backend PRIVATE KM3_WITH_LYS_SDK=1 KM3_LYS_USB_IDENTITY_TEST=1)
target_link_libraries(lys_identity_backend PRIVATE lys_identity_fake_sdk lys_identity_fake_usb ${CMAKE_DL_LIBS} Threads::Threads)
add_executable(test_lys_usb_identity test_usb_identity.cpp)
target_include_directories(test_lys_usb_identity PRIVATE .. ../../tools/lift_bench)
target_link_libraries(test_lys_usb_identity PRIVATE lys_identity_backend lys_identity_fake_sdk lys_identity_fake_foreign lys_identity_fake_usb Threads::Threads)
foreach(target lys_identity_fake_usb lys_identity_fake_foreign lys_identity_fake_sdk lys_identity_backend test_lys_usb_identity)
  target_compile_features(${target} PRIVATE cxx_std_17)
  target_compile_options(${target} PRIVATE -Wall -Wextra -Werror -fno-optimize-sibling-calls)
  set_target_properties(${target} PROPERTIES BUILD_RPATH "$ORIGIN")
endforeach()
add_executable(lys_identity_native_helper ../../tools/lift_bench/can_helper.cpp)
target_include_directories(lys_identity_native_helper PRIVATE ../../tools/lift_bench)
target_compile_definitions(lys_identity_native_helper PRIVATE KM3_LYS_USB_IDENTITY_TEST=1)
target_link_libraries(lys_identity_native_helper PRIVATE lys_identity_backend)
set_target_properties(lys_identity_native_helper PROPERTIES BUILD_RPATH "$ORIGIN")
add_test(NAME lys_usb_identity COMMAND test_lys_usb_identity $<TARGET_FILE:lys_identity_native_helper>)
add_executable(test_lys_usb_preflight_loader preflight_loader.cpp)
target_link_libraries(test_lys_usb_preflight_loader PRIVATE ${CMAKE_DL_LIBS} Threads::Threads)
add_test(NAME lys_usb_identity_early_foreign
  COMMAND test_lys_usb_preflight_loader --early-foreign $<TARGET_FILE:lys_identity_backend>)
add_test(NAME lys_usb_identity_first_prepare_race
  COMMAND test_lys_usb_preflight_loader --first-prepare-race $<TARGET_FILE:lys_identity_backend>)
add_test(NAME lys_usb_identity_sdk_prebound
  COMMAND test_lys_usb_preflight_loader $<TARGET_FILE:lys_identity_fake_sdk> --sdk-local $<TARGET_FILE:lys_identity_backend>)
add_test(NAME lys_usb_identity_preexisting_global_usb
  COMMAND test_lys_usb_preflight_loader $<TARGET_FILE:lys_identity_fake_usb>
    --global $<TARGET_FILE:lys_identity_backend>)
add_library(lys_identity_missing_usb SHARED fake_usb.cpp)
target_compile_definitions(lys_identity_missing_usb PRIVATE KM3_FAKE_USB_MISSING_CONTROL=1)
set_target_properties(lys_identity_missing_usb PROPERTIES OUTPUT_NAME usb-1.0 SOVERSION 0
  LIBRARY_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/missing")
add_test(NAME lys_usb_identity_missing_symbol
  COMMAND ${CMAKE_COMMAND} -E env "LD_LIBRARY_PATH=$<TARGET_FILE_DIR:lys_identity_missing_usb>"
  $<TARGET_FILE:test_lys_usb_preflight_loader> --missing $<TARGET_FILE:lys_identity_backend>)

add_executable(test_lys_shared_usb_identity test_shared_usb_identity.cpp)
target_include_directories(test_lys_shared_usb_identity PRIVATE ..)
target_link_libraries(test_lys_shared_usb_identity PRIVATE lys_identity_backend lys_identity_fake_sdk lys_identity_fake_usb Threads::Threads)
target_compile_features(test_lys_shared_usb_identity PRIVATE cxx_std_17)
target_compile_options(test_lys_shared_usb_identity PRIVATE -Wall -Wextra -Werror -fno-optimize-sibling-calls)
set_target_properties(test_lys_shared_usb_identity PROPERTIES BUILD_RPATH "$ORIGIN")
add_test(NAME lys_shared_usb_identity COMMAND test_lys_shared_usb_identity)
