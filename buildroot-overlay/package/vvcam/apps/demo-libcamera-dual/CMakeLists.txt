cmake_minimum_required(VERSION 3.5)

project(demo-libcamera-dual)

if(NOT TARGET vvcam_demo_libcamera)
    return()
endif()

add_executable(demo-libcamera-dual main.c params.c)
target_link_libraries(demo-libcamera-dual vvcam_demo_libcamera)
install(TARGETS demo-libcamera-dual DESTINATION /usr/bin)
