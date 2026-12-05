cmake_minimum_required(VERSION 3.24)
project(StillTerminal VERSION 0.0.7 LANGUAGES CXX RC)

if(NOT WIN32 OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
  message(FATAL_ERROR "Still Terminal targets Windows x64.")
endif()

set(GHOSTTY_ROOT "" CACHE PATH "Verified libghostty-vt 1.0.2 Windows release directory")
find_path(GHOSTTY_INCLUDE ghostty/vt.h PATHS "${GHOSTTY_ROOT}/include" NO_DEFAULT_PATH REQUIRED)
find_file(GHOSTTY_IMPORT ghostty-vt.lib PATHS "${GHOSTTY_ROOT}/lib" NO_DEFAULT_PATH REQUIRED)
find_file(GHOSTTY_DLL ghostty-vt.dll PATHS "${GHOSTTY_ROOT}/bin" NO_DEFAULT_PATH REQUIRED)

configure_file(src/still.manifest.in still.manifest @ONLY)
configure_file(config.ini.example still-default.ini @ONLY NEWLINE_STYLE CRLF)
configure_file(src/still.rc.in still.rc @ONLY)
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/still-version.txt" "${PROJECT_VERSION}\n")

function(add_still_window target)
  add_executable(${target} WIN32 src/main.cpp src/config.cpp src/terminal.cpp src/graphics.cpp
    "${CMAKE_CURRENT_BINARY_DIR}/still.rc")
  target_compile_features(${target} PRIVATE cxx_std_20)
  target_compile_definitions(${target} PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX
    _WIN32_WINNT=0x0A00 WINVER=0x0A00)
  target_include_directories(${target} PRIVATE "${GHOSTTY_INCLUDE}")
  target_link_libraries(${target} PRIVATE "${GHOSTTY_IMPORT}" d3d11 dxgi d2d1 dwrite dwmapi
    imm32 comctl32 comdlg32 shell32 advapi32 shlwapi user32 gdi32 ole32)
  if(MSVC)
    target_compile_options(${target} PRIVATE $<$<COMPILE_LANGUAGE:CXX>:/W4> $<$<COMPILE_LANGUAGE:CXX>:/utf-8>)
    set_property(TARGET ${target} PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
    target_link_options(${target} PRIVATE /MANIFEST:NO)
  elseif(MINGW)
    target_link_options(${target} PRIVATE -municode -static)
  endif()
  add_custom_command(TARGET ${target} POST_BUILD COMMAND "${CMAKE_COMMAND}" -E copy_if_different
    "${GHOSTTY_DLL}" "$<TARGET_FILE_DIR:${target}>")
endfunction()

add_still_window(Still)
install(TARGETS Still RUNTIME DESTINATION .)
install(FILES "${GHOSTTY_DLL}" config.ini.example README.md README.zh-CN.md
  LICENSE THIRD-PARTY-LICENSES.txt DESTINATION .)

include(CTest)
if(BUILD_TESTING)
  add_executable(still-smoke WIN32 tests/smoke.cpp src/config.cpp src/terminal.cpp)
  target_compile_features(still-smoke PRIVATE cxx_std_20)
  target_compile_definitions(still-smoke PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX
    _WIN32_WINNT=0x0A00 WINVER=0x0A00)
  target_include_directories(still-smoke PRIVATE src "${GHOSTTY_INCLUDE}")
  target_link_libraries(still-smoke PRIVATE "${GHOSTTY_IMPORT}" advapi32 user32 shell32)
  if(MSVC)
    target_compile_options(still-smoke PRIVATE /W4 /utf-8)
    set_property(TARGET still-smoke PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
  endif()
  add_custom_command(TARGET still-smoke POST_BUILD COMMAND "${CMAKE_COMMAND}" -E copy_if_different
    "${GHOSTTY_DLL}" "$<TARGET_FILE_DIR:still-smoke>")
  add_test(NAME git-bash-integration COMMAND still-smoke)

  add_still_window(still-window-tests)
  target_include_directories(still-window-tests PRIVATE tests)
  target_compile_definitions(still-window-tests PRIVATE STILL_WINDOW_TESTS)
  set_target_properties(still-window-tests PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/window-tests")
  add_test(NAME window-regressions COMMAND still-window-tests)
  set_tests_properties(git-bash-integration window-regressions PROPERTIES TIMEOUT 45)
endif()
