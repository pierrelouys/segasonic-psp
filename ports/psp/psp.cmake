# Name:        psp.cmake
# Description: the PSP build (pspdev's toolchain): the console game alone, as an EBOOT.PBP
# Version:     0.1.0
# Created:     26-10-2026
# Modified:    03-11-2026
#
# Included by CMakeLists.txt when the toolchain is the PSP's (-DCMAKE_TOOLCHAIN_FILE=$PSPDEV/psp/share/pspdev.cmake).
# The game is the same console build as on a computer. Unmodified SDL2 supplies PSP input,
# events, timing and file helpers; native sceGu/sceDisplay own all video and sceAudio owns sound.
# Picture simulation targets S32_FRAME_RATE; 30 Hz presentation skips only when measured work sustains 60 Hz.
# (SEGASONIC_HANDHELD), the HOME button leaves the menu, it uses one core (no worker threads), and sprites are
# paged (S32_NO_SPRITE_ARRAY:
# runtime/src/sprite_pager.c) because the PSP has 24 MB for the game and the sprite chips alone are 16.
# The four bundled .bin assets live in assets/ beside EBOOT.PBP; tile/sprite payloads use PSP GU texture layouts. The SegaSonic target builds this folder
# directly from the configured ROM set; no intermediate pack is shipped or read at runtime.

target_compile_definitions(sonic_game_console PUBLIC SEGASONIC_HANDHELD SEGASONIC_SYSTEM_EXIT)
target_compile_definitions(s32runtime PUBLIC S32_NO_SPRITE_ARRAY S32_NO_TILE_ARRAY)
target_compile_definitions(sonic_data PUBLIC S32_NO_SPRITE_ARRAY S32_NO_TILE_ARRAY)
target_compile_definitions(sonic_game_console PUBLIC S32_NO_SPRITE_ARRAY S32_NO_TILE_ARRAY)

add_executable(SegaSonic ports/sdl2/main.c ports/sdl2/settings.c ports/sdl2/actions.c ports/psp/audio.c ports/psp/renderer_queue.c ports/psp/video.c ports/psp/presentation.c ports/psp/pacing.c)
set(S32_PSP_PRESENT_FPS "30" CACHE STRING "PSP presentation rate (30 or 60; emulation remains at 60 Hz)")
set_property(CACHE S32_PSP_PRESENT_FPS PROPERTY STRINGS 30 60)
if(NOT S32_PSP_PRESENT_FPS STREQUAL "30" AND NOT S32_PSP_PRESENT_FPS STREQUAL "60")
    message(FATAL_ERROR "S32_PSP_PRESENT_FPS must be 30 or 60")
endif()
target_compile_definitions(SegaSonic PRIVATE
    S32_NO_SPRITE_ARRAY
    S32_NO_TILE_ARRAY
    S32_PSP_PRESENT_FPS=${S32_PSP_PRESENT_FPS})
target_include_directories(SegaSonic PRIVATE ${CMAKE_SOURCE_DIR}/ports/psp)
# SDL2 for the remaining PSP frontend services (pspdev's psp/lib): sdl2-config --cflags --libs
set(SONIC_PSP_SDL2_INCLUDE $ENV{PSPDEV}/psp/include/SDL2)
target_include_directories(SegaSonic PRIVATE ${SONIC_PSP_SDL2_INCLUDE})
target_include_directories(sonic_game_console PRIVATE ${SONIC_PSP_SDL2_INCLUDE})
target_link_libraries(SegaSonic PRIVATE sonic_game_console sonic_data SDL2main SDL2 m GL
	pspvram pspaudio pspvfpu pspdisplay pspgu pspge psphprm pspctrl psppower)

add_dependencies(SegaSonic sonic_psp_assets)

create_pbp_file(
	TARGET SegaSonic
	ICON_PATH ${CMAKE_SOURCE_DIR}/ports/psp/ICON0.PNG
	BACKGROUND_PATH NULL
	PREVIEW_PATH NULL
	TITLE "SegaSonic The Hedgehog"
	BUILD_PRX
	VERSION 01.02)

# The Media Engine (custom firmware) makes the two YM3438's samples while the CPU goes on with the game:
# runtime/src/fm_me.c, README.md. There is no CPU path on the PSP: a game without the ME, or one whose ME does
# not answer, stops with a message.
set(SONIC_PSPDEV "$ENV{PSPDEV}")
find_program(SONIC_XXD xxd)
find_program(SONIC_PSP_BUILD_EXPORTS psp-build-exports HINTS ${SONIC_PSPDEV}/bin)
find_program(SONIC_PSP_PRXGEN psp-prxgen HINTS ${SONIC_PSPDEV}/bin)
find_program(SONIC_PSP_FIXUP psp-fixup-imports HINTS ${SONIC_PSPDEV}/bin)
if(NOT SONIC_XXD OR NOT SONIC_PSP_BUILD_EXPORTS OR NOT SONIC_PSP_PRXGEN OR NOT SONIC_PSP_FIXUP OR NOT SONIC_PSPDEV)
	message(FATAL_ERROR "The Media Engine core needs xxd, psp-build-exports, psp-prxgen, psp-fixup-imports and PSPDEV")
endif()
set(SONIC_ME_SOURCE ${CMAKE_SOURCE_DIR}/third_party/me-core-mapper)
set(SONIC_ME_WORK ${CMAKE_BINARY_DIR}/me-core-build)
set(SONIC_ME_PREFIX ${CMAKE_BINARY_DIR}/me-core-install)
file(GLOB SONIC_ME_FILES CONFIGURE_DEPENDS ${SONIC_ME_SOURCE}/*.c ${SONIC_ME_SOURCE}/*.h
	${SONIC_ME_SOURCE}/*.S ${SONIC_ME_SOURCE}/kernel/* ${SONIC_ME_SOURCE}/CMakeLists.txt)
add_custom_command(
	OUTPUT ${SONIC_ME_PREFIX}/lib/libme-core.a ${SONIC_ME_PREFIX}/lib/libme-core-lib.a
	COMMAND ${CMAKE_COMMAND} -E make_directory ${SONIC_ME_WORK} ${SONIC_ME_PREFIX}/lib
	COMMAND ${CMAKE_COMMAND} -E env PSPDEV=${SONIC_PSPDEV}
		${CMAKE_COMMAND} -S ${SONIC_ME_SOURCE} -B ${SONIC_ME_WORK}
	COMMAND ${CMAKE_COMMAND} -E env PSPDEV=${SONIC_PSPDEV}
		${CMAKE_COMMAND} --build ${SONIC_ME_WORK} --target me-core me-core-lib
	COMMAND ${CMAKE_COMMAND} -E copy ${SONIC_ME_WORK}/libme-core.a ${SONIC_ME_WORK}/libme-core-lib.a
		${SONIC_ME_PREFIX}/lib/
	DEPENDS ${SONIC_ME_FILES}
	COMMENT "Building the Media Engine custom core"
	VERBATIM)
add_custom_target(sonic_me_core_build DEPENDS ${SONIC_ME_PREFIX}/lib/libme-core.a
	${SONIC_ME_PREFIX}/lib/libme-core-lib.a)
add_library(sonic_me_core STATIC IMPORTED GLOBAL)
set_target_properties(sonic_me_core PROPERTIES IMPORTED_LOCATION ${SONIC_ME_PREFIX}/lib/libme-core.a)
add_library(sonic_me_core_lib STATIC IMPORTED GLOBAL)
set_target_properties(sonic_me_core_lib PROPERTIES IMPORTED_LOCATION ${SONIC_ME_PREFIX}/lib/libme-core-lib.a)
add_dependencies(sonic_me_core sonic_me_core_build)
add_dependencies(sonic_me_core_lib sonic_me_core_build)

target_sources(s32runtime PRIVATE ${CMAKE_SOURCE_DIR}/runtime/src/fm_me.c ${CMAKE_SOURCE_DIR}/runtime/src/side_fill.c)
target_compile_definitions(s32runtime PUBLIC S32_FM_ME)
target_include_directories(s32runtime PRIVATE ${CMAKE_SOURCE_DIR}/third_party)
# fm_me.c and the ME headers use the plain `asm` keyword
set_target_properties(s32runtime PROPERTIES C_EXTENSIONS ON)
# what the ME runs: no $gp, and no memcpy/memset the compiler adds of its own
set_source_files_properties(${CMAKE_SOURCE_DIR}/runtime/src/fm_me.c ${CMAKE_SOURCE_DIR}/runtime/src/ym3438.c ${CMAKE_SOURCE_DIR}/runtime/src/rf5c68.c ${CMAKE_SOURCE_DIR}/runtime/src/side_fill.c
	PROPERTIES COMPILE_OPTIONS "-G0;-fno-tree-loop-distribute-patterns")

# The Z80 runs on the ME too (runtime/src/sound_cpu.c: the decompiled sound program, the Z80's side of the board and the
# chips' control side): everything it runs is built the way the ME's code is - no $gp-relative data, no library calls
# of the compiler's own
file(GLOB S32_ME_Z80_SOURCES ${CMAKE_SOURCE_DIR}/src/sound/*.c)
set_source_files_properties(${CMAKE_SOURCE_DIR}/runtime/src/sound.c ${CMAKE_SOURCE_DIR}/runtime/src/sound_chips.c
	${CMAKE_SOURCE_DIR}/runtime/src/sound_cpu.c ${S32_ME_Z80_SOURCES}
	PROPERTIES COMPILE_OPTIONS "-G0;-fno-tree-loop-distribute-patterns")
add_dependencies(s32runtime sonic_me_core_build)
# (me-core before me-core-lib: the first calls the second)
target_link_libraries(s32runtime PUBLIC sonic_me_core sonic_me_core_lib)

# Speed: the hot paths are integer loops; PSP's gcc at -O2 leaves unrolling/inlining on the table.
foreach(t s32runtime sonic_data sonic_game_console SegaSonic)
	if(TARGET ${t})
		target_compile_options(${t} PRIVATE -O3 -funroll-loops -fno-math-errno -fomit-frame-pointer -fno-stack-protector)
	endif()
endforeach()
