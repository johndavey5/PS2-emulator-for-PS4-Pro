cmake_minimum_required(VERSION 3.16)
project(ps2emu CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()
set(CMAKE_CXX_FLAGS_RELEASE "-O2")
add_compile_options(-Wall -Wextra -Wno-unused-parameter -fno-strict-aliasing)

file(GLOB_RECURSE CORE_SRC src/common/*.cpp src/core/*.cpp src/library/*.cpp src/ui/*.cpp)
add_library(ps2core STATIC ${CORE_SRC})
target_include_directories(ps2core PUBLIC src third_party)
target_compile_definitions(ps2core PRIVATE PS2EMU_FONT_DIR="${CMAKE_SOURCE_DIR}/third_party/fonts")
find_package(Threads REQUIRED)
target_link_libraries(ps2core PUBLIC Threads::Threads)

find_package(PkgConfig)
pkg_check_modules(SDL2 sdl2)
pkg_check_modules(CURL libcurl)

if(SDL2_FOUND AND CURL_FOUND)
  file(GLOB SDL_SRC src/platform/sdl/*.cpp)
  add_executable(ps2emu ${SDL_SRC})
  target_include_directories(ps2emu PRIVATE ${SDL2_INCLUDE_DIRS} ${CURL_INCLUDE_DIRS})
  target_link_libraries(ps2emu PRIVATE ps2core ${SDL2_LIBRARIES} ${CURL_LIBRARIES})
endif()

if(CURL_FOUND)
  add_executable(ps2emu_cli tools/cli.cpp src/platform/sdl/http_curl.cpp)
  target_include_directories(ps2emu_cli PRIVATE ${CURL_INCLUDE_DIRS})
  target_link_libraries(ps2emu_cli PRIVATE ps2core ${CURL_LIBRARIES})
endif()

enable_testing()
file(GLOB TEST_SRC tests/*.cpp)
if(TEST_SRC)
  add_executable(ps2emu_tests ${TEST_SRC} src/platform/null_http.cpp)
  target_link_libraries(ps2emu_tests PRIVATE ps2core)
  add_test(NAME ps2emu_tests COMMAND ps2emu_tests)
endif()

# MIPS test programs (needs clang + ld.lld with MIPS support)
find_program(CLANG_EXE clang)
find_program(LLD_EXE ld.lld)
if(CLANG_EXE AND LLD_EXE AND TARGET ps2emu_tests)
  add_custom_command(
    OUTPUT ${CMAKE_BINARY_DIR}/mips/cputest_ee.elf ${CMAKE_BINARY_DIR}/mips/cputest_iop.elf
    COMMAND ${CMAKE_COMMAND} -E make_directory ${CMAKE_BINARY_DIR}/mips
    COMMAND sh ${CMAKE_SOURCE_DIR}/tests/mips/build.sh ${CMAKE_BINARY_DIR}/mips
    DEPENDS ${CMAKE_SOURCE_DIR}/tests/mips/cputest.c ${CMAKE_SOURCE_DIR}/tests/mips/link.ld)
  add_custom_target(mips_tests DEPENDS ${CMAKE_BINARY_DIR}/mips/cputest_ee.elf)
  add_dependencies(ps2emu_tests mips_tests)
  set_tests_properties(ps2emu_tests PROPERTIES ENVIRONMENT "")
  set_property(TEST ps2emu_tests PROPERTY WORKING_DIRECTORY ${CMAKE_BINARY_DIR})
endif()
