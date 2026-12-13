cmake_minimum_required(VERSION 3.16)
project(flatfield LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

find_package(PkgConfig REQUIRED)
pkg_check_modules(VIPS REQUIRED IMPORTED_TARGET vips-cpp)

add_library(flatfield_core STATIC src/flatfield.cpp src/flatfield.hpp)
target_include_directories(flatfield_core PUBLIC src)
target_link_libraries(flatfield_core PUBLIC PkgConfig::VIPS)
if(MSVC)
  target_compile_options(flatfield_core PRIVATE /W4)
else()
  target_compile_options(flatfield_core PRIVATE -Wall -Wextra)
endif()

find_package(OpenMP REQUIRED COMPONENTS CXX)

add_executable(flatfield src/main.cpp)
target_link_libraries(flatfield PRIVATE flatfield_core OpenMP::OpenMP_CXX)
if(NOT MSVC)
  target_compile_options(flatfield PRIVATE -Wall -Wextra)
endif()

install(TARGETS flatfield RUNTIME DESTINATION bin)

option(FLATFIELD_BUILD_TESTS "Build the tests" ON)
if(FLATFIELD_BUILD_TESTS)
  enable_testing()
  add_executable(flatfield_tests tests/test_flatfield.cpp)
  target_link_libraries(flatfield_tests PRIVATE flatfield_core)
  add_test(NAME flatfield_tests COMMAND flatfield_tests)
endif()
