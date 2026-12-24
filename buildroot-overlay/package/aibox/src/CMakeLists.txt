cmake_minimum_required(VERSION 3.10)

# C for the hardware shims (DRM buffers, the 2D engine, the SPS reader),
# C++ for librtsp_client, which is a C++ API, and for the nncase runtime.
project(aibox VERSION 1.0.0 LANGUAGES C CXX)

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
        "aibox needs the nncase runtime. Config.in selects "
        "BR2_PACKAGE_LIBNNCASE, so getting here means it was turned off "
        "by hand or failed to build.")
endif()

# libpeer and everything under it ships as static archives, and they refer
# back to each other, so they are named as a group further down rather than
# with -l.
find_path(PEER_INCLUDE_DIR peer/peer.h)
# peer.h reaches for cJSON.h unqualified, and cjson installs it a directory
# down, so that directory has to be on the include path as well.
find_path(CJSON_INCLUDE_DIR cjson/cJSON.h)
find_library(PEER_LIB peer)
find_library(SRTP2_LIB srtp2)
find_library(USRSCTP_LIB usrsctp)
find_library(MBEDTLS_LIB mbedtls)
find_library(MBEDX509_LIB mbedx509)
find_library(MBEDCRYPTO_LIB mbedcrypto)

if(NOT PEER_INCLUDE_DIR OR NOT PEER_LIB)
    message(FATAL_ERROR
        "aibox needs libpeer for the web console. Config.in selects "
        "BR2_PACKAGE_WEBRTC, so getting here means it was turned off by "
        "hand or failed to build.")
endif()

add_executable(aibox
    ai_box.cpp
    config.cc
    file_source.cpp
    rtsp_source.cpp
    csc2d.c
    drmbuf.c
    planeblank.c
    spsinfo.c
    sysstat.c
    v4l2node.c
    osd.cc
    osd_font.cc
    qr.c
    web/au_tee.cc
    web/overlay.cc
    web/egress_direct.cc
    web/signaling_http.cc
    web/web_console.cc
    web/httpd.c
    ai/ai_engine.cc
    ai/ai_dmabuf.cc
    ai/ai_task_face.cc
    ai/ai_task_object.cc
    ai/ai_task_person.cc
    ai/ai_task_plate.cc
    ai/object_detection.cc
    ai/person_detection.cc
    ai/ai2d_prep.cc
    ai/ai_base.cc
    ai/face_detection.cc
    ai/anchors_320.cc
    ai/anchors_640.cc
    ai/plate_detection.cc
    ai/plate_reco.cc
    ai/anchors_plate_320.cc
    ai/anchors_plate_640.cc)
target_compile_options(aibox PRIVATE -Wall -Wextra)
target_include_directories(aibox PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${LIBDRM_INCLUDE_DIRS} ${FREETYPE_INCLUDE_DIRS} ${NNCASE_INCLUDE_DIR}
    ${PEER_INCLUDE_DIR}/peer ${CJSON_INCLUDE_DIR}/cjson)

# The nncase kernels are built for this core and vector extension; the static
# libraries will not link against anything else. Only the files that touch the
# runtime are built that way - the rest of the demo is plain C with no reason
# to be tied to one core.
set(AI_ARCH_FLAGS -mcpu=c908v -mabi=lp64d -mtune=c908
    -mrvv-v0p10-compatible -mrvv-auto-vectorize)

set_source_files_properties(
    ai_box.cpp ai/ai_engine.cc ai/ai_task_face.cc ai/ai_task_plate.cc
    ai/ai_task_object.cc ai/ai_task_person.cc ai/object_detection.cc
    ai/person_detection.cc ai/ai2d_prep.cc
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
target_link_libraries(aibox PRIVATE
    vcodec vpss display mux rtsp_client
    liveMedia groupsock BasicUsageEnvironment UsageEnvironment
    -Wl,--start-group
    ${NNCASE_RUNTIME_LIB}
    nncase.rt_modules.k230
    functional_k230
    mmz
    -Wl,--end-group
    -Wl,--start-group
    ${PEER_LIB} ${SRTP2_LIB} ${USRSCTP_LIB}
    ${MBEDTLS_LIB} ${MBEDX509_LIB} ${MBEDCRYPTO_LIB}
    -Wl,--end-group
    cjson
    ${LIBDRM_LIBRARIES} ${FREETYPE_LIBRARIES} Threads::Threads)
install(TARGETS aibox RUNTIME DESTINATION bin)
