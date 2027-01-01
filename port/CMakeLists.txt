cmake_minimum_required(VERSION 3.20)
project(port C ASM)
include(ps3-self)

# The emulator fills 0x10000..0x3180000 and 0x4000000..0x1c400000 except for this gap.
execute_process(COMMAND ${CMAKE_C_COMPILER} -print-file-name=lv2.ld OUTPUT_VARIABLE SCRIPT_FILE OUTPUT_STRIP_TRAILING_WHITESPACE)
file(READ "${SCRIPT_FILE}" SCRIPT)
string(REPLACE "= 0x10000)" "= 0x8000000)" SCRIPT "${SCRIPT}")
string(REPLACE "= 0x10000 +" "= 0x8000000 +" SCRIPT "${SCRIPT}")
string(REPLACE "ALIGN(256M)" "ALIGN(1M)" SCRIPT "${SCRIPT}")
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/port.ld" "${SCRIPT}")

add_executable(port source/main.c source/calls.c source/graphics.c source/sched.c source/files.c source/trap.S)
set_target_properties(port PROPERTIES C_STANDARD 11)
target_compile_options(port PRIVATE $<$<COMPILE_LANGUAGE:C>:-O2 -Wall>)
target_link_options(port PRIVATE "SHELL:-T ${CMAKE_CURRENT_BINARY_DIR}/port.ld")
target_link_libraries(port PRIVATE io sysutil sysmodule sysfs rt lv2)
