get_filename_component(_millennium_root "${CMAKE_CURRENT_SOURCE_DIR}/../../.." ABSOLUTE)
find_package(Threads REQUIRED)

# Uses the real http.cc, libcurl and shutdown flags. Built from source rather than linked against Millennium,
# whose Linux build contains its own C++ runtime, which clashes with the futures used here.
add_executable(millennium_http_shutdown_tests
  http_shutdown_test.cc
  "${_millennium_root}/src/system/http.cc"
)
target_compile_features(millennium_http_shutdown_tests PRIVATE cxx_std_23)
target_include_directories(millennium_http_shutdown_tests BEFORE PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}/stubs"
  "${CMAKE_CURRENT_SOURCE_DIR}/.."
  "${_millennium_root}/src/include"
)
target_compile_definitions(millennium_http_shutdown_tests PRIVATE MILLENNIUM_VERSION="test") # for the user agent
target_link_libraries(millennium_http_shutdown_tests PRIVATE
  Catch2::Catch2WithMain libcurl nlohmann_json::nlohmann_json Threads::Threads)
if(WIN32)
  target_compile_definitions(millennium_http_shutdown_tests PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
  target_link_libraries(millennium_http_shutdown_tests PRIVATE ws2_32)
endif()

# Each case sets a process-wide shutdown flag, so each needs its own process.
foreach(_test_name IN ITEMS
    "Http::Get stops waiting once Millennium terminates"
    "Http::Get stops waiting once the frontend disconnects"
    "Http::Post stops waiting once Millennium terminates"
    "Http::DownloadWithProgress stops once Millennium terminates")
  add_test(NAME "${_test_name}" COMMAND millennium_http_shutdown_tests "${_test_name}")
  set_tests_properties("${_test_name}" PROPERTIES TIMEOUT 20 ENVIRONMENT "NO_PROXY=*;no_proxy=*")
endforeach()
