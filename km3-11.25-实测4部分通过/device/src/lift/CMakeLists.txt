# Shared non-RT bus primitives. Keep bench/runtime and SDK dependencies outside.
get_filename_component(_km3_lift_device_root "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
get_filename_component(_km3_lift_repo_root "${_km3_lift_device_root}/.." ABSOLUTE)
add_library(km3_lift_bus STATIC multi_bus.cpp multi_joint_bus.cpp multi_p65.cpp)
set_target_properties(km3_lift_bus PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_compile_features(km3_lift_bus PUBLIC cxx_std_17)
target_include_directories(km3_lift_bus PUBLIC
  "${_km3_lift_device_root}/include" "${_km3_lift_repo_root}/common/include"
  # MultiP65Slots uses the native P65 protocol and CarryPermit contract.
  "${_km3_lift_device_root}/drivers/p65max_s/driver")
target_compile_options(km3_lift_bus PRIVATE -Wall -Wextra -Wpedantic)
if(TARGET km3_core AND TARGET km3_drv_p65max_s)
  target_link_libraries(km3_lift_bus PUBLIC km3_core km3_drv_p65max_s)
endif()
# The standalone bench still supplies its original clock/native protocol TUs in
# the DSO; it does not construct production model targets or pull in the SDK here.

# Pure typed/native configuration bridge, available only in the root device
# build where both model libraries and the config parser exist. Standalone bench
# keeps its original target graph; headers alone do not link vendor SDK symbols.
if(TARGET km3_config AND TARGET km3_drv_pmp4010 AND TARGET km3_drv_p65max_s)
  add_library(km3_lift_runtime_config STATIC runtime_config.cpp)
  target_compile_features(km3_lift_runtime_config PUBLIC cxx_std_17)
  target_include_directories(km3_lift_runtime_config PUBLIC
    "${_km3_lift_device_root}/include" "${_km3_lift_device_root}/vendor/lys-sdk/include")
  target_link_libraries(km3_lift_runtime_config PUBLIC km3_config km3_drv_pmp4010 km3_drv_p65max_s)
  target_compile_options(km3_lift_runtime_config PRIVATE -Wall -Wextra -Wpedantic)
endif()

# Parent-only transport. No helper/SDK or bench dependency, even transitively.
add_library(km3_lift_protocol STATIC ipc_protocol.cpp)
set_target_properties(km3_lift_protocol PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_include_directories(km3_lift_protocol PUBLIC
  "${_km3_lift_device_root}/include" "${_km3_lift_repo_root}/common/include"
  "${_km3_lift_device_root}/vendor/lys-sdk/include")
add_library(km3_lift_ipc STATIC ipc.cpp ipc_trust.cpp)
set_target_properties(km3_lift_ipc PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_compile_features(km3_lift_ipc PUBLIC cxx_std_17)
target_include_directories(km3_lift_ipc PUBLIC
  "${_km3_lift_device_root}/include" "${_km3_lift_repo_root}/common/include"
  "${_km3_lift_device_root}/vendor/lys-sdk/include")
target_link_libraries(km3_lift_ipc PUBLIC Threads::Threads km3_lift_protocol ${CMAKE_DL_LIBS})
if(TARGET km3_core)
  target_link_libraries(km3_lift_ipc PUBLIC km3_core)
endif()
add_library(km3_lift_helper_backend STATIC helper_backend.cpp)
set_target_properties(km3_lift_helper_backend PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_compile_features(km3_lift_helper_backend PUBLIC cxx_std_17)
target_include_directories(km3_lift_helper_backend PUBLIC
  "${_km3_lift_device_root}/include" "${_km3_lift_repo_root}/common/include"
  "${_km3_lift_device_root}/vendor/lys-sdk/include")
target_link_libraries(km3_lift_helper_backend PUBLIC Threads::Threads km3_lift_protocol)
if(TARGET km3_lys)
  target_link_libraries(km3_lift_helper_backend PRIVATE km3_lys)
endif()

if(TARGET km3_lift_runtime_config)
  # Hash the actual shared implementation inputs, not just a protocol-looking
  # constant/git label. Both parent and helper compile the same content identity.
  file(GLOB _lift_identity_files CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/*.cpp" "${CMAKE_CURRENT_SOURCE_DIR}/*.hpp"
    "${_km3_lift_device_root}/include/km3/lift/*.hpp"
    "${_km3_lift_device_root}/include/km3/config.hpp"
    "${_km3_lift_device_root}/src/common/config.cpp"
    "${_km3_lift_device_root}/include/km3/hal/lys_can_device.hpp"
    "${_km3_lift_device_root}/src/hal/lys_*.cpp"
    "${_km3_lift_device_root}/vendor/lys-sdk/lib/liblyscan.so"
    "${CMAKE_CURRENT_SOURCE_DIR}/CMakeLists.txt")
  list(SORT _lift_identity_files)
  set(_lift_identity_material
    "${CMAKE_CXX_COMPILER_ID}|${CMAKE_CXX_COMPILER_VERSION}|${CMAKE_SYSTEM_PROCESSOR}|${CMAKE_BUILD_TYPE}|${KM3_SANITIZER}|${CMAKE_CXX_FLAGS}|${CMAKE_CXX_FLAGS_DEBUG}|${CMAKE_CXX_FLAGS_RELEASE}")
  foreach(_source IN LISTS _lift_identity_files)
    file(SHA256 "${_source}" _digest)
    string(APPEND _lift_identity_material "${_digest}")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_source}")
  endforeach()
  string(SHA256 _lift_build_identity "${_lift_identity_material}")
  target_compile_definitions(km3_lift_protocol PUBLIC
    KM3_LIFT_BUILD_IDENTITY="${_lift_build_identity}")
  add_library(km3_lift_runtime STATIC runtime.cpp binding.cpp owner.cpp)
  target_link_libraries(km3_lift_runtime PUBLIC km3_lift_runtime_config km3_lift_ipc km3_lift_bus)
  add_executable(km3-lift-runtime-helper production_helper.cpp ipc_trust.cpp)
  target_link_libraries(km3-lift-runtime-helper PRIVATE km3_lift_helper_backend km3_core ${CMAKE_DL_LIBS})
  # No build-tree library search directories in the production executable.
  set_target_properties(km3-lift-runtime-helper PROPERTIES
    BUILD_WITH_INSTALL_RPATH TRUE INSTALL_RPATH "$ORIGIN" INSTALL_RPATH_USE_LINK_PATH FALSE)
  target_link_options(km3-lift-runtime-helper PRIVATE -Wl,-z,now -Wl,-z,origin)
  install(TARGETS km3-lift-runtime-helper RUNTIME DESTINATION .)
  if(CMAKE_SYSTEM_PROCESSOR MATCHES "^(aarch64|arm64)$")
    install(FILES "${_km3_lift_device_root}/vendor/lys-sdk/lib/liblyscan.so" DESTINATION .)
  endif()
endif()

if(TARGET km3_lift_runtime AND KM3_BUILD_TESTS)
  foreach(_foundation runtime adapter)
    add_executable(test_lift_${_foundation} "${_km3_lift_device_root}/tests/test_lift_${_foundation}.cpp")
    target_include_directories(test_lift_${_foundation} PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
    target_link_libraries(test_lift_${_foundation} PRIVATE km3_lift_runtime km3_driver_host)
    target_compile_definitions(test_lift_${_foundation} PRIVATE KM3_REPO_ROOT="${_km3_lift_repo_root}")
    add_test(NAME lift_${_foundation} COMMAND test_lift_${_foundation})
    set_tests_properties(lift_${_foundation} PROPERTIES TIMEOUT 30)
  endforeach()
  foreach(_call poll send recv pthread_mutex_lock nanosleep waitpid readlink open)
    target_link_options(test_lift_runtime PRIVATE "-Wl,--wrap=${_call}")
  endforeach()
  add_executable(km3-lift-test-helper "${_km3_lift_device_root}/tests/lift_test_helper.cpp" production_helper.cpp)
  target_compile_definitions(km3-lift-test-helper PRIVATE KM3_LIFT_NO_PRODUCTION_MAIN=1)
  target_include_directories(km3-lift-test-helper PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
  target_link_libraries(km3-lift-test-helper PRIVATE km3_lift_helper_backend km3_core)
  foreach(_name factory ipc)
    add_executable(test_lift_${_name} "${_km3_lift_device_root}/tests/test_lift_${_name}.cpp")
    target_include_directories(test_lift_${_name} PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
    target_link_libraries(test_lift_${_name} PRIVATE km3_lift_runtime)
    target_compile_definitions(test_lift_${_name} PRIVATE KM3_REPO_ROOT="${_km3_lift_repo_root}")
    add_test(NAME lift_${_name} COMMAND test_lift_${_name} $<TARGET_FILE:km3-lift-test-helper>
      "${CMAKE_CURRENT_BINARY_DIR}/test-${_name}-evidence")
    set_tests_properties(lift_${_name} PROPERTIES TIMEOUT 30)
    if(_name STREQUAL "ipc")
      add_dependencies(test_lift_ipc km3-lift-runtime-helper)
    endif()
    if(_name STREQUAL "factory")
      foreach(_call poll send recv pthread_mutex_lock nanosleep waitpid readlink open
        _ZNSt10filesystem16weakly_canonicalERKNS_7__cxx114pathERSt10error_code)
        target_link_options(test_lift_factory PRIVATE "-Wl,--wrap=${_call}")
      endforeach()
    endif()
  endforeach()
endif()
