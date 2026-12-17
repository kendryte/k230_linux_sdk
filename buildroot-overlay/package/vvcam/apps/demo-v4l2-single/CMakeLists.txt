cmake_minimum_required(VERSION 3.5)

project(demo-v4l2-single)

add_executable(demo-v4l2-single main.c params.c)
target_link_libraries(demo-v4l2-single vvcam_demo_common)
install(TARGETS demo-v4l2-single DESTINATION /usr/bin)
