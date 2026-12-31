cmake_minimum_required(VERSION 3.20)
project(test4_spumap C)
include(ps3-self)

add_executable(test4_spumap source/main.c)
set_target_properties(test4_spumap PROPERTIES C_STANDARD 11)
target_compile_options(test4_spumap PRIVATE -O2 -Wall)
target_link_libraries(test4_spumap PRIVATE io sysutil sysmodule sysfs rt lv2)
ps3_add_self(test4_spumap OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/out")
