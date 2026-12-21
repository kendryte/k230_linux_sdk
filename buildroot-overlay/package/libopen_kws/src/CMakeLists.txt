cmake_minimum_required(VERSION 3.10)

project(open_kws VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# The two languages are separate models with separate unit inventories; each
# can be left out of the library on its own (see Config.in).
option(OPEN_KWS_ZH "Chinese keyword spotting (59 initial/final units)" ON)
option(OPEN_KWS_EN "English keyword spotting (42 ARPAbet units)" ON)

if(NOT OPEN_KWS_ZH AND NOT OPEN_KWS_EN)
    message(FATAL_ERROR "open_kws: enable at least one of OPEN_KWS_ZH / OPEN_KWS_EN")
endif()

set(sources)
set(headers)
if(OPEN_KWS_ZH)
    file(GLOB zh_src CONFIGURE_DEPENDS zh/*.cpp)
    list(APPEND sources ${zh_src})
    list(APPEND headers zh/okws_bridge.h)
endif()
if(OPEN_KWS_EN)
    file(GLOB en_src CONFIGURE_DEPENDS en/*.cpp)
    list(APPEND sources ${en_src})
    list(APPEND headers en/okws_en_bridge.h)
endif()

add_library(${PROJECT_NAME} SHARED ${sources})

# Tells the application which languages this build of the library carries.
configure_file(open_kws_config.h.in ${CMAKE_CURRENT_BINARY_DIR}/open_kws_config.h @ONLY)

# The zh/ and en/ cores both include their own headers by bare name; they use
# distinct namespaces (okws / okws_en) and C prefixes (okws_ / okws_en_), so
# one library can hold both.
target_include_directories(${PROJECT_NAME}
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/zh
            ${CMAKE_CURRENT_SOURCE_DIR}/en
            ${CMAKE_CURRENT_BINARY_DIR})

target_compile_options(${PROJECT_NAME} PRIVATE
    -O2 -Wall -Wno-deprecated-declarations)

# No RVV auto-vectorisation: the cores are built the way the CanMV RTOS port
# builds them, so both platforms produce the same scores from the same audio.
# The frontend is a few 512-point FFTs per 160 ms chunk; scalar code keeps up.

# The nncase runtime only ships as static archives. They are linked into the
# library and kept private: --exclude-libs hides their symbols and the version
# script exports nothing but the okws_* / okws_en_* C interface.
# --start-group: the runtime core references builtin_runtimes, defined in the
# k230 module archives, so the three must be rescanned against each other.
target_link_libraries(${PROJECT_NAME} PRIVATE
    -Wl,--start-group
    Nncase.Runtime.Native
    nncase.rt_modules.k230
    functional_k230
    -Wl,--end-group
    mmz
    pthread
    -Wl,--exclude-libs,ALL
    -Wl,--version-script=${CMAKE_CURRENT_SOURCE_DIR}/open_kws.map
    -Wl,--no-undefined)

set_target_properties(${PROJECT_NAME} PROPERTIES
    VERSION   ${PROJECT_VERSION}
    SOVERSION ${PROJECT_VERSION_MAJOR}
    LINK_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/open_kws.map)

configure_file(open_kws.pc.in ${CMAKE_CURRENT_BINARY_DIR}/open_kws.pc @ONLY)

install(TARGETS ${PROJECT_NAME} LIBRARY DESTINATION lib)
install(FILES ${headers} ${CMAKE_CURRENT_BINARY_DIR}/open_kws_config.h
        DESTINATION include/open_kws)
install(FILES ${CMAKE_CURRENT_BINARY_DIR}/open_kws.pc DESTINATION lib/pkgconfig)
