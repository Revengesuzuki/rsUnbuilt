cmake_minimum_required(VERSION 3.20)
project(rsUnbuilt VERSION 3.1.0 LANGUAGES CXX)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release)
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
# a program that brings all it needs loads no DLL from where it runs
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

find_package(Threads REQUIRED)

add_library(rsu STATIC
  src/analyse.cpp src/classify.cpp src/compdb.cpp src/condition.cpp src/history.cpp src/json.cpp
  src/mirror.cpp src/msvc.cpp src/names.cpp src/preprocess.cpp src/record.cpp src/report.cpp
  src/scan.cpp src/screen.cpp src/system.cpp src/try.cpp)
if(WIN32)
  target_sources(rsu PRIVATE src/process_windows.cpp src/scratch_windows.cpp)
else()
  target_sources(rsu PRIVATE src/process.cpp src/scratch.cpp)
endif()
target_include_directories(rsu PUBLIC src)
target_compile_definitions(rsu PUBLIC RSU_VERSION="${PROJECT_VERSION}")
if(MSVC)
  target_compile_options(rsu PUBLIC /W3 /utf-8 /EHsc)
  target_compile_definitions(rsu PUBLIC _CRT_SECURE_NO_WARNINGS)
else()
  target_compile_options(rsu PUBLIC -Wall -Wextra)
endif()
target_link_libraries(rsu PUBLIC Threads::Threads)

add_executable(rsunbuilt src/main.cpp)
target_link_libraries(rsunbuilt PRIVATE rsu)
if(MSVC)
  target_sources(rsunbuilt PRIVATE src/rsunbuilt.manifest) # names of files in UTF-8
  set(RSU_MANIFEST ${CMAKE_CURRENT_SOURCE_DIR}/src/rsunbuilt.manifest)
elseif(MINGW)
  enable_language(RC)
  target_sources(rsunbuilt PRIVATE src/rsunbuilt.rc) # brings the same manifest
  set(RSU_MANIFEST ${CMAKE_CURRENT_SOURCE_DIR}/src/rsunbuilt.rc)
  target_link_options(rsunbuilt PRIVATE -static)
endif()
install(TARGETS rsunbuilt)

include(CTest)
if(BUILD_TESTING)
  add_executable(rsu_tests tests/tests.cpp ${RSU_MANIFEST})
  target_link_libraries(rsu_tests PRIVATE rsu)
  set(RSU_TEST_COMPILER "${CMAKE_CXX_COMPILER}" CACHE STRING "GCC or Clang, for the projects in the tests")
  target_compile_definitions(rsu_tests PRIVATE
    TOOL="$<TARGET_FILE:rsunbuilt>" CXX="${RSU_TEST_COMPILER}")
  add_dependencies(rsu_tests rsunbuilt)
  add_test(NAME rsu_tests COMMAND rsu_tests)
  if(WIN32)
    # needs cl.exe in PATH, as in a developer command prompt
    add_executable(rsu_windows_tests tests/windows_tests.cpp ${RSU_MANIFEST})
    target_link_libraries(rsu_windows_tests PRIVATE rsu)
    target_compile_definitions(rsu_windows_tests PRIVATE TOOL="$<TARGET_FILE:rsunbuilt>" CXX="cl.exe")
    add_dependencies(rsu_windows_tests rsunbuilt)
    add_test(NAME rsu_windows_tests COMMAND rsu_windows_tests)
  endif()
endif()
