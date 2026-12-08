cmake_minimum_required(VERSION 3.10)

project(vpss VERSION 1.0.0 LANGUAGES C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)

add_library(${PROJECT_NAME} SHARED
    vpss_util.c
    vpss_device.c
    vpss_grp.c)

# include/ is public, the source directory is private
# (vpss_internal.h is not installed)
target_include_directories(${PROJECT_NAME}
    PUBLIC  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
            $<INSTALL_INTERFACE:include>
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})

target_compile_options(${PROJECT_NAME} PRIVATE -Wall -Wextra)

target_link_libraries(${PROJECT_NAME} PRIVATE pthread)

set_target_properties(${PROJECT_NAME} PROPERTIES
    VERSION   ${PROJECT_VERSION}
    SOVERSION ${PROJECT_VERSION_MAJOR})

configure_file(vpss.pc.in
               ${CMAKE_CURRENT_BINARY_DIR}/vpss.pc @ONLY)

install(TARGETS ${PROJECT_NAME} LIBRARY DESTINATION lib)
install(FILES include/vpss.h DESTINATION include)
install(FILES ${CMAKE_CURRENT_BINARY_DIR}/vpss.pc
        DESTINATION lib/pkgconfig)
