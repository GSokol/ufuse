add_executable(ufuse-hello main.cpp)
target_compile_options(ufuse-hello PRIVATE -Wall -Wextra)
target_link_libraries(ufuse-hello PRIVATE ufuse::ufuse)
