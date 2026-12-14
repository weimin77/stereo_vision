cmake_minimum_required(VERSION 3.28)
project(stereo_cli LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

find_package(stereo_vision CONFIG REQUIRED)

add_executable(stereo_cli main.cpp)
target_link_libraries(stereo_cli PRIVATE stereo_vision::stereo_vision)

if(NOT MSVC)
    target_compile_options(stereo_cli PRIVATE -Wall -Wextra -Werror)
endif()

install(TARGETS stereo_cli RUNTIME DESTINATION bin)

include(CTest)
if(BUILD_TESTING)
    add_executable(stereo_cli_synthetic_test synthetic_test.cpp)
    target_include_directories(stereo_cli_synthetic_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../../test_package/test/unit")
    target_link_libraries(stereo_cli_synthetic_test PRIVATE stereo_vision::stereo_vision)
    add_executable(stereo_cli_rectify_test rectify_test.cpp)
    target_link_libraries(stereo_cli_rectify_test PRIVATE stereo_vision::stereo_vision)
    add_executable(stereo_cli_d405_test d405_test.cpp)
    target_link_libraries(stereo_cli_d405_test PRIVATE stereo_vision::stereo_vision)
endif()

if(BUILD_TESTING AND NOT CMAKE_CROSSCOMPILING)
    find_package(OpenCV CONFIG REQUIRED)
    add_executable(stereo_cli_output_test test_output.cpp)
    target_link_libraries(stereo_cli_output_test PRIVATE opencv_core opencv_imgcodecs)
    add_test(
        NAME stereo_cli_oven
        COMMAND stereo_cli --demo
                --resources "${CMAKE_CURRENT_SOURCE_DIR}/../../test_package/resources"
                --out-dir "${CMAKE_CURRENT_BINARY_DIR}/stereo_cli_test_output"
    )
    add_test(
        NAME stereo_cli_output
        COMMAND stereo_cli_output_test "${CMAKE_CURRENT_BINARY_DIR}/stereo_cli_test_output"
    )
    set_tests_properties(stereo_cli_output PROPERTIES DEPENDS stereo_cli_oven)
    add_test(NAME stereo_cli_synthetic COMMAND stereo_cli_synthetic_test)
    add_executable(stereo_cli_stereo_test stereo_test.cpp)
    target_include_directories(stereo_cli_stereo_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../../test_package/test/unit")
    target_link_libraries(stereo_cli_stereo_test PRIVATE stereo_vision::stereo_vision)
    add_test(NAME stereo_cli_stereo COMMAND stereo_cli_stereo_test "${CMAKE_CURRENT_BINARY_DIR}/stereo_test_output")

    set(d405_dir "${CMAKE_CURRENT_SOURCE_DIR}/../../test_package/resources/D405")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${d405_dir}/stereo_config.json")
    file(READ "${d405_dir}/stereo_config.json" d405_config)
    string(JSON full_config SET "${d405_config}" profile "\"full\"")
    file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/d405_full.json" "${full_config}")
    add_test(NAME stereo_cli_d405 COMMAND stereo_cli_d405_test "${d405_dir}" "${CMAKE_CURRENT_BINARY_DIR}/d405_full.json")

    add_test(
        NAME stereo_cli_rectify
        COMMAND stereo_cli_rectify_test "${CMAKE_CURRENT_SOURCE_DIR}/../../test_package/resources"
    )
    add_test(
        NAME stereo_cli_missing_config
        COMMAND "${CMAKE_COMMAND}"
                "-DCLI=$<TARGET_FILE:stereo_cli>"
                "-DMISSING_DIR=${CMAKE_CURRENT_BINARY_DIR}/nonexistent_resources"
                -P "${CMAKE_CURRENT_SOURCE_DIR}/test_missing_config.cmake"
    )
endif()
