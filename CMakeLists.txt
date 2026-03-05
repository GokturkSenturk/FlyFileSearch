cmake_minimum_required(VERSION 3.10)
project(FlyFileSearch)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# 1. Define ImGui Vendor Directory
set(IMGUI_DIR ${CMAKE_SOURCE_DIR}/vendor/imgui)

# 2. Specify ImGui Source Files (Core, Win32, and DirectX 11 Backends)
set(IMGUI_SOURCES
    ${IMGUI_DIR}/imgui.cpp
    ${IMGUI_DIR}/imgui_draw.cpp
    ${IMGUI_DIR}/imgui_tables.cpp
    ${IMGUI_DIR}/imgui_widgets.cpp
    ${IMGUI_DIR}/backends/imgui_impl_win32.cpp
    ${IMGUI_DIR}/backends/imgui_impl_dx11.cpp
)

# 3. Define Executable Target (WIN32 flag enforces GUI subsystem)
add_executable(FlyFileSearch WIN32 
    src/main.cpp 
    src/engine/Scanner.cpp
    ${IMGUI_SOURCES} 
    app.rc
)

# 4. Configure Linker Properties: Enforce UAC Administrator Privileges & Define Entry Point
set_target_properties(FlyFileSearch PROPERTIES LINK_FLAGS "/ENTRY:mainCRTStartup /MANIFESTUAC:\"level='requireAdministrator' uiAccess='false'\"")

# 5. Configure Target Include Directories
target_include_directories(FlyFileSearch PRIVATE 
    include
    ${IMGUI_DIR}
    ${IMGUI_DIR}/backends
)

# 6. Link System and Graphics Libraries
target_link_libraries(FlyFileSearch PRIVATE d3d11 d3dcompiler)