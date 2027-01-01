cmake_minimum_required(VERSION 3.20)
project(rt_channel LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

include(FetchContent)
FetchContent_Declare(
  googletest
  GIT_REPOSITORY https://github.com/google/googletest.git
  GIT_TAG v1.17.0
)
FetchContent_MakeAvailable(googletest)

enable_testing()
include(GoogleTest)

# Sanitizer builds: -DSANITIZE=thread, address, undefined, or empty
set(SANITIZE "" CACHE STRING "Sanitizer: thread, address, undefined, or empty")

add_library(rtchan INTERFACE)
target_include_directories(rtchan INTERFACE include)
target_compile_options(
  rtchan
  INTERFACE
    -Wall
    -Wextra
    -Wpedantic
    -Wconversion
    -Wsign-conversion
    -Werror
)
if(SANITIZE STREQUAL "address" OR SANITIZE STREQUAL "thread" OR SANITIZE STREQUAL "undefined")
  target_compile_options(rtchan INTERFACE -fsanitize=${SANITIZE} -fno-omit-frame-pointer -g)
  target_link_options(rtchan INTERFACE -fsanitize=${SANITIZE})
elseif(NOT SANITIZE STREQUAL "")
  message(FATAL_ERROR "Unsupported SANITIZE='${SANITIZE}'; use address, undefined, thread, or empty")
endif()

find_package(Threads REQUIRED)

# producer and monitor use SCHED_FIFO, clock_nanosleep and CPU affinity: Linux only.
# The library and unit tests build everywhere.
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  add_executable(producer src/producer.cpp)
  target_link_libraries(producer PRIVATE rtchan Threads::Threads rt)

  add_executable(monitor src/monitor.cpp)
  target_link_libraries(monitor PRIVATE rtchan Threads::Threads rt)

  # Runs both real binaries. Exits 77 (skipped) where SCHED_FIFO isn't allowed.
  find_package(Python3 REQUIRED COMPONENTS Interpreter)
  add_test(NAME failure_modes
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/tests/test_failure_modes.py ${CMAKE_BINARY_DIR}
  )
  set_tests_properties(failure_modes PROPERTIES TIMEOUT 90 RUN_SERIAL TRUE SKIP_RETURN_CODE 77)
endif()

add_executable(test_spsc_ring tests/test_spsc_ring.cpp)
target_link_libraries(test_spsc_ring PRIVATE rtchan Threads::Threads)
add_test(NAME spsc_ring COMMAND test_spsc_ring)
set_tests_properties(spsc_ring PROPERTIES TIMEOUT 60)

add_executable(test_signal tests/test_signal.cpp)
target_link_libraries(test_signal PRIVATE rtchan gtest_main)
gtest_discover_tests(test_signal PROPERTIES TIMEOUT 60)

add_executable(test_crc_counter tests/test_crc_counter.cpp)
target_link_libraries(test_crc_counter PRIVATE rtchan gtest_main)
gtest_discover_tests(test_crc_counter PROPERTIES TIMEOUT 60)

add_executable(test_shm tests/test_shm.cpp)
target_link_libraries(test_shm PRIVATE rtchan gtest_main)
gtest_discover_tests(test_shm PROPERTIES TIMEOUT 60)

add_executable(test_producer tests/test_producer.cpp)
target_link_libraries(test_producer PRIVATE rtchan gtest_main)
gtest_discover_tests(test_producer PROPERTIES TIMEOUT 60)

add_executable(test_producer_options tests/test_producer_options.cpp)
target_link_libraries(test_producer_options PRIVATE rtchan gtest_main)
gtest_discover_tests(test_producer_options PROPERTIES TIMEOUT 60)

add_executable(test_monitor tests/test_monitor.cpp)
target_link_libraries(test_monitor PRIVATE rtchan gtest_main)
gtest_discover_tests(test_monitor PROPERTIES TIMEOUT 60)

add_executable(bench_jitter
  scripts/bench_jitter.cpp
  scripts/bench_target.cpp
)
target_link_libraries(bench_jitter PRIVATE rtchan)

find_program(CLANG_FORMAT_EXECUTABLE NAMES clang-format)
find_program(CLANG_TIDY_EXECUTABLE NAMES clang-tidy)

set(PROJECT_CPP_FILES
  tests/test_spsc_ring.cpp
  tests/test_signal.cpp
  tests/test_crc_counter.cpp
  tests/test_shm.cpp
  tests/test_producer.cpp
  tests/test_producer_options.cpp
  tests/test_monitor.cpp
)

if(CLANG_FORMAT_EXECUTABLE)
  add_custom_target(format
    COMMAND ${CLANG_FORMAT_EXECUTABLE} -i ${PROJECT_CPP_FILES}
    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
    COMMENT "Formatting C++ source and test files"
  )
  add_custom_target(format-check
    COMMAND ${CLANG_FORMAT_EXECUTABLE} --dry-run --Werror ${PROJECT_CPP_FILES}
    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
    COMMENT "Checking C++ formatting"
  )
endif()

if(CLANG_TIDY_EXECUTABLE)
  add_custom_target(lint
    COMMAND ${CLANG_TIDY_EXECUTABLE} -p ${CMAKE_BINARY_DIR}
            tests/test_spsc_ring.cpp tests/test_signal.cpp
            tests/test_crc_counter.cpp tests/test_shm.cpp
            tests/test_producer.cpp
            tests/test_producer_options.cpp
            tests/test_monitor.cpp
    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
    COMMENT "Running clang-tidy"
  )
endif()
