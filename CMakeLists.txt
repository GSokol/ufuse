cmake_minimum_required(VERSION 3.25)
project(ufuse VERSION 0.1.0 LANGUAGES C CXX)

# userver honours a preset standard; it and ufuse must be built with the same one.
set(CMAKE_CXX_STANDARD 23)

option(UFUSE_BUILD_TESTS "Build ufuse tests" ${PROJECT_IS_TOP_LEVEL})

if(NOT TARGET userver::core)
    set(USERVER_FEATURE_TESTSUITE OFF CACHE BOOL "")
    set(USERVER_FEATURE_UTEST ${UFUSE_BUILD_TESTS} CACHE BOOL "")
    list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")
    include(DownloadUserver)
    download_userver(TRY_DIR "${CMAKE_CURRENT_SOURCE_DIR}/third_party/userver" VERSION 3.3 EXCLUDE_FROM_ALL YES)
endif()
userver_setup_environment()

find_package(PkgConfig REQUIRED)
pkg_check_modules(FUSE3 REQUIRED IMPORTED_TARGET fuse3>=3.18)

add_library(ufuse
    src/channel.cpp
    src/dir_page.cpp
    src/dispatcher.cpp
    src/file_system_base.cpp
    src/inode_table.cpp
    src/lowlevel_ops.cpp
    src/reply.cpp
    src/session.cpp
    src/set_attr.cpp
    src/version.cpp
)
add_library(ufuse::ufuse ALIAS ufuse)
target_include_directories(ufuse PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_compile_features(ufuse PUBLIC cxx_std_23)
target_compile_definitions(ufuse PRIVATE "FUSE_USE_VERSION=FUSE_MAKE_VERSION(3,18)")
target_compile_options(ufuse PRIVATE -Wall -Wextra)
target_link_libraries(ufuse PUBLIC userver::core PRIVATE PkgConfig::FUSE3)

if(UFUSE_BUILD_TESTS)
    enable_testing()
    add_executable(ufuse-unittest
        tests/unit/dir_page_test.cpp
        tests/unit/dispatcher_test.cpp
        tests/unit/file_system_base_test.cpp
        tests/unit/inode_table_test.cpp
        tests/unit/reply_test.cpp
        tests/unit/set_attr_test.cpp
        tests/unit/smoke_test.cpp
    )
    # The internal headers, to test what has no public interface.
    target_include_directories(ufuse-unittest PRIVATE src)
    target_compile_definitions(ufuse-unittest PRIVATE "FUSE_USE_VERSION=FUSE_MAKE_VERSION(3,18)")
    target_link_libraries(ufuse-unittest PRIVATE ufuse::ufuse userver::utest PkgConfig::FUSE3)
    add_google_tests(ufuse-unittest)
endif()

if(PROJECT_IS_TOP_LEVEL)
    add_subdirectory(examples/hello)
    add_subdirectory(examples/memfs)
endif()
