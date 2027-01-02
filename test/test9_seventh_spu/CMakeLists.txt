cmake_minimum_required(VERSION 3.20)
project(test9_seventh_spu C ASM)
include(ps3-self)

set(PORT ${CMAKE_CURRENT_SOURCE_DIR}/../../port/source)
add_executable(test9_seventh_spu source/main.c ${PORT}/lend.c ${PORT}/lend.S)
target_include_directories(test9_seventh_spu PRIVATE ${PORT})
set_target_properties(test9_seventh_spu PROPERTIES C_STANDARD 11)
target_compile_options(test9_seventh_spu PRIVATE -O2 -Wall)
target_link_libraries(test9_seventh_spu PRIVATE sysutil sysmodule sysfs rt lv2)
ps3_add_self(test9_seventh_spu OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/out")
if(FILLER)                                  # -DFILLER=<file of about 3 MB with random bytes>
  target_compile_definitions(test9_seventh_spu PRIVATE FILLER="${FILLER}")
endif()
