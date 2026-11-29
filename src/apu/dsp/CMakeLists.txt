# GPL-2.0-or-later backend; linked diagnostic probe, not the playback engine.
add_library(xbox_dsp_interpreter STATIC dsp_exec.c interp/dsp_cpu.c)
target_include_directories(xbox_dsp_interpreter PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
if(MSVC)
    target_compile_definitions(xbox_dsp_interpreter PRIVATE _CRT_SECURE_NO_WARNINGS)
    target_compile_options(xbox_dsp_interpreter PRIVATE /W3)
endif()
