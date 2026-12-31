cmake_minimum_required(VERSION 3.20)
project(rsUnbuilt VERSION 1.0.1 LANGUAGES CXX)

if(WIN32)
  message(FATAL_ERROR "rsUnbuilt runs on Linux and macOS only")
endif()

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release)
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

find_package(Threads REQUIRED)

add_library(rsu STATIC
  src/analyse.cpp src/classify.cpp src/compdb.cpp src/condition.cpp src/json.cpp
  src/mirror.cpp src/names.cpp src/preprocess.cpp src/process.cpp src/record.cpp src/report.cpp
  src/scan.cpp src/scratch.cpp src/screen.cpp src/try.cpp)
target_include_directories(rsu PUBLIC src)
target_compile_definitions(rsu PUBLIC RSU_VERSION="${PROJECT_VERSION}")
target_compile_options(rsu PUBLIC -Wall -Wextra)
target_link_libraries(rsu PUBLIC Threads::Threads)

add_executable(rsunbuilt src/main.cpp)
target_link_libraries(rsunbuilt PRIVATE rsu)
install(TARGETS rsunbuilt)

include(CTest)
if(BUILD_TESTING)
  add_executable(rsu_tests tests/tests.cpp)
  target_link_libraries(rsu_tests PRIVATE rsu)
  target_compile_definitions(rsu_tests PRIVATE
    TOOL="$<TARGET_FILE:rsunbuilt>" CXX="${CMAKE_CXX_COMPILER}")
  add_dependencies(rsu_tests rsunbuilt)
  add_test(NAME rsu_tests COMMAND rsu_tests)
endif()
