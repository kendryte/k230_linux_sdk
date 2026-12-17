cmake_minimum_required(VERSION 3.5)

project(demo-libcamera-multi)

if(NOT TARGET vvcam_demo_libcamera)
    return()
endif()

add_executable(demo-libcamera-multi main.c params.c)
target_link_libraries(demo-libcamera-multi vvcam_demo_libcamera)
install(TARGETS demo-libcamera-multi DESTINATION /usr/bin)
