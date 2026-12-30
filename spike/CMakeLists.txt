# Milestone 1 spike. Throwaway code: removed at the end of milestone 2.
add_executable(ufuse-spike main.cpp)
target_compile_definitions(ufuse-spike PRIVATE "FUSE_USE_VERSION=FUSE_MAKE_VERSION(3,18)")
target_compile_options(ufuse-spike PRIVATE -Wall -Wextra)
target_link_libraries(ufuse-spike PRIVATE userver::core PkgConfig::FUSE3)
