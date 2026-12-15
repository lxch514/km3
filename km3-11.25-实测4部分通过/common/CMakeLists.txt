# 设备端与服务器端共用的基础层：错误码、结果类型、协议生成代码。
# 放进共享库的理由见 docs/架构设计/系统总体架构.md §4.2：
# 三端行为一致性的主要手段是共用同一份定义，而不是各写一遍。
add_library(km3_common
  src/error_code.cpp
)
target_include_directories(km3_common PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_compile_features(km3_common PUBLIC cxx_std_17)

# Security is a separate non-RT link boundary. km3_common must never depend on
# this target: km3_core/RT primitives only depend on km3_common.
include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/Km3Dependencies.cmake)
km3_pkg_dependency(km3_sodium KM3_SODIUM libsodium)
km3_require_compiler_header("sodium.h" KM3_COMPILER_HAS_SODIUM)
if(NOT TARGET nlohmann_json::nlohmann_json)
  km3_require_compiler_header("nlohmann/json.hpp" KM3_COMPILER_HAS_JSON)
  add_library(km3_security_json INTERFACE)
  add_library(nlohmann_json::nlohmann_json ALIAS km3_security_json)
endif()
add_library(km3_security src/security.cpp src/json_protocol.cpp)
target_include_directories(km3_security PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_compile_features(km3_security PUBLIC cxx_std_17)
target_link_libraries(km3_security PUBLIC
  km3_common OpenSSL::Crypto km3_sodium nlohmann_json::nlohmann_json)

if(KM3_BUILD_TESTS)
  add_executable(test_security tests/test_security.cpp)
  target_link_libraries(test_security PRIVATE km3_security)
  target_compile_definitions(test_security PRIVATE
    KM3_SECURITY_VECTORS_PATH="${CMAKE_CURRENT_SOURCE_DIR}/test_vectors/security-v1.json")
  add_test(NAME security COMMAND test_security)
endif()
