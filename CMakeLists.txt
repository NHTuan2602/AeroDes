cmake_minimum_required(VERSION 3.20)
project(AeroDes VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT WIN32)
    message(FATAL_ERROR "AeroDes targets Windows x64 (DXGI + Media Foundation + Direct3D 11).")
endif()

add_compile_definitions(
    WIN32_LEAN_AND_MEAN
    NOMINMAX
    UNICODE
    _UNICODE
    _WIN32_WINNT=0x0A00
)

if(MSVC)
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
    add_compile_options(/W4 /MP /EHsc /utf-8)
endif()

set(COMMON_SOURCES
    src/common/guids.cpp
    src/common/crypto.cpp
    src/common/net.cpp
    src/common/d3d_utils.cpp
)

set(COMMON_LIBS
    ws2_32
    bcrypt
    d3d11
    dxgi
    mfplat
    mfuuid
    mf
    wmcodecdspuuid
    ole32
    winmm
)

add_executable(AeroDesHost
    ${COMMON_SOURCES}
    src/host/capture.cpp
    src/host/encoder.cpp
    src/host/input_injector.cpp
    src/host/main.cpp
)
target_include_directories(AeroDesHost PRIVATE src)
target_link_libraries(AeroDesHost PRIVATE ${COMMON_LIBS} user32)

add_executable(AeroDesClient WIN32
    ${COMMON_SOURCES}
    src/client/decoder.cpp
    src/client/renderer.cpp
    src/client/main.cpp
)
target_include_directories(AeroDesClient PRIVATE src)
target_link_libraries(AeroDesClient PRIVATE ${COMMON_LIBS} user32 gdi32 shell32 comctl32 dwmapi)
