cmake_minimum_required(VERSION 3.20)
project(AudioStream VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(AudioStreamCore STATIC
    src/Guids.cpp
    src/RingBuffer.cpp
    src/AudioConverter.cpp
    src/ConfigStore.cpp
    src/DeviceManager.cpp
    src/AutoConnectManager.cpp
    src/AudioCapture.cpp
    src/AudioRenderer.cpp
)

target_include_directories(AudioStreamCore PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src)

target_compile_definitions(AudioStreamCore PUBLIC
    UNICODE
    _UNICODE
    NOMINMAX
    WIN32_LEAN_AND_MEAN
    _WIN32_WINNT=0x0A00
    NTDDI_VERSION=0x0A00000B
)

if(MSVC)
    target_compile_options(AudioStreamCore PUBLIC /W4 /EHsc /permissive-)
else()
    target_compile_options(AudioStreamCore PUBLIC -Wall -Wextra -Wpedantic)
endif()

target_link_libraries(AudioStreamCore PUBLIC
    ole32
    oleaut32
    uuid
    mmdevapi
    avrt
    propsys
    bthprops
    ksuser
    shlwapi
    shell32
    advapi32
    user32
    gdi32
    comctl32
    dwmapi
)

add_executable(AudioStream WIN32
    src/main.cpp
    src/AppController.cpp
    src/UI.cpp
)

target_link_libraries(AudioStream PRIVATE AudioStreamCore)

if(MSVC)
    target_sources(AudioStream PRIVATE app.manifest)
    set_target_properties(AudioStream PROPERTIES LINK_FLAGS "/MANIFEST:EMBED")
elseif(MINGW)
    target_link_options(AudioStream PRIVATE -municode -mwindows)
endif()

enable_testing()

add_executable(AudioStreamTests
    tests/test_main.cpp
    src/AppController.cpp
    src/UI.cpp
)

target_link_libraries(AudioStreamTests PRIVATE AudioStreamCore)

if(MINGW)
    target_link_options(AudioStreamTests PRIVATE -municode)
endif()

add_test(NAME AudioStreamUnitAndSmokeTests COMMAND AudioStreamTests)
