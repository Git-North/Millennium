cmake_minimum_required(VERSION 3.21)

include(FetchContent)
if(DISTRO_NIX)
    set(FETCHCONTENT_FULLY_DISCONNECTED ON)
    FetchContent_Declare(Catch2 SOURCE_DIR "${MILLENNIUM_BASE}/deps/catch2")
else()
    FetchContent_Declare(Catch2
    URL "file://${MILLENNIUM_BASE}/thirdparty/catch2-v3.5.3.tar.gz"
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
  )
endif()
set(CMAKE_MESSAGE_LOG_LEVEL WARNING)
FetchContent_MakeAvailable(Catch2)
set(CMAKE_MESSAGE_LOG_LEVEL STATUS)
list(APPEND CMAKE_MODULE_PATH ${catch2_SOURCE_DIR}/extras)

add_subdirectory(cpp)

find_program(JQ_EXECUTABLE jq)
if(UNIX AND JQ_EXECUTABLE)
    add_test(NAME linux_install_platforms
        COMMAND /bin/bash "${CMAKE_CURRENT_SOURCE_DIR}/linux/install_platforms.sh" "${CMAKE_SOURCE_DIR}/scripts/install.sh")
endif()

if(MILLENNIUM_BUILD_MAIN)
    add_subdirectory(lua)
    if(APPLE)
        # The real bootstrap with a short exit deadline, so the test need not wait 15 s for the watchdog.
        add_library(millennium_exit_test_bootstrap SHARED "${CMAKE_SOURCE_DIR}/src/bootstrap/macos/dylib_bootstrap.cc")
        target_compile_features(millennium_exit_test_bootstrap PRIVATE cxx_std_23)
        target_compile_definitions(millennium_exit_test_bootstrap PRIVATE
            __MILLENNIUM_OUTPUT_NAME__="${MILLENNIUM_OUTPUT_NAME}"
            __MILLENNIUM_HOOK_HELPER_OUTPUT_NAME__="${MILLENNIUM_HOOK_HELPER_OUTPUT_NAME}"
            __MILLENNIUM_CHILD_HOOK_OUTPUT_NAME__="${MILLENNIUM_CHILD_HOOK_OUTPUT_NAME}"
            MILLENNIUM_EXIT_DEADLINE_SECONDS=2)
        add_test(NAME macos_runtime_update
            COMMAND /bin/bash "${CMAKE_CURRENT_SOURCE_DIR}/macos/runtime_update.sh"
                    "$<TARGET_FILE_DIR:Millennium>" "${CMAKE_C_COMPILER}" ${CMAKE_OSX_ARCHITECTURES})
        add_test(NAME macos_runtime_exit
            COMMAND /bin/bash "${CMAKE_CURRENT_SOURCE_DIR}/macos/runtime_exit.sh"
                    "$<TARGET_FILE:millennium_exit_test_bootstrap>" "${CMAKE_C_COMPILER}" ${CMAKE_OSX_ARCHITECTURES})
        set_tests_properties(macos_runtime_exit PROPERTIES TIMEOUT 30)
        add_test(NAME macos_install_failures
            COMMAND /bin/bash "${CMAKE_CURRENT_SOURCE_DIR}/macos/runtime_install.sh"
                    "$<TARGET_FILE_DIR:Millennium>")
    endif()
endif()

if(MILLENNIUM_BUILD_TESTS)
    add_subdirectory("${CMAKE_SOURCE_DIR}/src/typescript/tests/ffi" ffi)
endif()

if(MILLENNIUM_RUN_TESTS_ON_BUILD)
    set(_run_tests_deps millennium_cpp_tests millennium_cdp_shutdown_test millennium_reader_shutdown_tests millennium_http_shutdown_tests millennium_inline_hook_test)
    if(UNIX)
        list(APPEND _run_tests_deps millennium_posix_lifecycle_test millennium_logger_concurrency_test millennium_child_shutdown_test)
    endif()
    if(TARGET millennium_cdp_tests)
        list(APPEND _run_tests_deps millennium_cdp_tests)
    endif()
    if(TARGET millennium_plugin_loading_tests)
        list(APPEND _run_tests_deps millennium_plugin_loading_tests)
    endif()
    if(TARGET millennium_macos_connector_tests)
        list(APPEND _run_tests_deps millennium_macos_connector_tests)
    endif()
    if(TARGET millennium_plugin_http_tests)
        list(APPEND _run_tests_deps millennium_plugin_http_tests)
    endif()
    if(MILLENNIUM_BUILD_MAIN)
        list(APPEND _run_tests_deps millennium_lua_tests Millennium)
        if(APPLE)
            list(APPEND _run_tests_deps macos_runtime millennium_exit_test_bootstrap)
        endif()
    endif()
    if(TARGET millennium_loopback_test)
        list(APPEND _run_tests_deps millennium_loopback_test)
    endif()
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND (MILLENNIUM_LINUX_X64 OR MILLENNIUM_NIX_64BIT))
        list(APPEND _run_tests_deps millennium_rt3_test_proxy millennium_rt3_test_client millennium_pvs64_test)
        if(TARGET libmillennium_pvs64)
            list(APPEND _run_tests_deps libmillennium_pvs64)
        else()
            list(APPEND _run_tests_deps millennium_pvs64_test_binary)
        endif()
    endif()

    add_custom_target(run_all_tests ALL
    COMMAND ${CMAKE_COMMAND}
      -D "CTEST=${CMAKE_CTEST_COMMAND}"
      -D "CONFIG=$<CONFIG>"
      -D "WORKING_DIR=${CMAKE_BINARY_DIR}"
      -P "${CMAKE_SOURCE_DIR}/scripts/cmake/run_tests.cmake"
    WORKING_DIRECTORY ${CMAKE_BINARY_DIR}
    DEPENDS ${_run_tests_deps}
    COMMENT "[MLNM] Testing Millennium API..."
    USES_TERMINAL
  )
endif()
