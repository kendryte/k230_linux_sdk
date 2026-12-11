cmake_minimum_required(VERSION 3.10)
project(dw200_test C)

find_package(PkgConfig REQUIRED)
pkg_check_modules(DRM REQUIRED libdrm)

add_executable(dw200_test dw200_test.c)
target_compile_options(dw200_test PRIVATE -Wall -Wextra -O2)
target_include_directories(dw200_test PRIVATE ${DRM_INCLUDE_DIRS})
target_link_libraries(dw200_test PRIVATE ${DRM_LIBRARIES})

install(TARGETS dw200_test DESTINATION /root/app/dw200_test/)
