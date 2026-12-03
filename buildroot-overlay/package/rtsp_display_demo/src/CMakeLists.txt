cmake_minimum_required(VERSION 3.10)

# C for the hardware shims (DRM buffers, the 2D engine, the SPS reader),
# C++ for librtsp_client, which is a C++ API.
project(rtsp_display_demo VERSION 1.0.0 LANGUAGES C CXX)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_CXX_STANDARD 11)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

find_package(Threads REQUIRED)
find_package(PkgConfig REQUIRED)
pkg_check_modules(LIBDRM REQUIRED libdrm)

# Shared by both programs. The only difference between them is the grid.
set(COMMON_SOURCES
    player.cpp
    rtsp_source.cpp
    csc2d.c
    drmbuf.c
    spsinfo.c
    v4l2node.c)

foreach(prog rtsp_display_multi rtsp_display)
    add_executable(${prog} ${prog}.cpp ${COMMON_SOURCES})
    target_compile_options(${prog} PRIVATE -Wall -Wextra)
    target_include_directories(${prog} PRIVATE ${LIBDRM_INCLUDE_DIRS})
    # vcodec: the VPU; display: the DRM helper; rtsp_client: live555.
    # librtsp_client leaves live555 undefined, so its four libraries have
    # to be named here too.
    target_link_libraries(${prog} PRIVATE
        vcodec display rtsp_client
        liveMedia groupsock BasicUsageEnvironment UsageEnvironment
        ${LIBDRM_LIBRARIES} Threads::Threads)
    install(TARGETS ${prog} RUNTIME DESTINATION bin)
endforeach()
