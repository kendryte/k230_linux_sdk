cmake_minimum_required(VERSION 3.5)

project(demo-v4l2-sensor)

add_executable(demo-v4l2-sensor main.c params.c)
target_link_libraries(demo-v4l2-sensor vvcam_demo_common)
install(TARGETS demo-v4l2-sensor DESTINATION /usr/bin)
