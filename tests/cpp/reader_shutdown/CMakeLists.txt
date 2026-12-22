get_filename_component(_millennium_root "${CMAKE_CURRENT_SOURCE_DIR}/../../.." ABSOLUTE)
find_package(Threads REQUIRED)

# Uses the real PluginProcess and IPC framing on every platform; only logging is replaced. No process is started.
add_executable(millennium_reader_shutdown_tests
  reader_shutdown_test.cc
  "${_millennium_root}/src/engine/child_process.cc"
  "${_millennium_root}/src/mep/crash_event_bus.cc"
)
target_compile_features(millennium_reader_shutdown_tests PRIVATE cxx_std_23)
target_include_directories(millennium_reader_shutdown_tests BEFORE PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}/../child_shutdown/stubs"
  "${_millennium_root}/src/include"
)
target_link_libraries(millennium_reader_shutdown_tests PRIVATE Catch2::Catch2WithMain nlohmann_json::nlohmann_json Threads::Threads)
if(WIN32)
  target_compile_definitions(millennium_reader_shutdown_tests PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
  target_link_libraries(millennium_reader_shutdown_tests PRIVATE ws2_32 psapi)
endif()

# A reader that never wakes can't be joined, so each case gets its own process.
foreach(_test_name IN ITEMS
    "shutdown() wakes a reader that waits for a message"
    "shutdown() wakes a reader in the middle of a message"
    "stopping a backend ends its waiting reader"
    "a backend's socket stays open while its reader works")
  add_test(NAME "${_test_name}" COMMAND millennium_reader_shutdown_tests "${_test_name}")
  set_tests_properties("${_test_name}" PROPERTIES TIMEOUT 15)
endforeach()
