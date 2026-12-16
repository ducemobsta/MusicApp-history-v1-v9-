cmake_minimum_required(VERSION 3.16)
project(ShatteredDreamsMusicStudio VERSION 1.0.0 LANGUAGES CXX)

# Shattered Dreams engine -- music studio (PMG): the C++ port of the PMG music studio (DSP plugins, fx rack, performers, forms, arrangement passes).
# No third-party dependencies. Build:  cmake -S . -B build && cmake --build build -j
# Termux: pkg install clang cmake  (then the same two commands).

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE RelWithDebInfo)
endif()

option(PMG_SANITIZE "Build with AddressSanitizer + UndefinedBehaviorSanitizer" OFF)
option(PMG_BUILD_TESTS "Register the smoke tests with CTest" ON)

set(PMG_WARNINGS -Wall -Wextra)
if(PMG_SANITIZE)
    add_compile_options(-fsanitize=address,undefined -fno-omit-frame-pointer)
    add_link_options(-fsanitize=address,undefined)
endif()

file(GLOB PMG_LIB_SOURCES CONFIGURE_DEPENDS
    ${CMAKE_CURRENT_SOURCE_DIR}/src/core/*.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/compose/*.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/fx/*.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/perform/*.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/studio/*.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/plugins/*.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/plugins/*/*.cpp)

add_library(pmg STATIC ${PMG_LIB_SOURCES})
target_include_directories(pmg PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_compile_options(pmg PRIVATE ${PMG_WARNINGS})
find_package(Threads REQUIRED)
target_link_libraries(pmg PUBLIC Threads::Threads)

# Command-line tools (tools/<name>.cpp)
set(PMG_TOOLS plugin_smoke sf2tool voice_check pmg_dsp fx_check perform_check pmg_idioms studio_check sd_compose)
foreach(t IN LISTS PMG_TOOLS)
    add_executable(${t} tools/${t}.cpp)
    target_link_libraries(${t} PRIVATE pmg)
    target_compile_options(${t} PRIVATE ${PMG_WARNINGS})
endforeach()

if(PMG_BUILD_TESTS)
    enable_testing()
    add_test(NAME plugin_smoke COMMAND plugin_smoke)
    add_test(NAME voice_check COMMAND voice_check)
    add_executable(pyrandom_parity tests/pyrandom_parity/t.cpp)
    target_link_libraries(pyrandom_parity PRIVATE pmg)
endif()

install(TARGETS pmg ${PMG_TOOLS} RUNTIME DESTINATION bin ARCHIVE DESTINATION lib)
install(DIRECTORY include/pmg DESTINATION include)

# app icon (assets/icon, made by tools/icon/make_icons.py from assets/icon/source_artwork.jpg)
install(DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/assets/icon/hicolor/ DESTINATION share/icons/hicolor)
install(FILES ${CMAKE_CURRENT_SOURCE_DIR}/assets/icon/app.ico ${CMAKE_CURRENT_SOURCE_DIR}/assets/icon/png/icon_512.png
        DESTINATION share/shattered-dreams-music-studio)
