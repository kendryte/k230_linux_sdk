set(CMAKE_EXE_LINKER_FLAGS "${CMAKE_EXE_LINKER_FLAGS} -rdynamic")
add_executable(devmem devmem.c)
install(TARGETS devmem DESTINATION /root/app/helloworld/devmem/)
