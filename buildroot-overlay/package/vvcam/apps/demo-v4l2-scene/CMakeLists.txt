cmake_minimum_required(VERSION 3.5)

project(demo-v4l2-scene)

add_executable(demo-v4l2-scene main.c params.c scene.c)
target_link_libraries(demo-v4l2-scene vvcam_demo_common)
install(TARGETS demo-v4l2-scene DESTINATION /usr/bin)
