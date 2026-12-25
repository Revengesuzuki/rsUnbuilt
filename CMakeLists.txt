cmake_minimum_required(VERSION 3.20)
project(rsUnbuilt VERSION 0.1.0 LANGUAGES CXX)

if(WIN32)
  message(FATAL_ERROR "rsUnbuilt runs on Linux and macOS only")
endif()

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release)
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_executable(rsunbuilt src/main.cpp)
target_compile_definitions(rsunbuilt PRIVATE RSU_VERSION="${PROJECT_VERSION}")
target_compile_options(rsunbuilt PRIVATE -Wall -Wextra)
install(TARGETS rsunbuilt)
