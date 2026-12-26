cmake_minimum_required(VERSION 3.16)
project(oxygenkwm VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

find_package(PkgConfig REQUIRED)
find_package(OpenGL REQUIRED COMPONENTS OpenGL GLX)
pkg_check_modules(DEPS REQUIRED
    gl
    x11
    x11-xcb
    xcb
    xcb-composite
    xcb-damage
    xcb-xfixes
    xfixes
    xext
    xrandr
    pangocairo
)

add_executable(oxygenkwm compositor.cpp)
target_include_directories(oxygenkwm PRIVATE ${DEPS_INCLUDE_DIRS})
target_link_libraries(oxygenkwm PRIVATE ${DEPS_LIBRARIES} OpenGL::GL)
target_compile_options(oxygenkwm PRIVATE -O3 -DNDEBUG -ffunction-sections -fdata-sections -Wall -Wextra)
target_link_options(oxygenkwm PRIVATE -Wl,--gc-sections,--as-needed,-O1)

install(TARGETS oxygenkwm RUNTIME DESTINATION bin)
