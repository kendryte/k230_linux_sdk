cmake_minimum_required(VERSION 3.5)

include(FindPkgConfig)
find_package(PkgConfig REQUIRED)
pkg_check_modules(DISPLAY REQUIRED display)
pkg_check_modules(LIBDRM REQUIRED libdrm)

add_library(vvcam_demo_common STATIC
    args.c
    topology.c
    v4l2_preview.c
)
target_include_directories(vvcam_demo_common PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${CMAKE_CURRENT_SOURCE_DIR}/../v4l2-drm/include
    ${CMAKE_CURRENT_SOURCE_DIR}/../../include
    ${DISPLAY_INCLUDE_DIRS}
    ${LIBDRM_INCLUDE_DIRS}
)
target_link_libraries(vvcam_demo_common PUBLIC v4l2-drm ${DISPLAY_LIBRARIES} ${LIBDRM_LIBRARIES})

# Host-style checks of argument parsing and port picking. Compiled with the
# apps so a broken parser fails the build. Not installed on the board.
option(VVCAM_BUILD_ARGS_TEST "Compile the demo argument unit test" ON)
if(VVCAM_BUILD_ARGS_TEST)
    add_executable(vvcam_args_test
        args_test.c
        args.c
        topology.c
        ${CMAKE_CURRENT_SOURCE_DIR}/../demo-v4l2-sensor/params.c
    )
    target_include_directories(vvcam_args_test PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${CMAKE_CURRENT_SOURCE_DIR}/../demo-v4l2-sensor
        ${CMAKE_CURRENT_SOURCE_DIR}/../../include
    )
endif()

pkg_check_modules(LIBCAMERA_DEMO libcamera)
if(LIBCAMERA_DEMO_FOUND)
    add_library(vvcam_demo_libcamera STATIC libcamera_preview.cpp)
    target_compile_options(vvcam_demo_libcamera PRIVATE -std=c++20 -Wall -Wextra)
    target_include_directories(vvcam_demo_libcamera PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${LIBCAMERA_DEMO_INCLUDE_DIRS}
    )
    target_link_libraries(vvcam_demo_libcamera PUBLIC
        vvcam_demo_common
        ${LIBCAMERA_DEMO_LIBRARIES}
        pthread
    )
endif()
