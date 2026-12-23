cmake_minimum_required(VERSION 3.21)

# Also builds on its own, to run on systems Millennium itself isn't built for, such as ARM Linux with 16 KB pages.
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
  project(MillenniumInlineHookTest LANGUAGES C)
  enable_testing()
endif()

add_executable(millennium_inline_hook_test inline_hook_test.c)
target_include_directories(millennium_inline_hook_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../../../thirdparty")
if(WIN32)
  target_link_libraries(millennium_inline_hook_test PRIVATE dbghelp)
else()
  target_link_libraries(millennium_inline_hook_test PRIVATE ${CMAKE_DL_LIBS})
endif()

foreach(_mode protection hook)
  add_test(NAME inline_hook_${_mode} COMMAND millennium_inline_hook_test ${_mode})
  set_tests_properties(inline_hook_${_mode} PROPERTIES TIMEOUT 10 SKIP_RETURN_CODE 77)
endforeach()
