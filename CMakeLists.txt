cmake_minimum_required(VERSION 3.24)
project(StillTerminal VERSION 0.1.0 LANGUAGES C CXX RC)
if(CMAKE_VS_WINDOWS_TARGET_PLATFORM_VERSION VERSION_LESS "10.0.26100.0")
  message(FATAL_ERROR "Still requires Windows SDK 10.0.26100.0 or newer.")
endif()
set(STILL_VERSION_SUFFIX "-alpha.7")
set(STILL_RELEASE_VERSION "${PROJECT_VERSION}${STILL_VERSION_SUFFIX}")
set(STILL_FILE_FLAGS 0)
if(STILL_VERSION_SUFFIX)
  set(STILL_FILE_FLAGS VS_FF_PRERELEASE)
endif()

if(NOT MSVC OR NOT WIN32 OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8 OR
   NOT CMAKE_CXX_COMPILER_ARCHITECTURE_ID MATCHES "^(x64|ARM64)$")
  message(FATAL_ERROR "Still Terminal targets Windows x64 and ARM64 with MSVC.")
endif()

if(CMAKE_CXX_COMPILER_ARCHITECTURE_ID STREQUAL "ARM64")
  set(STILL_ARCH arm64)
  set(STILL_MANIFEST_ARCH arm64)
  set(GHOSTTY_ARCH aarch64)
  set(PIN_SUFFIX "-arm64")
else()
  set(STILL_ARCH x64)
  set(STILL_MANIFEST_ARCH amd64)
  set(GHOSTTY_ARCH x86_64)
  set(PIN_SUFFIX "")
endif()

function(validate_dependency_pin name version)
  if(NOT version MATCHES "^[0-9]+\\.[0-9]+\\.[0-9]+$")
    message(FATAL_ERROR "Invalid ${name} dependency version.")
  endif()
  foreach(digest IN LISTS ARGN)
    string(LENGTH "${digest}" length)
    if(NOT length EQUAL 64 OR NOT digest MATCHES "^[a-f0-9]+$")
      message(FATAL_ERROR "Invalid ${name} dependency SHA-256.")
    endif()
  endforeach()
endfunction()

set(GHOSTTY_METADATA "${CMAKE_CURRENT_SOURCE_DIR}/ghostty-dependency${PIN_SUFFIX}.json" CACHE FILEPATH "Ghostty dependency manifest")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${GHOSTTY_METADATA}")
file(READ "${GHOSTTY_METADATA}" GHOSTTY_PIN)
string(JSON GHOSTTY_VERSION GET "${GHOSTTY_PIN}" version)
string(JSON GHOSTTY_DLL_EXPECTED_HASH GET "${GHOSTTY_PIN}" dllSha256)
string(JSON GHOSTTY_ARCHIVE_HASH GET "${GHOSTTY_PIN}" archiveSha256)
validate_dependency_pin(Ghostty "${GHOSTTY_VERSION}" "${GHOSTTY_DLL_EXPECTED_HASH}" "${GHOSTTY_ARCHIVE_HASH}")
set(GHOSTTY_ARCHIVE "" CACHE FILEPATH "Pinned libghostty-vt Windows ZIP")
if(NOT EXISTS "${GHOSTTY_ARCHIVE}" OR IS_DIRECTORY "${GHOSTTY_ARCHIVE}")
  message(FATAL_ERROR "Set GHOSTTY_ARCHIVE to the pinned libghostty-vt Windows ZIP.")
endif()
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${GHOSTTY_ARCHIVE}")
file(SHA256 "${GHOSTTY_ARCHIVE}" GHOSTTY_ACTUAL_ARCHIVE_HASH)
if(NOT GHOSTTY_ACTUAL_ARCHIVE_HASH STREQUAL GHOSTTY_ARCHIVE_HASH)
  message(FATAL_ERROR "Unexpected libghostty-vt archive SHA-256.")
endif()
set(GHOSTTY_VERIFIED_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/dependencies/${GHOSTTY_ARCHIVE_HASH}")
file(ARCHIVE_EXTRACT INPUT "${GHOSTTY_ARCHIVE}" DESTINATION "${GHOSTTY_VERIFIED_DIRECTORY}")
set(GHOSTTY_RELEASE "${GHOSTTY_VERIFIED_DIRECTORY}/ghostty-vt-${GHOSTTY_VERSION}-${GHOSTTY_ARCH}-windows-gnu")
set(GHOSTTY_INCLUDE "${GHOSTTY_RELEASE}/include")
set(GHOSTTY_IMPORT "${GHOSTTY_RELEASE}/lib/ghostty-vt.lib")
set(GHOSTTY_DLL "${GHOSTTY_RELEASE}/bin/ghostty-vt.dll")
set(GHOSTTY_LICENSE "${GHOSTTY_RELEASE}/LICENSE")
foreach(asset "${GHOSTTY_INCLUDE}/ghostty/vt.h" "${GHOSTTY_IMPORT}" "${GHOSTTY_DLL}" "${GHOSTTY_LICENSE}")
  if(NOT EXISTS "${asset}" OR IS_DIRECTORY "${asset}")
    message(FATAL_ERROR "Missing libghostty-vt release file: ${asset}")
  endif()
endforeach()
file(SHA256 "${GHOSTTY_DLL}" GHOSTTY_DLL_HASH)
if(NOT GHOSTTY_DLL_HASH STREQUAL GHOSTTY_DLL_EXPECTED_HASH)
  message(FATAL_ERROR "Unexpected libghostty-vt DLL SHA-256.")
endif()

set(CONPTY_METADATA "${CMAKE_CURRENT_SOURCE_DIR}/conpty-dependency${PIN_SUFFIX}.json" CACHE FILEPATH "ConPTY dependency manifest")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CONPTY_METADATA}")
file(READ "${CONPTY_METADATA}" CONPTY_PIN)
string(JSON CONPTY_VERSION GET "${CONPTY_PIN}" version)
string(JSON CONPTY_DLL_EXPECTED_HASH GET "${CONPTY_PIN}" dllSha256)
string(JSON CONPTY_HOST_EXPECTED_HASH GET "${CONPTY_PIN}" hostSha256)
string(JSON CONPTY_ARCHIVE_HASH GET "${CONPTY_PIN}" archiveSha256)
validate_dependency_pin(ConPTY "${CONPTY_VERSION}" "${CONPTY_DLL_EXPECTED_HASH}"
  "${CONPTY_HOST_EXPECTED_HASH}" "${CONPTY_ARCHIVE_HASH}")
set(CONPTY_ROOT "" CACHE PATH "Extracted Microsoft.Windows.Console.ConPTY NuGet package")
if(NOT CONPTY_ROOT)
  message(FATAL_ERROR "Set CONPTY_ROOT to the extracted Microsoft.Windows.Console.ConPTY package or use scripts/build.ps1.")
endif()
set(CONPTY_DLL "${CONPTY_ROOT}/runtimes/win-${STILL_ARCH}/native/conpty.dll")
set(CONPTY_HOST "${CONPTY_ROOT}/build/native/runtimes/${STILL_ARCH}/OpenConsole.exe")
file(SHA256 "${CONPTY_DLL}" CONPTY_DLL_HASH)
file(SHA256 "${CONPTY_HOST}" CONPTY_HOST_HASH)
if(NOT CONPTY_DLL_HASH STREQUAL CONPTY_DLL_EXPECTED_HASH OR NOT CONPTY_HOST_HASH STREQUAL CONPTY_HOST_EXPECTED_HASH)
  message(FATAL_ERROR "Unexpected Microsoft ConPTY runtime SHA-256.")
endif()

configure_file(scripts/still-integration.bash still-integration.bash @ONLY NEWLINE_STYLE UNIX)
set(SHELL_INTEGRATION_SCRIPTS
  "${CMAKE_CURRENT_BINARY_DIR}/still-integration.bash"
  "${CMAKE_CURRENT_SOURCE_DIR}/scripts/still-integration.ps1")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS scripts/still-integration.ps1)
file(READ scripts/still-integration.ps1 POWERSHELL_INTEGRATION)
# Trim source indentation before UTF-16/Base64 expansion on the Windows command line.
string(REGEX REPLACE "\n +" "\n" POWERSHELL_INTEGRATION "${POWERSHELL_INTEGRATION}")
# Keep individual UTF-16 literals below MSVC's limit.
string(REPLACE "\n" "\n)still\"\nLR\"still(" POWERSHELL_INTEGRATION "${POWERSHELL_INTEGRATION}")
configure_file(src/shell_integration.h.in shell_integration.h @ONLY)

option(STILL_ENABLE_ANALYSIS "Run MSVC static code analysis" OFF)
option(STILL_FUZZ_ASAN "Build the configuration fuzz test with AddressSanitizer" OFF)
set(STILL_MSVC_COMPILE_JOBS 1 CACHE STRING "Maximum concurrent MSVC compilations per target")
if(NOT STILL_MSVC_COMPILE_JOBS MATCHES "^[1-9][0-9]*$" OR STILL_MSVC_COMPILE_JOBS GREATER 65536)
  message(FATAL_ERROR "STILL_MSVC_COMPILE_JOBS must be between 1 and 65536.")
endif()

function(configure_still_compiler target)
  target_compile_features(${target} PRIVATE cxx_std_23)
  target_compile_definitions(${target} PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX
    _WIN32_WINNT=0x0A00 WINVER=0x0A00 NTDDI_VERSION=NTDDI_WIN11_GE
    STILL_VERSION=L"${STILL_RELEASE_VERSION}"
    STILL_VERSION_UTF8="${STILL_RELEASE_VERSION}")
  target_compile_options(${target} PRIVATE
    $<$<COMPILE_LANGUAGE:CXX>:/W4>
    $<$<COMPILE_LANGUAGE:CXX>:/utf-8>
    $<$<AND:$<COMPILE_LANGUAGE:CXX>,$<BOOL:${STILL_ENABLE_ANALYSIS}>>:/analyze>)
  if(STILL_MSVC_COMPILE_JOBS GREATER 1)
    target_compile_options(${target} PRIVATE $<$<COMPILE_LANGUAGE:C,CXX>:/MP${STILL_MSVC_COMPILE_JOBS}>)
  endif()
  set_property(TARGET ${target} PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
endfunction()

# Embed UTF-8 presets in every executable, including the headless tests.
file(GLOB presets CONFIGURE_DEPENDS RELATIVE "${CMAKE_CURRENT_SOURCE_DIR}/resources"
  "resources/*/*.ini")
set(entries "")
foreach(preset IN LISTS presets)
  set(path "${CMAKE_CURRENT_SOURCE_DIR}/resources/${preset}")
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${path}")
  file(READ "${path}" data)
  string(APPEND entries "{L\"${preset}\", R\"STILL(${data})STILL\"},\n")
endforeach()
file(CONFIGURE OUTPUT embedded_presets.inc CONTENT "@entries@" @ONLY)

# Shared objects use the same ABI in the app, the smoke suite and the window suite.
add_library(still_dependencies INTERFACE)
target_compile_definitions(still_dependencies INTERFACE GHOSTTY_DLL_SHA256="${GHOSTTY_DLL_EXPECTED_HASH}"
  GHOSTTY_EXPECTED_VERSION="${GHOSTTY_VERSION}"
  CONPTY_DLL_SHA256="${CONPTY_DLL_EXPECTED_HASH}" CONPTY_HOST_SHA256="${CONPTY_HOST_EXPECTED_HASH}"
  CONPTY_EXPECTED_VERSION="${CONPTY_VERSION}")
target_include_directories(still_dependencies INTERFACE src "${GHOSTTY_INCLUDE}" "${CMAKE_CURRENT_BINARY_DIR}")

function(add_still_objects target)
  add_library(${target} OBJECT ${ARGN})
  configure_still_compiler(${target})
  target_link_libraries(${target} PRIVATE still_dependencies)
endfunction()

add_still_objects(still_base src/base/benchmark.cpp src/base/diagnostics.cpp)
add_still_objects(still_platform src/platform/clipboard.cpp src/platform/terminal_runtime.cpp)
add_still_objects(still_config src/config/config.cpp src/config/font_catalog.cpp src/config/resources.cpp src/config/theme.cpp)
add_still_objects(still_commands src/commands/keymap.cpp)
add_still_objects(still_codecs src/terminal/keyboard.cpp src/terminal/kitty_image.cpp src/terminal/png.cpp src/terminal/sixel.cpp third_party/puff/puff.c)
target_include_directories(still_codecs PRIVATE third_party/puff)

# Test access changes class layouts. Compile each dependent module with its consumer's definitions.
function(add_still_variant consumer module)
  if(consumer STREQUAL "Still")
    set(target "still_${module}")
  else()
    set(target "${consumer}_${module}")
  endif()
  add_still_objects(${target} ${ARGN})
  if(consumer STREQUAL "still-window-tests")
    target_compile_definitions(${target} PRIVATE STILL_WINDOW_TESTS)
    target_include_directories(${target} PRIVATE tests)
    target_compile_options(${target} PRIVATE "$<$<CONFIG:Release>:/Z7>")
  elseif(consumer STREQUAL "still-smoke")
    target_compile_definitions(${target} PRIVATE STILL_SMOKE_TESTS)
  endif()
  target_link_libraries(${consumer} PRIVATE ${target})
endfunction()

function(configure_still_target target)
  configure_still_compiler(${target})
  add_still_variant(${target} session src/session/session_manager.cpp src/session/input_queue.cpp src/session/session_runtime.cpp)
  add_still_variant(${target} terminal src/terminal/inline_media.cpp src/terminal/kitty_protocol.cpp
    src/terminal/terminal_events.cpp src/terminal/terminal_text.cpp src/terminal/terminal_input.cpp
    src/terminal/terminal.cpp src/terminal/terminal_core.cpp src/terminal/terminal_frame.cpp src/terminal/terminal_graphics.cpp src/terminal/terminal_image_placement.cpp
    src/terminal/terminal_session.cpp src/terminal/terminal_snapshot.cpp)
  add_still_variant(${target} workspace src/workspace/workspace.cpp src/workspace/session_state.cpp)
  add_still_variant(${target} document src/config/config_document.cpp)
  target_link_libraries(${target} PRIVATE still_dependencies still_base still_platform still_config still_commands still_codecs
    "${GHOSTTY_IMPORT}" delayimp bcrypt crypt32 version windowscodecs
    ole32 oleaut32 runtimeobject mfplat mfreadwrite mfuuid shlwapi)
  target_link_options(${target} PRIVATE /DELAYLOAD:ghostty-vt.dll /DELAYLOAD:mfplat.dll /DELAYLOAD:mfreadwrite.dll)
endfunction()

set_source_files_properties(third_party/puff/puff.c PROPERTIES COMPILE_OPTIONS "/wd4244;/wd4324")

add_custom_target(still-shell-integration COMMAND "${CMAKE_COMMAND}" -E make_directory
  "${CMAKE_CURRENT_BINARY_DIR}/$<CONFIG>" COMMAND "${CMAKE_COMMAND}" -E copy_if_different
  ${SHELL_INTEGRATION_SCRIPTS} "${CMAKE_CURRENT_BINARY_DIR}/$<CONFIG>" VERBATIM)

configure_file(src/still.manifest.in still.manifest @ONLY)
configure_file(config.ini.example still-default.ini @ONLY NEWLINE_STYLE CRLF)
file(GLOB_RECURSE font_files CONFIGURE_DEPENDS "src/fonts/*.ttf" "src/fonts/*.otf")
set(FONT_RESOURCES "")
list(LENGTH font_files font_count)
set(font_id 301)
foreach(font IN LISTS font_files)
  string(APPEND FONT_RESOURCES "${font_id} RCDATA \"${font}\"\n")
  math(EXPR font_id "${font_id} + 1")
endforeach()
add_compile_definitions(STILL_FONT_COUNT=${font_count})
configure_file(src/still.rc.in still.rc @ONLY)
configure_file(THIRD-PARTY-LICENSES.txt.in THIRD-PARTY-LICENSES.txt @ONLY)
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/still-version.txt" "${STILL_RELEASE_VERSION}\n")
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/still-compiler.txt" "${CMAKE_CXX_COMPILER_ID} ${CMAKE_CXX_COMPILER_VERSION}\n")

function(add_still_window target)
  add_executable(${target} WIN32 "${CMAKE_CURRENT_BINARY_DIR}/still.rc")
  add_still_variant(${target} app src/app/main.cpp src/app/updates.cpp src/app/window_application.cpp)
  add_still_variant(${target} render src/render/graphics.cpp src/render/text_atlas.cpp)
  add_still_variant(${target} ui
    src/ui/accessibility.cpp src/ui/accessibility_text.cpp src/window.cpp src/ui/window_layout.cpp
    src/ui/window_commands.cpp src/ui/window_geometry.cpp src/ui/window_input.cpp src/ui/window_sessions.cpp src/ui/window_view.cpp src/ui/window_dialogs.cpp
    src/ui/window_chrome.cpp src/ui/window_edit.cpp src/ui/window_files.cpp src/ui/window_search.cpp
    src/ui/window_config.cpp src/ui/window_settings.cpp src/ui/window_image_viewer.cpp
    src/ui/window_benchmark.cpp)
  configure_still_target(${target})
  target_link_libraries(${target} PRIVATE d3d11 dxgi d2d1 dwrite dwmapi uxtheme
    imm32 comctl32 comdlg32 shell32 advapi32 user32 gdi32 ole32 oleaut32 uiautomationcore winhttp)
  target_link_options(${target} PRIVATE /MANIFEST:NO)
endfunction()

function(add_still_runtime target output)
  add_custom_target(${target} COMMAND "${CMAKE_COMMAND}" -E make_directory "${output}"
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different
      "${GHOSTTY_DLL}" "${CONPTY_DLL}" "${CONPTY_HOST}" "${output}" VERBATIM)
endfunction()

add_still_window(Still)
add_still_runtime(still-runtime "$<TARGET_FILE_DIR:Still>")
add_dependencies(Still still-shell-integration still-runtime)
set(payload_manifest "${CMAKE_CURRENT_SOURCE_DIR}/installer/payload.txt")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${payload_manifest}")
file(STRINGS "${payload_manifest}" payload_entries)
set(inno_files "")
foreach(entry IN LISTS payload_entries)
  string(REPLACE "|" ";" fields "${entry}")
  list(GET fields 0 path)
  list(GET fields 1 source)
  get_filename_component(directory "${path}" DIRECTORY)
  get_filename_component(filename "${path}" NAME)
  if(source STREQUAL "TARGET")
    install(TARGETS Still RUNTIME DESTINATION .)
  else()
    string(CONFIGURE "${source}" source @ONLY)
    if(directory STREQUAL "")
      set(directory ".")
    endif()
    install(FILES "${source}" DESTINATION "${directory}" RENAME "${filename}")
  endif()
  string(REPLACE "/" "\\" inno_path "${path}")
  set(inno_destination "{app}")
  if(NOT directory STREQUAL "" AND NOT directory STREQUAL ".")
    string(REPLACE "/" "\\" inno_directory "${directory}")
    string(APPEND inno_destination "\\${inno_directory}")
  endif()
  string(APPEND inno_files
    "Source: \"{#PayloadDir}\\${inno_path}\"; DestDir: \"${inno_destination}\"; Flags: ignoreversion\n")
endforeach()
file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/installer-files.iss" CONTENT "${inno_files}")

include(CTest)
if(BUILD_TESTING)
  add_executable(still-smoke tests/smoke.cpp)
  configure_still_target(still-smoke)
  add_dependencies(still-smoke still-shell-integration still-runtime)
  set(smoke_watchdog_seconds 80)
  set(powershell_startup_seconds 20)
  if(STILL_ARCH STREQUAL "arm64")
    set(powershell_startup_seconds 60)
  endif()
  # Budget the extra cold-start time only for tests that launch PowerShell.
  math(EXPR native_watchdog_seconds "${smoke_watchdog_seconds} + 2 * (${powershell_startup_seconds} - 20)")
  math(EXPR shell_watchdog_seconds "${smoke_watchdog_seconds} + 4 * (${powershell_startup_seconds} - 20)")
  math(EXPR native_ctest_seconds "${native_watchdog_seconds} + 10")
  math(EXPR shell_ctest_seconds "${shell_watchdog_seconds} + 10")
  math(EXPR smoke_ctest_seconds "${smoke_watchdog_seconds} + 10")
  target_compile_definitions(still-smoke PRIVATE STILL_SMOKE_TESTS
    STILL_POWERSHELL_STARTUP_SECONDS=${powershell_startup_seconds}
    STILL_NATIVE_WATCHDOG_SECONDS=${native_watchdog_seconds}
    STILL_SHELL_WATCHDOG_SECONDS=${shell_watchdog_seconds}
    STILL_SMOKE_WATCHDOG_SECONDS=${smoke_watchdog_seconds})
  target_include_directories(still-smoke PRIVATE src)
  target_link_libraries(still-smoke PRIVATE advapi32 user32 shell32 ws2_32)
  add_test(NAME ownership-boundaries COMMAND "${CMAKE_COMMAND}" -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/ownership.cmake")
  add_test(NAME components COMMAND still-smoke --components)
  add_test(NAME installer-contract COMMAND still-smoke --installer-contract "${CMAKE_CURRENT_SOURCE_DIR}/installer/still.iss")
  add_test(NAME git-bash-integration COMMAND still-smoke)
  add_test(NAME snapshots COMMAND still-smoke --snapshots)
  set_tests_properties(snapshots PROPERTIES TIMEOUT 30)
  add_test(NAME graphics-transport COMMAND still-smoke --graphics-transport)
  add_test(NAME inline-pdf COMMAND still-smoke --inline-pdf)
  add_test(NAME inline-video COMMAND still-smoke --inline-video)
  add_test(NAME slow-image-jobs COMMAND still-smoke --slow-image-jobs)
  set_tests_properties(inline-video PROPERTIES SKIP_RETURN_CODE 77)
  set_tests_properties(graphics-transport inline-pdf inline-video slow-image-jobs PROPERTIES TIMEOUT 30)
  add_test(NAME cli-profiles COMMAND still-smoke --cli-profiles)
  add_test(NAME codex-interaction COMMAND still-smoke --codex-interaction)
  set_tests_properties(codex-interaction PROPERTIES TIMEOUT 60 SKIP_RETURN_CODE 77)
  add_test(NAME resource-catalog COMMAND still-smoke --catalog)
  add_test(NAME shell-integration COMMAND still-smoke --shell-integration)
  add_test(NAME clipboard-paste COMMAND still-smoke --clipboard-paste)
  add_executable(still-config-fuzz tests/config_fuzz.cpp src/config/config.cpp src/config/font_catalog.cpp src/commands/keymap.cpp src/config/resources.cpp src/config/theme.cpp src/config/config_document.cpp)
  configure_still_compiler(still-config-fuzz)
  target_include_directories(still-config-fuzz PRIVATE src "${GHOSTTY_INCLUDE}" "${CMAKE_CURRENT_BINARY_DIR}")
  target_link_libraries(still-config-fuzz PRIVATE bcrypt shell32 version "${GHOSTTY_IMPORT}")
  add_dependencies(still-config-fuzz still-runtime)
  add_test(NAME config-fuzz COMMAND still-config-fuzz)
  if(STILL_FUZZ_ASAN)
    target_compile_options(still-config-fuzz PRIVATE /fsanitize=address /Zi)
    target_link_options(still-config-fuzz PRIVATE /DEBUG /INCREMENTAL:NO)
    get_filename_component(msvc_bin "${CMAKE_CXX_COMPILER}" DIRECTORY)
    # Instrumented runs can exceed 30 seconds on shared Windows runners.
    set_tests_properties(config-fuzz PROPERTIES TIMEOUT 90
      ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${msvc_bin}")
  else()
    set_tests_properties(config-fuzz PROPERTIES TIMEOUT 30)
  endif()
  # Let Windows PowerShell find its own modules when CTest was launched from PowerShell 7.
  set_tests_properties(git-bash-integration shell-integration PROPERTIES ENVIRONMENT_MODIFICATION "PSModulePath=unset:")
  add_test(NAME ghostty-loading COMMAND "${CMAKE_COMMAND}"
    "-DAPP=$<TARGET_FILE:Still>" "-DDLL=${GHOSTTY_DLL}"
    "-DCONPTY_DLL=${CONPTY_DLL}" "-DCONPTY_HOST=${CONPTY_HOST}"
    "-DSCRATCH=${CMAKE_CURRENT_BINARY_DIR}/加载验证" -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/ghostty-loading.cmake")

  add_still_window(still-window-tests)
  target_include_directories(still-window-tests PRIVATE tests)
  target_compile_definitions(still-window-tests PRIVATE STILL_WINDOW_TESTS)
  # Keep optimized window-test crashes symbolizable without changing the packaged executable.
  target_compile_options(still-window-tests PRIVATE "$<$<CONFIG:Release>:/Z7>")
  target_link_options(still-window-tests PRIVATE "$<$<CONFIG:Release>:/DEBUG:FULL;/INCREMENTAL:NO;/OPT:REF;/OPT:ICF>")
  set_target_properties(still-window-tests PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/window-tests")
  add_still_runtime(still-window-test-runtime "$<TARGET_FILE_DIR:still-window-tests>")
  add_dependencies(still-window-tests still-window-test-runtime)
  add_test(NAME window-regressions COMMAND still-window-tests)
  add_test(NAME settings-reload COMMAND still-window-tests --config-reload)
  set_tests_properties(settings-reload PROPERTIES TIMEOUT 30)
  add_test(NAME graphics-window COMMAND still-window-tests --graphics-window)
  set_tests_properties(graphics-window PROPERTIES TIMEOUT 30)
  add_test(NAME shutdown-deadline COMMAND "${CMAKE_COMMAND}" "-DPROBE=$<TARGET_FILE:still-window-tests>"
    -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/shutdown-deadline.cmake")
  set_tests_properties(git-bash-integration PROPERTIES TIMEOUT ${native_ctest_seconds})
  set_tests_properties(shell-integration PROPERTIES TIMEOUT ${shell_ctest_seconds})
  set_tests_properties(cli-profiles clipboard-paste PROPERTIES TIMEOUT ${smoke_ctest_seconds})
  set_tests_properties(window-regressions ghostty-loading shutdown-deadline PROPERTIES TIMEOUT 45)
endif()
