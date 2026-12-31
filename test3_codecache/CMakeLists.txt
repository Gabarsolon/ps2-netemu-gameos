cmake_minimum_required(VERSION 3.20)
project(test3_codecache C)
include(ps3-self)

# The SDK's linker script plus one segment for each area the emulator keeps outside its image.
execute_process(COMMAND ${CMAKE_C_COMPILER} -print-file-name=lv2.ld OUTPUT_VARIABLE SDK_SCRIPT OUTPUT_STRIP_TRAILING_WHITESPACE)
file(READ "${SDK_SCRIPT}" SCRIPT)
set(CODE "FLAGS(0x01 | 0x04 | 0x00400000)")
set(DATA "FLAGS(0x02 | 0x04 | 0x00200000 | 0x00400000)")
string(REPLACE "	hdr_tls		PT_TLS" "	hdr_ee PT_LOAD ${CODE};
	hdr_vu PT_LOAD ${CODE};
	hdr_vudata PT_LOAD ${DATA};
	hdr_lut PT_LOAD ${DATA};
	hdr_romlut PT_LOAD ${DATA};
	hdr_tls		PT_TLS" SCRIPT "${SCRIPT}")
string(REPLACE ". = ALIGN(256M);" ". = ALIGN(64K);" SCRIPT "${SCRIPT}")
set(AREAS "")
macro(area NAME HEADER ADDRESS SIZE)
  # 128 bytes in the file, the rest of the segment is only a size
  string(APPEND AREAS "	. = ${ADDRESS};
	.${NAME}.head : { KEEP(*(.${NAME}.head)) } :${HEADER}
	.${NAME} (NOLOAD) : { . = . + ${SIZE} - 128; } :${HEADER}\n")
endmacro()
area(ee_cache hdr_ee 0x10000000 48M)
area(vu_cache hdr_vu 0x18000000 4M)
area(vu_data hdr_vudata 0x1c000000 4M)
area(ee_lut hdr_lut 0x04000000 32M)
area(rom_lut hdr_romlut 0x13c00000 4M)
string(REPLACE "	/* Stabs debugging sections.  */" "${AREAS}
	/* Stabs debugging sections.  */" SCRIPT "${SCRIPT}")
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/areas.ld" "${SCRIPT}")

add_executable(test3_codecache source/main.c)
set_target_properties(test3_codecache PROPERTIES C_STANDARD 11)
target_compile_options(test3_codecache PRIVATE -O2 -Wall)
target_link_options(test3_codecache PRIVATE "SHELL:-T ${CMAKE_CURRENT_BINARY_DIR}/areas.ld")
target_link_libraries(test3_codecache PRIVATE io sysutil sysmodule sysfs rt lv2)
ps3_add_self(test3_codecache OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/out")
