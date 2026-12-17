cmake_minimum_required(VERSION 3.5)

project(demo-libcamera-single)

if(NOT TARGET vvcam_demo_libcamera)
    return()
endif()

add_executable(demo-libcamera-single main.c params.c)
target_link_libraries(demo-libcamera-single vvcam_demo_libcamera)
install(TARGETS demo-libcamera-single DESTINATION /usr/bin)
