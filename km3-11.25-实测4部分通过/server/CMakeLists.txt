cmake_minimum_required(VERSION 3.20)
project(km3_server VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Debug CACHE STRING "" FORCE)
endif()

add_compile_options(-Wall -Wextra -Wpedantic -Wshadow -Wconversion)

# ASan+UBSan 与 TSan 互斥，必须二选一（同时开启会导致 cc1plus 报 incompatible）。
# 开发规范 §3.3 要求 CI 两遍都跑，所以这里做成可切换选项而非写死。
set(KM3_SANITIZER "address" CACHE STRING "Sanitizer: address | thread | none")
set_property(CACHE KM3_SANITIZER PROPERTY STRINGS address thread none)

if(KM3_SANITIZER STREQUAL "address")
  add_compile_options(-g -O0 -fsanitize=address,undefined -fno-omit-frame-pointer)
  add_link_options(-fsanitize=address,undefined)
elseif(KM3_SANITIZER STREQUAL "thread")
  add_compile_options(-g -O1 -fsanitize=thread -fno-omit-frame-pointer)
  add_link_options(-fsanitize=thread)
elseif(KM3_SANITIZER STREQUAL "none")
  if(CMAKE_BUILD_TYPE STREQUAL "Debug")
    add_compile_options(-g -O0)
  else()
    add_compile_options(-O2)
  endif()
else()
  message(FATAL_ERROR "Unsupported KM3_SANITIZER: ${KM3_SANITIZER}")
endif()

option(KM3_BUILD_TESTS "Build unit tests" ON)

# Required protocol, transport, crypto and DB dependencies must resolve at configuration time.
include(${CMAKE_CURRENT_SOURCE_DIR}/../common/cmake/Km3Dependencies.cmake)
km3_find_boost_headers()
find_package(nlohmann_json QUIET)
find_package(PostgreSQL QUIET)
# libpqxx 6.4.5 loses PGresult if encoding detection throws before its RAII
# wrapper exists. Use the reviewed same-version patch for every release and
# sanitizer build; an explicit prefix never falls back to the system library.
set(KM3_PQXX_PREFIX "" CACHE PATH "Reviewed libpqxx 6.4.5 RAII-patched static installation")
if(NOT KM3_PQXX_PREFIX)
  message(FATAL_ERROR "KM3_PQXX_PREFIX is required; run bash tools/build_pqxx_compat.sh --build --prefix <new-owned-absolute-prefix> --sanitizer ${KM3_SANITIZER}, then configure with -DKM3_PQXX_PREFIX=<prefix>")
endif()
foreach(required IN ITEMS include/pqxx/version.hxx lib/libpqxx.a manifest.json)
  if(NOT EXISTS "${KM3_PQXX_PREFIX}/${required}")
    message(FATAL_ERROR "Incomplete KM3_PQXX_PREFIX: missing ${required}")
  endif()
endforeach()
file(READ "${KM3_PQXX_PREFIX}/manifest.json" pqxx_manifest)
string(JSON pqxx_schema GET "${pqxx_manifest}" schema)
string(JSON pqxx_version GET "${pqxx_manifest}" version)
string(JSON pqxx_patch GET "${pqxx_manifest}" patch_id)
string(JSON pqxx_sanitizer GET "${pqxx_manifest}" sanitizer)
string(JSON pqxx_archive_sha256 GET "${pqxx_manifest}" archive_sha256)
file(SHA256 "${KM3_PQXX_PREFIX}/lib/libpqxx.a" pqxx_actual_sha256)
if(NOT pqxx_schema EQUAL 1 OR NOT pqxx_version STREQUAL "6.4.5" OR
   NOT pqxx_patch STREQUAL "pgresult-encoding-raii-1" OR
   NOT pqxx_sanitizer STREQUAL KM3_SANITIZER OR
   NOT pqxx_actual_sha256 STREQUAL pqxx_archive_sha256)
  message(FATAL_ERROR "KM3_PQXX_PREFIX manifest, sanitizer, patch or archive hash mismatch")
endif()
km3_pkg_dependency(km3_libpq KM3_LIBPQ libpq)
add_library(km3_pqxx STATIC IMPORTED GLOBAL)
set_target_properties(km3_pqxx PROPERTIES
  IMPORTED_LOCATION "${KM3_PQXX_PREFIX}/lib/libpqxx.a"
  INTERFACE_INCLUDE_DIRECTORIES "${KM3_PQXX_PREFIX}/include"
  INTERFACE_LINK_LIBRARIES "km3_libpq;Threads::Threads")
set(libpqxx_FOUND TRUE)
message(STATUS "km3 patched libpqxx: ${KM3_PQXX_PREFIX} (${pqxx_actual_sha256})")
find_package(spdlog QUIET)
find_package(fmt QUIET)
if(CMAKE_CROSSCOMPILING)
  km3_pkg_dependency(OpenSSL::Crypto KM3_CRYPTO libcrypto)
  km3_pkg_dependency(OpenSSL::SSL KM3_SSL libssl)
  km3_require_compiler_header("openssl/evp.h" KM3_COMPILER_HAS_OPENSSL)
  set(OpenSSL_FOUND TRUE)
else()
  find_package(OpenSSL REQUIRED)
endif()
km3_find_protobuf()
find_package(Threads REQUIRED)

if(KM3_BUILD_TESTS)
  enable_testing()
endif()
add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../common ${CMAKE_CURRENT_BINARY_DIR}/common)

add_library(km3_server_lib
  src/permission.cpp
  src/config.cpp
  src/database_pool.cpp
  src/migrations.cpp
  src/storage.cpp
  src/auth.cpp
  src/command_service.cpp
  src/device_service.cpp
  src/application.cpp
  src/cli.cpp
  src/runtime.cpp
)
target_include_directories(km3_server_lib PUBLIC include)
target_link_libraries(km3_server_lib PUBLIC km3_common km3_security Threads::Threads
  km3_pqxx km3_boost_headers nlohmann_json::nlohmann_json OpenSSL::Crypto)

add_executable(km3-server src/main.cpp)
target_link_libraries(km3-server PRIVATE km3_server_lib)

if(Boost_FOUND)
  target_link_libraries(km3-server PRIVATE km3_boost_headers)
  target_compile_definitions(km3-server PRIVATE KM3_HAVE_BOOST=1)
else()
  message(STATUS "km3: Boost not found -> server link layer stays stubbed "
                 "(install libboost-all-dev)")
endif()

if(nlohmann_json_FOUND)
  target_link_libraries(km3-server PRIVATE nlohmann_json::nlohmann_json)
  target_compile_definitions(km3-server PRIVATE KM3_HAVE_JSON=1)
endif()

if(libpqxx_FOUND)
  target_link_libraries(km3-server PRIVATE km3_pqxx)
  target_compile_definitions(km3-server PRIVATE KM3_HAVE_PQXX=1)
elseif(PostgreSQL_FOUND)
  target_link_libraries(km3-server PRIVATE PostgreSQL::PostgreSQL)
  target_compile_definitions(km3-server PRIVATE KM3_HAVE_LIBPQ=1)
else()
  message(STATUS "km3: no PostgreSQL client found -> storage layer stubbed "
                 "(install libpq-dev libpqxx-dev)")
endif()

if(spdlog_FOUND)
  target_link_libraries(km3-server PRIVATE spdlog::spdlog)
  target_compile_definitions(km3-server PRIVATE KM3_HAVE_SPDLOG=1)
endif()

if(OpenSSL_FOUND)
  target_link_libraries(km3-server PRIVATE OpenSSL::SSL OpenSSL::Crypto)
  target_compile_definitions(km3-server PRIVATE KM3_HAVE_OPENSSL=1)
endif()

if(KM3_BUILD_TESTS)
  enable_testing()
  add_executable(test_permissions tests/test_permissions.cpp)
  target_include_directories(test_permissions PRIVATE tests)
  target_link_libraries(test_permissions PRIVATE km3_server_lib)
  add_test(NAME permissions COMMAND test_permissions)
  foreach(test_name IN ITEMS transport server_config storage application auth command_service)
    add_executable(test_${test_name} tests/test_${test_name}.cpp)
    target_include_directories(test_${test_name} PRIVATE tests)
    target_link_libraries(test_${test_name} PRIVATE km3_server_lib)
    add_test(NAME ${test_name} COMMAND test_${test_name})
    set_tests_properties(${test_name} PROPERTIES TIMEOUT 60)
  endforeach()
  find_package(Python3 REQUIRED COMPONENTS Interpreter)
  add_test(NAME server_process COMMAND ${Python3_EXECUTABLE}
    "${CMAKE_CURRENT_SOURCE_DIR}/../tools/testing/verify_server_framework.py"
    --binary $<TARGET_FILE:km3-server> --output "${CMAKE_CURRENT_BINARY_DIR}/process-evidence")
  set_tests_properties(server_process PROPERTIES TIMEOUT 30)
  option(KM3_TEST_POSTGRES "Enable real PostgreSQL integration tests (requires explicit test DB)" OFF)
  if(KM3_TEST_POSTGRES)
    add_executable(test_storage_postgres tests/test_storage_postgres.cpp)
    target_include_directories(test_storage_postgres PRIVATE tests)
    target_link_libraries(test_storage_postgres PRIVATE km3_server_lib)
    add_test(NAME storage_postgres COMMAND test_storage_postgres)
    add_executable(test_application_postgres tests/test_application_postgres.cpp)
    target_include_directories(test_application_postgres PRIVATE tests)
    target_link_libraries(test_application_postgres PRIVATE km3_server_lib)
    add_test(NAME application_postgres COMMAND test_application_postgres)
    set_tests_properties(storage_postgres application_postgres PROPERTIES TIMEOUT 180
      WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/.."
      ENVIRONMENT "KM3_TEST_PG_ENABLE=1")
    set(KM3_TEST_DEVICE_BUILD_DIR "" CACHE PATH "Accepted M2 host mock binaries for actual C-path interoperability")
    set(KM3_DEVICE_FIXTURE_ARGS "")
    if(KM3_TEST_DEVICE_BUILD_DIR)
      list(APPEND KM3_DEVICE_FIXTURE_ARGS --device-build-dir "${KM3_TEST_DEVICE_BUILD_DIR}")
    endif()
    add_test(NAME server_process_postgres COMMAND ${Python3_EXECUTABLE}
      "${CMAKE_CURRENT_SOURCE_DIR}/../tools/testing/verify_server_framework.py"
      --binary $<TARGET_FILE:km3-server> --postgres ${KM3_DEVICE_FIXTURE_ARGS}
      --output "${CMAKE_CURRENT_BINARY_DIR}/postgres-process-evidence")
    set_tests_properties(server_process_postgres PROPERTIES TIMEOUT 120)
  endif()
endif()

message(STATUS "km3 server configuration:")
message(STATUS "  build type : ${CMAKE_BUILD_TYPE}")
message(STATUS "  boost      : ${Boost_FOUND}")
message(STATUS "  nlohmann   : ${nlohmann_json_FOUND}")
message(STATUS "  pqxx       : ${libpqxx_FOUND}")
message(STATUS "  spdlog     : ${spdlog_FOUND}")
message(STATUS "  openssl    : ${OpenSSL_FOUND}")
