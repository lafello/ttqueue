cmake_minimum_required(VERSION 3.16)
project(TikTokQueue CXX)
set(CMAKE_CXX_STANDARD 17)

# Build GLFW from the bundled source folder
set(GLFW_BUILD_DOCS     OFF CACHE BOOL "" FORCE)
set(GLFW_BUILD_TESTS    OFF CACHE BOOL "" FORCE)
set(GLFW_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
add_subdirectory(glfw)

find_package(OpenGL REQUIRED)

set(IMGUI_DIR ${CMAKE_SOURCE_DIR}/imgui)

add_executable(TikTokQueue WIN32
    src/main.cpp
    src/VideoPost.cpp
    ${IMGUI_DIR}/imgui.cpp
    ${IMGUI_DIR}/imgui_draw.cpp
    ${IMGUI_DIR}/imgui_tables.cpp
    ${IMGUI_DIR}/imgui_widgets.cpp
    ${IMGUI_DIR}/imgui_impl_glfw.cpp
    ${IMGUI_DIR}/imgui_impl_opengl3.cpp
)

target_include_directories(TikTokQueue PRIVATE
    include
    imgui
    glfw/include
)

target_link_libraries(TikTokQueue PRIVATE
    glfw
    OpenGL::GL
    gdi32 user32 shell32 dwmapi
)
