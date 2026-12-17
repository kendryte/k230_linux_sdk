cmake_minimum_required(VERSION 3.5)

# 旧 demo 仍编译并安装到 /usr/bin，CI 还在用原来的程序名。
include(FindPkgConfig)
find_package(PkgConfig REQUIRED)
pkg_check_modules(DISPLAY REQUIRED display)

add_executable(v4l2-drm-bin v4l2-drm/main.c)
set_target_properties(v4l2-drm-bin PROPERTIES OUTPUT_NAME v4l2-drm)
target_include_directories(v4l2-drm-bin PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../v4l2-drm/include
    ${CMAKE_CURRENT_SOURCE_DIR}/../v4l2-drm/src
    ${DISPLAY_INCLUDE_DIRS})
target_link_libraries(v4l2-drm-bin v4l2-drm ${DISPLAY_LIBRARIES})
install(TARGETS v4l2-drm-bin DESTINATION /usr/bin)

add_subdirectory(v4l2-drm-three-camera)
add_subdirectory(v4l2-drm-scene)
