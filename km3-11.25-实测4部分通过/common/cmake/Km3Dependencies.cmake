include_guard(GLOBAL)

find_package(PkgConfig REQUIRED)
include(CheckIncludeFileCXX)
include(CheckCXXSourceCompiles)

# pkg-config is a host executable, but a cross query must only see target .pc
# files. In particular, inherited PKG_CONFIG_PATH must not select x86_64 libs.
if(CMAKE_CROSSCOMPILING)
  if(NOT CMAKE_SYSTEM_PROCESSOR MATCHES "^(aarch64|arm64)$")
    message(FATAL_ERROR "km3 dependency search only defines the aarch64 target layout")
  endif()
  set(KM3_TARGET_PKGCONFIG_DIRS
    "/usr/lib/aarch64-linux-gnu/pkgconfig:/usr/aarch64-linux-gnu/lib/pkgconfig:/usr/share/pkgconfig"
    CACHE STRING "Only target/architecture-independent pkg-config metadata")
  set(ENV{PKG_CONFIG_PATH} "")
  set(ENV{PKG_CONFIG_LIBDIR} "${KM3_TARGET_PKGCONFIG_DIRS}")
  set(ENV{PKG_CONFIG_SYSROOT_DIR} "")
  set(PKG_CONFIG_USE_CMAKE_PREFIX_PATH FALSE)
  message(STATUS "km3 target pkg-config dirs: ${KM3_TARGET_PKGCONFIG_DIRS}")
endif()

# Resolve target libraries only in the directories declared by target metadata.
# Missing development .so links are an error; versioned runtime files are not a
# substitute for installing the matching -dev package.
function(km3_pkg_dependency target prefix module)
  pkg_check_modules(${prefix} REQUIRED "${module}")
  set(link_libraries "${${prefix}_LINK_LIBRARIES}")
  if(CMAKE_CROSSCOMPILING)
    set(link_libraries "")
    foreach(library IN LISTS ${prefix}_LIBRARIES)
      unset(resolved CACHE)
      unset(resolved)
      find_library(resolved NAMES "${library}"
        PATHS ${${prefix}_LIBRARY_DIRS}
        NO_DEFAULT_PATH NO_CMAKE_FIND_ROOT_PATH)
      if(NOT resolved OR NOT resolved MATCHES "/(aarch64-linux-gnu|aarch64)/")
        message(FATAL_ERROR
          "Missing target development library ${library} for ${module}; "
          "install its arm64 -dev package (tools/install-deps.sh --check-arm64). "
          "Host libraries and versioned runtime-only files are not accepted: ${resolved}")
      endif()
      list(APPEND link_libraries "${resolved}")
    endforeach()
  endif()
  if(NOT TARGET ${target})
    add_library(${target} INTERFACE IMPORTED GLOBAL)
  endif()
  set(includes "${${prefix}_INCLUDE_DIRS}")
  # Cross GCC already searches the shared /usr/include as its final system
  # directory. Explicit -I/usr/include would move it before target libc headers.
  if(CMAKE_CROSSCOMPILING)
    list(REMOVE_ITEM includes "/usr/include")
  endif()
  set_target_properties(${target} PROPERTIES
    INTERFACE_INCLUDE_DIRECTORIES "${includes}"
    INTERFACE_COMPILE_OPTIONS "${${prefix}_CFLAGS_OTHER}"
    INTERFACE_LINK_LIBRARIES "${link_libraries}"
    INTERFACE_LINK_OPTIONS "${${prefix}_LDFLAGS_OTHER}")
  set(${prefix}_FOUND TRUE PARENT_SCOPE)
  set(${prefix}_VERSION "${${prefix}_VERSION}" PARENT_SCOPE)
endfunction()

function(km3_require_compiler_header header result)
  check_include_file_cxx("${header}" ${result})
  if(NOT ${result})
    message(FATAL_ERROR "Target compiler cannot include ${header}; install the matching development headers")
  endif()
endfunction()

function(km3_find_protobuf)
  km3_pkg_dependency(protobuf::libprotobuf KM3_PROTOBUF protobuf)
  km3_require_compiler_header("google/protobuf/message.h" KM3_COMPILER_HAS_PROTOBUF)
  # Never execute a target protoc or derive the target library from host protoc.
  find_program(KM3_HOST_PROTOC NAMES protoc NO_CMAKE_FIND_ROOT_PATH REQUIRED)
  execute_process(COMMAND "${KM3_HOST_PROTOC}" --version
    RESULT_VARIABLE protoc_rc OUTPUT_VARIABLE protoc_version
    ERROR_VARIABLE protoc_error OUTPUT_STRIP_TRAILING_WHITESPACE)
  if(NOT protoc_rc EQUAL 0)
    message(FATAL_ERROR "Host protoc is not executable: ${protoc_error}")
  endif()
  string(REGEX REPLACE "^libprotoc " "" protoc_version "${protoc_version}")
  if(NOT protoc_version VERSION_EQUAL KM3_PROTOBUF_VERSION)
    message(FATAL_ERROR
      "Host protoc ${protoc_version} differs from target protobuf ${KM3_PROTOBUF_VERSION}; "
      "provide a matching host KM3_HOST_PROTOC")
  endif()
  if(NOT TARGET protobuf::protoc)
    add_executable(protobuf::protoc IMPORTED GLOBAL)
    set_target_properties(protobuf::protoc PROPERTIES IMPORTED_LOCATION "${KM3_HOST_PROTOC}")
  endif()
  message(STATUS "km3 host protoc: ${KM3_HOST_PROTOC} (${protoc_version}); target protobuf: ${KM3_PROTOBUF_VERSION}")
  set(Protobuf_FOUND TRUE PARENT_SCOPE)
endfunction()

function(km3_find_boost_headers)
  set(CMAKE_REQUIRED_DEFINITIONS -DBOOST_ERROR_CODE_HEADER_ONLY)
  check_cxx_source_compiles(
    "#include <boost/asio.hpp>\n#include <boost/beast/core.hpp>\nint main() { boost::system::error_code ec; return ec.value(); }"
    KM3_COMPILER_HAS_BOOST)
  if(NOT KM3_COMPILER_HAS_BOOST)
    message(FATAL_ERROR "Target compiler cannot include Boost.Asio/Beast headers")
  endif()
  if(NOT TARGET km3_boost_headers)
    add_library(km3_boost_headers INTERFACE IMPORTED GLOBAL)
    set_property(TARGET km3_boost_headers PROPERTY INTERFACE_COMPILE_DEFINITIONS
      BOOST_ERROR_CODE_HEADER_ONLY)
  endif()
  set(Boost_FOUND TRUE PARENT_SCOPE)
endfunction()
