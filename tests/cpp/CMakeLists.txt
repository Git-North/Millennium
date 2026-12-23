set(TEST_SOURCES
  ffi_recorder_test.cc
  test_encoding.cc
  test_crash_timestamp.cc
  test_target_url.cc
  test_sdk_ready.cc
  plugin_deps_test.cc
  test_theme_class_remapper.cc
  test_vfs_access.cc
  test_ffi_access.cc
  ${CMAKE_SOURCE_DIR}/src/mep/ffi_recorder.cc
  ${CMAKE_SOURCE_DIR}/src/engine/target_url.cc
  ${CMAKE_SOURCE_DIR}/src/mep/sdk_ready_bus.cc
  ${CMAKE_SOURCE_DIR}/src/engine/plugin_deps.cc
  ${CMAKE_SOURCE_DIR}/src/engine/theme_class_remapper.cc
  ${CMAKE_SOURCE_DIR}/src/engine/vfs_access.cc
  ${CMAKE_SOURCE_DIR}/src/engine/ffi_access.cc
  ${CMAKE_SOURCE_DIR}/src/util/semver.cc
)

add_executable(millennium_cpp_tests ${TEST_SOURCES})
target_compile_features(millennium_cpp_tests PRIVATE cxx_std_23)

target_include_directories(millennium_cpp_tests PRIVATE
  ${CMAKE_SOURCE_DIR}/src
  ${CMAKE_SOURCE_DIR}/src/include
)

target_link_libraries(millennium_cpp_tests PRIVATE Catch2::Catch2WithMain libcurl nlohmann_json::nlohmann_json)

include(Catch)
catch_discover_tests(millennium_cpp_tests)

add_subdirectory(cdp_shutdown)
add_subdirectory(http_shutdown)
add_subdirectory(inline_hook)

if(UNIX)
  add_subdirectory(posix_lifecycle)
  add_subdirectory(logger_concurrency)
  add_subdirectory(child_shutdown)
endif()
add_subdirectory(reader_shutdown)

if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  find_package(Threads REQUIRED)
  add_executable(millennium_loopback_test
    test_loopback_ipc.cc
    ${CMAKE_SOURCE_DIR}/src/instrumentation/internal/loopback_ipc.cc
    ${CMAKE_SOURCE_DIR}/src/instrumentation/internal/patch_registry.cc
    ${CMAKE_SOURCE_DIR}/src/mep/patch_stream_recorder.cc
    ${CMAKE_SOURCE_DIR}/src/system/logger.cc
    ${CMAKE_SOURCE_DIR}/src/engine/cmdline_api.cc
  )
  target_compile_features(millennium_loopback_test PRIVATE cxx_std_23)
  target_compile_definitions(millennium_loopback_test PRIVATE GIT_COMMIT_HASH="test" MILLENNIUM_VERSION="test")
  target_include_directories(millennium_loopback_test PRIVATE ${CMAKE_SOURCE_DIR}/src/include)
  target_link_libraries(millennium_loopback_test PRIVATE Threads::Threads nlohmann_json::nlohmann_json ${CMAKE_DL_LIBS})
  add_test(NAME loopback_updates COMMAND millennium_loopback_test)
  set_tests_properties(loopback_updates PROPERTIES TIMEOUT 10)
endif()

if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND (MILLENNIUM_LINUX_X64 OR MILLENNIUM_NIX_64BIT))
  add_subdirectory(linux_rt3)
endif()

if(APPLE AND MILLENNIUM_BUILD_MAIN)
  add_executable(millennium_cdp_tests test_cdp_shutdown.cc test_network_hook_session.cc)
  target_compile_features(millennium_cdp_tests PRIVATE cxx_std_23)
  target_include_directories(millennium_cdp_tests PRIVATE ${CMAKE_SOURCE_DIR}/src/include)
  target_link_libraries(millennium_cdp_tests PRIVATE Millennium Catch2::Catch2WithMain nlohmann_json::nlohmann_json)
  add_test(NAME millennium_cdp_tests COMMAND millennium_cdp_tests)
  set_tests_properties(millennium_cdp_tests PROPERTIES TIMEOUT 15)
endif()

if(UNIX AND MILLENNIUM_BUILD_MAIN)
  add_executable(millennium_plugin_loading_tests test_plugin_loading.cc)
  target_compile_features(millennium_plugin_loading_tests PRIVATE cxx_std_23)
  target_include_directories(millennium_plugin_loading_tests PRIVATE ${CMAKE_SOURCE_DIR}/src/include)
  target_compile_definitions(millennium_plugin_loading_tests PRIVATE GIT_COMMIT_HASH="test") # logger.h needs it
  target_link_libraries(millennium_plugin_loading_tests PRIVATE Millennium Catch2::Catch2WithMain nlohmann_json::nlohmann_json)
  if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    # Millennium's Linux library contains its own C++ runtime. Keep it from picking up this program's copy of
    # std::regex and the like, which crashes when plugins add browser hooks.
    target_link_options(millennium_plugin_loading_tests PRIVATE "LINKER:--version-script=${CMAKE_CURRENT_SOURCE_DIR}/no_exports.map")
  endif()
  # Most of the tests start plugins in the real host.
  add_dependencies(millennium_plugin_loading_tests ${MILLENNIUM_RTB_NAME})
  add_test(NAME millennium_plugin_loading_tests COMMAND millennium_plugin_loading_tests)
  # Keeps the tests away from the user's own plugins and config.
  file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/plugin_loading_home")
  set_tests_properties(millennium_plugin_loading_tests PROPERTIES TIMEOUT 30
    ENVIRONMENT "HOME=${CMAKE_CURRENT_BINARY_DIR}/plugin_loading_home")
endif()

if(APPLE AND MILLENNIUM_BUILD_MAIN)
  add_executable(millennium_macos_connector_tests test_macos_cdp_connector.cc)
  target_compile_features(millennium_macos_connector_tests PRIVATE cxx_std_23)
  target_include_directories(millennium_macos_connector_tests PRIVATE ${CMAKE_SOURCE_DIR}/src/include)
  target_link_libraries(millennium_macos_connector_tests PRIVATE Millennium Catch2::Catch2WithMain nlohmann_json::nlohmann_json)
  # Each connector test owns the process-wide socket paths and termination state.
  foreach(test_name IN ITEMS
      "macOS connector exits without a Helper"
      "macOS CDP can connect and stop with a full loopback socket"
      "macOS CDP accepts a new Helper after the previous one exits")
    add_test(NAME "${test_name}" COMMAND millennium_macos_connector_tests "${test_name}")
    set_tests_properties("${test_name}" PROPERTIES TIMEOUT 15)
  endforeach()
endif()

if(UNIX AND MILLENNIUM_BUILD_MAIN)
  add_executable(millennium_plugin_http_tests test_plugin_http.cc)
  target_compile_features(millennium_plugin_http_tests PRIVATE cxx_std_23)
  target_include_directories(millennium_plugin_http_tests PRIVATE ${CMAKE_SOURCE_DIR}/src/include)
  target_compile_definitions(millennium_plugin_http_tests PRIVATE GIT_COMMIT_HASH="test") # logger.h needs it
  target_link_libraries(millennium_plugin_http_tests PRIVATE Millennium Catch2::Catch2WithMain nlohmann_json::nlohmann_json)
  # Starts a plugin in the real host.
  add_dependencies(millennium_plugin_http_tests ${MILLENNIUM_RTB_NAME})
  file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/plugin_http_home")
  foreach(test_name IN ITEMS
      "a plugin's http.get ends when Steam quits"
      "a plugin's http.download ends when Steam quits")
    add_test(NAME "${test_name}" COMMAND millennium_plugin_http_tests "${test_name}")
    set_tests_properties("${test_name}" PROPERTIES TIMEOUT 30
      ENVIRONMENT "HOME=${CMAKE_CURRENT_BINARY_DIR}/plugin_http_home;NO_PROXY=*;no_proxy=*")
  endforeach()
endif()

add_executable(sdk_health sdk_health.cc)
target_compile_features(sdk_health PRIVATE cxx_std_23)
target_link_libraries(sdk_health PRIVATE nlohmann_json::nlohmann_json)
