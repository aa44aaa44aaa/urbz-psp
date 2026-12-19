cmake_minimum_required(VERSION 3.16)
project(urbz_psp CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

if(PSP)
    add_executable(urbz_psp
        src/urbz_game.cpp
        src/platform_psp.cpp
    )
    target_link_libraries(urbz_psp PRIVATE
        pspaudio
        pspdisplay
        pspge
        pspctrl
        psprtc
        pspkernel
    )
    create_pbp_file(
        TARGET urbz_psp
        TITLE "Los Urbz: Sims en la Ciudad"
        ICON_PATH "${CMAKE_SOURCE_DIR}/assets/psp_xmb/ICON0.PNG"
        BACKGROUND_PATH "${CMAKE_SOURCE_DIR}/assets/psp_xmb/PIC1.PNG"
        BUILD_PRX
    )
else()
    add_executable(urbz_pc
        src/urbz_game.cpp
        src/platform_win32.cpp
    )
    if(WIN32)
        target_link_libraries(urbz_pc PRIVATE gdi32 user32 winmm)
    endif()
endif()
