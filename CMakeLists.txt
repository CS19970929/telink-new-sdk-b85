cmake_minimum_required(VERSION 3.20)
project(d008_classic NONE)

find_package(Python3 3.10 REQUIRED COMPONENTS Interpreter)

add_custom_target(d008_classic_elf
    COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/d008/build.py"
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
    VERBATIM)

include(CTest)
if(BUILD_TESTING)
    add_test(NAME d008_classic_host
        COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/d008/tests/run.py")
endif()
