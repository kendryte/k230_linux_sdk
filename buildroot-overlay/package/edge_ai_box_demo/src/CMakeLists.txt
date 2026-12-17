cmake_minimum_required(VERSION 3.10)

# C for the hardware shims (DRM buffers, the 2D engine, the SPS reader),
# C++ for librtsp_client, which is a C++ API, and for the nncase runtime.
project(edge_ai_box_demo VERSION 1.0.0 LANGUAGES C CXX)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
# 17, not 11: the nncase headers want it
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

find_package(Threads REQUIRED)
find_package(PkgConfig REQUIRED)
pkg_check_modules(LIBDRM REQUIRED libdrm)
pkg_check_modules(FREETYPE freetype2)

find_path(NNCASE_INCLUDE_DIR nncase/runtime/interpreter.h)
find_library(NNCASE_RUNTIME_LIB Nncase.Runtime.Native)

if(NOT NNCASE_INCLUDE_DIR OR NOT NNCASE_RUNTIME_LIB)
    message(FATAL_ERROR
        "edge_ai_box needs the nncase runtime. Config.in selects "
        "BR2_PACKAGE_LIBNNCASE, so getting here means it was turned off "
        "by hand or failed to build.")
endif()

add_executable(edge_ai_box
    ai_box.cpp
    file_source.cpp
    rtsp_source.cpp
    csc2d.c
    drmbuf.c
    spsinfo.c
    sysstat.c
    v4l2node.c
    osd.cc
    osd_font.cc
    ai/ai_engine.cc
    ai/ai_dmabuf.cc
    ai/ai_task_face.cc
    ai/ai_task_object.cc
    ai/ai_task_plate.cc
    ai/object_detection.cc
    ai/ai2d_prep.cc
    ai/ai_base.cc
    ai/face_detection.cc
    ai/anchors_320.cc
    ai/anchors_640.cc
    ai/plate_detection.cc
    ai/plate_reco.cc
    ai/anchors_plate_320.cc
    ai/anchors_plate_640.cc)
target_compile_options(edge_ai_box PRIVATE -Wall -Wextra)
target_include_directories(edge_ai_box PRIVATE
    ${LIBDRM_INCLUDE_DIRS} ${FREETYPE_INCLUDE_DIRS} ${NNCASE_INCLUDE_DIR})

# The nncase kernels are built for this core and vector extension; the static
# libraries will not link against anything else. Only the files that touch the
# runtime are built that way - the rest of the demo is plain C with no reason
# to be tied to one core.
set(AI_ARCH_FLAGS -mcpu=c908v -mabi=lp64d -mtune=c908
    -mrvv-v0p10-compatible -mrvv-auto-vectorize)

set_source_files_properties(
    ai_box.cpp ai/ai_engine.cc ai/ai_task_face.cc ai/ai_task_plate.cc
    ai/ai_task_object.cc ai/object_detection.cc ai/ai2d_prep.cc
    PROPERTIES COMPILE_OPTIONS "${AI_ARCH_FLAGS}")

# ai_base.* and face_detection.* come from the face_detect package. The rest
# are kept close to its copies so they can still be diffed against it;
# face_detection.cc no longer can be, its post-processing having been rewritten
# to screen anchors before decoding them. They are noisy about narrowing
# conversions, which is the vendor's business and not ours, so they are built
# without warnings while everything written here keeps -Wall -Wextra.
set_source_files_properties(
    ai/ai_base.cc ai/face_detection.cc ai/anchors_320.cc ai/anchors_640.cc
    ai/plate_detection.cc ai/plate_reco.cc
    ai/anchors_plate_320.cc ai/anchors_plate_640.cc
    PROPERTIES COMPILE_OPTIONS "${AI_ARCH_FLAGS};-w")

# vcodec: the VPU; vpss: the scale engine fan-out; display: the DRM helper;
# mux: the MP4/fMP4/TS containers, for a file source;
# rtsp_client: live555. librtsp_client leaves live555 undefined, so its four
# libraries have to be named here too.
#
# The nncase libraries are static and refer back to each other, so the linker
# has to be allowed more than one pass over them.
target_link_libraries(edge_ai_box PRIVATE
    vcodec vpss display mux rtsp_client
    liveMedia groupsock BasicUsageEnvironment UsageEnvironment
    -Wl,--start-group
    ${NNCASE_RUNTIME_LIB}
    nncase.rt_modules.k230
    functional_k230
    mmz
    -Wl,--end-group
    ${LIBDRM_LIBRARIES} ${FREETYPE_LIBRARIES} Threads::Threads)
install(TARGETS edge_ai_box RUNTIME DESTINATION bin)
