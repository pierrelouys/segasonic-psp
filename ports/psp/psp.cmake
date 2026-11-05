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
target_compile_definitions(s32runtime PUBLIC S32_NO_SPRITE_ARRAY)
target_compile_definitions(sonic_data PUBLIC S32_NO_SPRITE_ARRAY)
target_compile_definitions(sonic_game_console PUBLIC S32_NO_SPRITE_ARRAY)

add_executable(SegaSonic ports/sdl2/main.c ports/sdl2/settings.c ports/sdl2/actions.c ports/psp/audio.c ports/psp/renderer_queue.c ports/psp/video.c ports/psp/presentation.c ports/psp/pacing.c)
set(S32_PSP_PRESENT_FPS "30" CACHE STRING "PSP presentation rate (30 or 60; emulation remains at 60 Hz)")
set_property(CACHE S32_PSP_PRESENT_FPS PROPERTY STRINGS 30 60)
if(NOT S32_PSP_PRESENT_FPS STREQUAL "30" AND NOT S32_PSP_PRESENT_FPS STREQUAL "60")
    message(FATAL_ERROR "S32_PSP_PRESENT_FPS must be 30 or 60")
endif()
target_compile_definitions(SegaSonic PRIVATE
    S32_NO_SPRITE_ARRAY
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
