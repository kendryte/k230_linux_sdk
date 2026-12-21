cmake_minimum_required(VERSION 3.10)

project(open_kws_demo VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

set(usr_root ${CMAKE_SYSROOT}/usr)
set(OPEN_KWS_INCLUDE ${usr_root}/include/open_kws)
if(NOT EXISTS ${OPEN_KWS_INCLUDE}/open_kws_config.h)
    message(FATAL_ERROR "libopen_kws headers not found in ${OPEN_KWS_INCLUDE}")
endif()

# Languages libopen_kws was built with: their models are installed, the rest
# would only take space.
file(STRINGS ${OPEN_KWS_INCLUDE}/open_kws_config.h kws_zh REGEX "^#define OPEN_KWS_ZH 1")
file(STRINGS ${OPEN_KWS_INCLUDE}/open_kws_config.h kws_en REGEX "^#define OPEN_KWS_EN 1")

include_directories(
    ${OPEN_KWS_INCLUDE}
    ${usr_root}/include
    ${usr_root}/include/lvgl)

add_compile_options(-O2 -Wall -Wextra -Wno-unused-parameter)

# By path: "open_kws" is also the name of the program below.
find_library(OPEN_KWS_LIB open_kws REQUIRED)

# The interface to libopen_kws, shared by the application and its test.
add_library(kws_engine STATIC kws_engine.cc)
target_link_libraries(kws_engine PUBLIC ${OPEN_KWS_LIB})

add_executable(open_kws app.cc audio.cc main.cc ui_text.cc wav.cc)
target_link_libraries(open_kws PRIVATE
    kws_engine
    lvgl_linux lvgl evdev freetype
    asound pthread m)

add_executable(open_kws_test test_main.cc)
target_link_libraries(open_kws_test PRIVATE kws_engine)

set(APP_DIR /root/app/open_kws)
install(TARGETS open_kws open_kws_test DESTINATION ${APP_DIR})
install(FILES README.md DESTINATION ${APP_DIR})
if(kws_zh)
    install(DIRECTORY res/zh DESTINATION ${APP_DIR})
    install(DIRECTORY DESTINATION ${APP_DIR}/enroll/zh)
endif()
if(kws_en)
    install(DIRECTORY res/en DESTINATION ${APP_DIR})
    install(DIRECTORY DESTINATION ${APP_DIR}/enroll/en)
endif()
