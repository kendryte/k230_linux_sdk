cmake_minimum_required(VERSION 3.5)

project(demo-v4l2-multi)

add_executable(demo-v4l2-multi main.c params.c)
target_link_libraries(demo-v4l2-multi vvcam_demo_common)
install(TARGETS demo-v4l2-multi DESTINATION /usr/bin)
