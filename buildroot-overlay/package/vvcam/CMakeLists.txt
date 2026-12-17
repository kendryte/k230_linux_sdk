cmake_minimum_required(VERSION 3.5)

set(CMAKE_BUILD_TYPE Debug)

project(vvcam)

add_subdirectory(apps/v4l2-drm)
add_subdirectory(apps/old)

add_subdirectory(apps/common)
add_subdirectory(apps/demo-v4l2-sensor)
add_subdirectory(apps/demo-v4l2-single)
add_subdirectory(apps/demo-v4l2-dual)
add_subdirectory(apps/demo-v4l2-multi)
add_subdirectory(apps/demo-v4l2-scene)
add_subdirectory(apps/demo-libcamera-single)
add_subdirectory(apps/demo-libcamera-dual)
add_subdirectory(apps/demo-libcamera-multi)

find_package(PkgConfig)
if(PkgConfig_FOUND)
	pkg_check_modules(LIBCAMERA libcamera)
endif()
if(LIBCAMERA_FOUND)
	pkg_check_modules(DISPLAY display)
	pkg_check_modules(LIBDRM libdrm)
	if(DISPLAY_FOUND AND LIBDRM_FOUND)
		add_subdirectory(apps/libcamera-drm)
	else()
		message(STATUS "libcamera-drm skipped: display or libdrm not found")
	endif()
endif()

install(DIRECTORY include/ DESTINATION /usr/include)
file(GLOB_RECURSE VVCAM_TUNING CONFIGURE_DEPENDS
	"${CMAKE_CURRENT_SOURCE_DIR}/tuning/*.*")
install(FILES ${VVCAM_TUNING} DESTINATION /etc/vvcam)
