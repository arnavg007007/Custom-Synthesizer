cmake_minimum_required(VERSION 3.16)
project(PolySynth LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release)
endif()

# --- Platform-independent DSP engine ---
add_library(synth_engine src/synth_engine.cpp)
target_include_directories(synth_engine PUBLIC src)

# --- Offline WAV renderer (any OS) ---
add_executable(render_demo tools/render_demo.cpp)
target_link_libraries(render_demo PRIVATE synth_engine)

# --- Tests (any OS) ---
enable_testing()
add_executable(test_engine tests/test_engine.cpp)
target_link_libraries(test_engine PRIVATE synth_engine)
add_test(NAME engine COMMAND test_engine)

# --- Live synth: Windows keyboard input + PortAudio ---
if(WIN32)
    find_package(portaudio CONFIG QUIET)           # vcpkg / CMake package
    if(TARGET PortAudio::PortAudio)
        set(PORTAUDIO_LIB PortAudio::PortAudio)
    elseif(TARGET portaudio_static)
        set(PORTAUDIO_LIB portaudio_static)
    elseif(TARGET portaudio)
        set(PORTAUDIO_LIB portaudio)
    else()                                          # plain install (e.g. MSYS2)
        find_path(PORTAUDIO_INCLUDE_DIR portaudio.h)
        find_library(PORTAUDIO_LIB NAMES portaudio portaudio_x64)
    endif()

    if(PORTAUDIO_LIB)
        add_executable(polysynth src/main.cpp)
        target_link_libraries(polysynth PRIVATE synth_engine ${PORTAUDIO_LIB})
        if(PORTAUDIO_INCLUDE_DIR)
            target_include_directories(polysynth PRIVATE ${PORTAUDIO_INCLUDE_DIR})
        endif()
    else()
        message(WARNING "PortAudio not found: skipping the live 'polysynth' target.")
    endif()
else()
    message(STATUS "Live 'polysynth' target is Windows-only; building engine, tests and render_demo.")
endif()
