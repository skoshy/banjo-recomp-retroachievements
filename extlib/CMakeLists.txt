cmake_minimum_required(VERSION 3.20)
project(bk_retroachievements_extlib LANGUAGES C CXX)

set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

option(RA_BUILD_TESTS "Build extlib verification tests" ON)

set(REPO_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/..")
set(RCHEEVOS_DIR "${REPO_ROOT}/thirdparty/rcheevos")

# rcheevos static library (C11)
file(GLOB RCHEEVOS_CORE_SRCS "${RCHEEVOS_DIR}/src/rcheevos/*.c")
file(GLOB RCHEEVOS_API_SRCS  "${RCHEEVOS_DIR}/src/rapi/*.c")
file(GLOB RCHEEVOS_HASH_SRCS "${RCHEEVOS_DIR}/src/rhash/*.c")

add_library(rcheevos STATIC
    ${RCHEEVOS_CORE_SRCS}
    ${RCHEEVOS_API_SRCS}
    ${RCHEEVOS_HASH_SRCS}
    "${RCHEEVOS_DIR}/src/rc_client.c"
    "${RCHEEVOS_DIR}/src/rc_compat.c"
    "${RCHEEVOS_DIR}/src/rc_util.c"
    "${RCHEEVOS_DIR}/src/rc_version.c"
)

target_include_directories(rcheevos PUBLIC
    "${RCHEEVOS_DIR}/include"
)
target_include_directories(rcheevos PRIVATE
    "${RCHEEVOS_DIR}/src"
)
target_compile_definitions(rcheevos PUBLIC
    RC_CLIENT_SUPPORTS_HASH=1
    RC_DISABLE_LUA=1
)

if (MSVC)
    target_compile_options(rcheevos PRIVATE /W3 /D_CRT_SECURE_NO_WARNINGS)
else()
    target_compile_options(rcheevos PRIVATE -Wall -Wextra -Wno-unused-parameter)
endif()

# Native external library loaded by N64ModernRuntime (no 'lib' prefix!)
add_library(bk_retroachievements_extlib SHARED
    src/platform_info.cpp
    src/http_client.cpp
    src/token_store.cpp
    src/offline_store.cpp
    src/badge_cache.cpp
    src/keyboard_input.cpp
    src/ra_engine.cpp
    src/exports.cpp
)

set_target_properties(bk_retroachievements_extlib PROPERTIES
    PREFIX ""
    OUTPUT_NAME "bk_retroachievements_extlib"
)

target_include_directories(bk_retroachievements_extlib PUBLIC
    "${REPO_ROOT}/include"
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
)
target_include_directories(bk_retroachievements_extlib PRIVATE
    "${REPO_ROOT}/thirdparty/stb"
)

target_link_libraries(bk_retroachievements_extlib PRIVATE rcheevos)

if (WIN32)
    target_link_libraries(bk_retroachievements_extlib PRIVATE winhttp)
else()
    find_package(CURL REQUIRED)
    find_package(Threads REQUIRED)
    target_link_libraries(bk_retroachievements_extlib PRIVATE CURL::libcurl Threads::Threads)
    if (NOT APPLE)
        target_link_libraries(bk_retroachievements_extlib PRIVATE dl)
    endif()
endif()

if (MSVC)
    target_compile_options(bk_retroachievements_extlib PRIVATE /W4 /D_CRT_SECURE_NO_WARNINGS)
else()
    target_compile_options(bk_retroachievements_extlib PRIVATE -Wall -Wextra -Werror=return-type)
endif()

if (RA_BUILD_TESTS)
    enable_testing()
    add_executable(ra_extlib_tests
        tests/test_main.cpp
        src/ra_engine.cpp
        src/badge_cache.cpp
        src/token_store.cpp
        src/offline_store.cpp
        src/http_client.cpp
        src/platform_info.cpp
    )
    target_include_directories(ra_extlib_tests PRIVATE
        "${REPO_ROOT}/include"
        "${CMAKE_CURRENT_SOURCE_DIR}/src"
        "${REPO_ROOT}/thirdparty/stb"
    )
    target_link_libraries(ra_extlib_tests PRIVATE rcheevos)
    if (WIN32)
        target_link_libraries(ra_extlib_tests PRIVATE winhttp ws2_32)
    else()
        target_link_libraries(ra_extlib_tests PRIVATE CURL::libcurl Threads::Threads)
        if (NOT APPLE)
            target_link_libraries(ra_extlib_tests PRIVATE dl)
        endif()
    endif()
    add_dependencies(ra_extlib_tests bk_retroachievements_extlib)
    target_compile_definitions(ra_extlib_tests PRIVATE
        RA_TEST_EXTLIB_PATH="$<TARGET_FILE:bk_retroachievements_extlib>"
    )
    add_test(NAME ra_extlib_tests COMMAND ra_extlib_tests)

    add_executable(ra_offline_tests
        tests/test_offline.cpp
        src/offline_store.cpp
        src/ra_engine.cpp
        src/badge_cache.cpp
        src/token_store.cpp
        src/http_client.cpp
        src/platform_info.cpp
    )
    target_include_directories(ra_offline_tests PRIVATE
        "${REPO_ROOT}/include"
        "${CMAKE_CURRENT_SOURCE_DIR}/src"
        "${REPO_ROOT}/thirdparty/stb"
    )
    target_link_libraries(ra_offline_tests PRIVATE rcheevos)
    if (WIN32)
        target_link_libraries(ra_offline_tests PRIVATE winhttp ws2_32)
    else()
        target_link_libraries(ra_offline_tests PRIVATE CURL::libcurl Threads::Threads)
        if (NOT APPLE)
            target_link_libraries(ra_offline_tests PRIVATE dl)
        endif()
    endif()
    add_dependencies(ra_offline_tests bk_retroachievements_extlib)
    target_compile_definitions(ra_offline_tests PRIVATE
        RA_TEST_EXTLIB_PATH="$<TARGET_FILE:bk_retroachievements_extlib>"
    )
    add_test(NAME ra_offline_tests COMMAND ra_offline_tests)

    add_executable(ra_keyboard_tests
        tests/test_keyboard.cpp
        src/keyboard_input.cpp
    )
    target_include_directories(ra_keyboard_tests PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/src"
    )
    if (NOT WIN32)
        target_link_libraries(ra_keyboard_tests PRIVATE Threads::Threads)
        if (NOT APPLE)
            target_link_libraries(ra_keyboard_tests PRIVATE dl)
        endif()
    endif()
    add_test(NAME ra_keyboard_tests COMMAND ra_keyboard_tests)

    add_executable(ra_overlay_tests
        tests/test_overlay_login.c
        "${REPO_ROOT}/src/ra_overlay.c"
    )
    target_include_directories(ra_overlay_tests PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/host_stubs"
        "${REPO_ROOT}/include"
        "${REPO_ROOT}/src"
    )
    if (MSVC)
        target_compile_definitions(ra_overlay_tests PRIVATE _CRT_SECURE_NO_WARNINGS)
    else()
        target_compile_options(ra_overlay_tests PRIVATE -Wall -Wextra -Wno-unused-parameter)
    endif()
    add_test(NAME ra_overlay_tests COMMAND ra_overlay_tests)

    add_executable(ra_textures_tests
        tests/test_textures.c
        "${REPO_ROOT}/src/ra_textures.c"
    )
    target_include_directories(ra_textures_tests PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/host_stubs"
        "${REPO_ROOT}/include"
        "${REPO_ROOT}/src"
    )
    if (MSVC)
        target_compile_definitions(ra_textures_tests PRIVATE _CRT_SECURE_NO_WARNINGS)
        target_compile_options(ra_textures_tests PRIVATE
            "/FI${CMAKE_CURRENT_SOURCE_DIR}/tests/host_stubs/modding.h")
    else()
        target_compile_options(ra_textures_tests PRIVATE
            -Wall -Wextra -Wno-unused-parameter
            -include "${CMAKE_CURRENT_SOURCE_DIR}/tests/host_stubs/modding.h")
    endif()
    add_test(NAME ra_textures_tests COMMAND ra_textures_tests)
endif()
