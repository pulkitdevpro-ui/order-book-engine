cmake_minimum_required(VERSION 3.20)
project(order_book_engine VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

option(OB_BUILD_TESTS "Build unit tests" ON)
option(OB_SANITIZE "Build with AddressSanitizer + UBSan" OFF)
option(OB_WARNINGS_AS_ERRORS "Treat warnings as errors" OFF)

add_library(ob STATIC src/types.cpp src/reference_book.cpp src/fast_book.cpp)
target_include_directories(ob PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_compile_features(ob PUBLIC cxx_std_20)
target_compile_options(ob PUBLIC -Wall -Wextra -Wpedantic -Wshadow)
if(OB_WARNINGS_AS_ERRORS)
    target_compile_options(ob PUBLIC -Werror)
endif()
if(OB_SANITIZE)
    target_compile_options(ob PUBLIC -fsanitize=address,undefined -fno-omit-frame-pointer)
    target_link_options(ob PUBLIC -fsanitize=address,undefined)
endif()

add_executable(ob_cli apps/ob_cli.cpp)
target_link_libraries(ob_cli PRIVATE ob)

add_executable(ob_bench bench/bench_main.cpp)
target_link_libraries(ob_bench PRIVATE ob)

if(OB_BUILD_TESTS)
    enable_testing()
    find_package(GTest QUIET)
    if(NOT GTest_FOUND)
        include(FetchContent)
        FetchContent_Declare(
            googletest
            URL https://github.com/google/googletest/archive/refs/tags/v1.14.0.tar.gz
            DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
        FetchContent_MakeAvailable(googletest)
    endif()
    file(GLOB OB_TEST_SOURCES CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/tests/*.cpp)
    add_executable(ob_tests ${OB_TEST_SOURCES})
    target_link_libraries(ob_tests PRIVATE ob GTest::gtest_main)
    include(GoogleTest)
    gtest_discover_tests(ob_tests)
endif()
