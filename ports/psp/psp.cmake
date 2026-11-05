# Name:        psp.cmake
# Description: the PSP build (pspdev's toolchain): the console game alone, as an EBOOT.PBP
# Version:     0.1.0
# Created:     26-10-2026
# Modified:    01-11-2026
#
# Included by CMakeLists.txt when the toolchain is the PSP's (-DCMAKE_TOOLCHAIN_FILE=$PSPDEV/psp/share/pspdev.cmake).
# The game is the same console build as on a computer. SDL2 still supplies the PSP frontend's video, input,
# timing and file helpers; sound output is native sceAudio (pspaudio). The picture is fixed
# (SEGASONIC_HANDHELD), the HOME button leaves the menu, it uses one core (no worker threads), and sprites are
# paged (S32_NO_SPRITE_ARRAY:
# runtime/src/sprite_pager.c) because the PSP has 24 MB for the game and the sprite chips alone are 16.
# The four bundled .bin assets live in assets/ beside EBOOT.PBP; tile/sprite payloads use PSP GU texture layouts. The SegaSonic target builds this folder
# directly from the configured ROM set; no intermediate pack is shipped or read at runtime.

target_compile_definitions(sonic_game_console PUBLIC SEGASONIC_HANDHELD SEGASONIC_SYSTEM_EXIT)
target_compile_definitions(s32runtime PUBLIC S32_NO_SPRITE_ARRAY)
target_compile_definitions(sonic_data PUBLIC S32_NO_SPRITE_ARRAY)
target_compile_definitions(sonic_game_console PUBLIC S32_NO_SPRITE_ARRAY)

add_executable(SegaSonic ports/sdl2/main.c ports/sdl2/settings.c ports/sdl2/actions.c ports/psp/audio.c)
target_compile_definitions(SegaSonic PRIVATE S32_NO_SPRITE_ARRAY)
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
