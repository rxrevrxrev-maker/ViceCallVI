cmake_minimum_required(VERSION 3.20)
project(ViceCallVI VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Link MSVC CRT statically (/MT) so the DLL runs on any Windows 10/11 PC
# with no external Visual C++ Redistributable required.
if(MSVC)
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
endif()

# Shared pure catalog, state machine & config library (also used by unit tests)
add_library(vicecall_core STATIC
    src/catalog.cpp
    src/config.cpp
    src/call_state.cpp
)
target_include_directories(vicecall_core PUBLIC src)
if(MSVC)
    target_compile_options(vicecall_core PRIVATE /W4 /O2 /permissive- /utf-8 /EHsc)
endif()

# Dear ImGui v1.91.9b (DX11 + Win32 backends)
set(IMGUI_DIR "${CMAKE_CURRENT_SOURCE_DIR}/third_party/imgui")
add_library(imgui STATIC
    "${IMGUI_DIR}/imgui.cpp"
    "${IMGUI_DIR}/imgui_draw.cpp"
    "${IMGUI_DIR}/imgui_tables.cpp"
    "${IMGUI_DIR}/imgui_widgets.cpp"
    "${IMGUI_DIR}/backends/imgui_impl_win32.cpp"
    "${IMGUI_DIR}/backends/imgui_impl_dx11.cpp"
)
target_include_directories(imgui PUBLIC "${IMGUI_DIR}" "${IMGUI_DIR}/backends")
if(MSVC)
    target_compile_options(imgui PRIVATE /O2 /utf-8 /EHsc)
endif()

# Main injectable mod DLL (drop directly into %LOCALAPPDATA%\VODKA\mods\)
add_library(ViceCallVI SHARED
    src/dllmain.cpp
    src/memory.cpp
    src/game_hooks.cpp
    src/overlay.cpp
)
target_include_directories(ViceCallVI PRIVATE src)
target_compile_definitions(ViceCallVI PRIVATE
    WIN32_LEAN_AND_MEAN
    NOMINMAX
    UNICODE
    _UNICODE
)
target_link_libraries(ViceCallVI PRIVATE
    vicecall_core
    imgui
    d3d11
    dxgi
    dwmapi
    user32
    gdi32
    shell32
)
if(MSVC)
    target_compile_options(ViceCallVI PRIVATE /W4 /O2 /permissive- /utf-8 /EHa)
endif()
set_target_properties(ViceCallVI PROPERTIES
    OUTPUT_NAME "ViceCallVI"
    PREFIX ""
    SUFFIX ".dll"
)

# Standalone unit tests
enable_testing()
add_executable(call_state_tests
    tests/call_state_tests.cpp
)
target_link_libraries(call_state_tests PRIVATE vicecall_core)
if(MSVC)
    target_compile_options(call_state_tests PRIVATE /W4 /O2 /permissive- /utf-8 /EHsc)
endif()
add_test(NAME call_state_tests COMMAND call_state_tests)
