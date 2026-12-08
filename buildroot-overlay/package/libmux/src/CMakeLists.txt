cmake_minimum_required(VERSION 3.10)

project(mux VERSION 1.0.0 LANGUAGES C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)

# Where libmov / libmpeg / libflv were staged. Overridable so the same tree
# builds on the host for the round-trip self test.
set(MEDIA_SERVER_INCLUDE_DIR "/usr/include/media-server"
    CACHE PATH "media-server headers")
set(MEDIA_SERVER_LIBRARY "mediacontainer"
    CACHE STRING "media-server static archive")

add_library(${PROJECT_NAME} SHARED
    mux_common.c
    mux_demux.c
    mux_mux.c
    mux_sps.c)

# include/ is public, the source directory is private
# (mux_internal.h is not installed)
target_include_directories(${PROJECT_NAME}
    PUBLIC  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
            $<INSTALL_INTERFACE:include>
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}
            ${MEDIA_SERVER_INCLUDE_DIR})

target_compile_options(${PROJECT_NAME} PRIVATE -Wall -Wextra)

# The three container libraries are linked in, so the board gets one shared
# object and nothing else can pick up a third party ABI by accident.
target_link_libraries(${PROJECT_NAME} PRIVATE ${MEDIA_SERVER_LIBRARY})

set_target_properties(${PROJECT_NAME} PROPERTIES
    VERSION   ${PROJECT_VERSION}
    SOVERSION ${PROJECT_VERSION_MAJOR})

configure_file(mux.pc.in
               ${CMAKE_CURRENT_BINARY_DIR}/mux.pc @ONLY)

# The round trip test. It needs no hardware, so it is normally run on the
# build host - but having it on the board too is what proves the muxer works
# where it will actually run.
option(BUILD_SELFTEST "build the round trip self test" OFF)
if(BUILD_SELFTEST)
    add_executable(mux_selftest test/mux_selftest.c)
    target_link_libraries(mux_selftest PRIVATE ${PROJECT_NAME})
    install(TARGETS mux_selftest RUNTIME DESTINATION bin)
endif()

install(TARGETS ${PROJECT_NAME} LIBRARY DESTINATION lib)
install(FILES include/mux.h DESTINATION include)
install(FILES ${CMAKE_CURRENT_BINARY_DIR}/mux.pc
        DESTINATION lib/pkgconfig)
