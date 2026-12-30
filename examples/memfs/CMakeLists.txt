add_executable(ufuse-memfs main.cpp)
target_compile_options(ufuse-memfs PRIVATE -Wall -Wextra)
target_link_libraries(ufuse-memfs PRIVATE ufuse::ufuse)
