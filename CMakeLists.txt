cmake_minimum_required(VERSION 3.16)

# Single source of truth for the app version (also shown in Settings → About).
# VERSION is MAJOR.MINOR.PATCH with an optional pre-release suffix, e.g.
# 0.2.0-beta.1. CMake's project() takes only the numbers; the app gets it all.
file(READ "${CMAKE_CURRENT_SOURCE_DIR}/VERSION" TV_CPP_VERSION_FULL)
string(STRIP "${TV_CPP_VERSION_FULL}" TV_CPP_VERSION_FULL)
if(NOT TV_CPP_VERSION_FULL MATCHES "^([0-9]+\\.[0-9]+\\.[0-9]+)(-[0-9A-Za-z.]+)?$")
  message(FATAL_ERROR
    "VERSION must be MAJOR.MINOR.PATCH[-prerelease] (e.g. 0.2.0-beta.1), got '${TV_CPP_VERSION_FULL}'")
endif()
set(TV_CPP_VERSION_NUMERIC "${CMAKE_MATCH_1}")
project(tv-cpp VERSION ${TV_CPP_VERSION_NUMERIC} LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# Warnings for this project's own code (not fetched dependencies). Release
# checks build with TV_CPP_WERROR=ON (scripts/check_all.sh): zero warnings.
option(TV_CPP_WERROR "Treat compiler warnings as errors" OFF)
set(TV_CPP_WARNINGS
  -Wall -Wextra -Wpedantic -Wshadow -Wnon-virtual-dtor -Wold-style-cast -Wcast-align
  -Wunused -Woverloaded-virtual -Wnull-dereference -Wformat=2 -Wimplicit-fallthrough)
if(TV_CPP_WERROR)
  list(APPEND TV_CPP_WARNINGS -Werror)
endif()
function(tv_cpp_warnings target)
  target_compile_options(${target} PRIVATE ${TV_CPP_WARNINGS})
endfunction()

# Sanitizer builds (scripts/sanitize.sh): "address,undefined" or "thread".
set(TV_CPP_SANITIZE "" CACHE STRING "Sanitizers to build with, e.g. address,undefined or thread")
if(TV_CPP_SANITIZE)
  add_compile_options(-fsanitize=${TV_CPP_SANITIZE} -fno-omit-frame-pointer -g -O1)
  add_link_options(-fsanitize=${TV_CPP_SANITIZE})
  if(TV_CPP_SANITIZE MATCHES "undefined")
    add_compile_options(-fno-sanitize-recover=undefined)
  endif()
endif()

# Coverage builds (scripts/coverage.sh): instrument everything with gcov.
option(TV_CPP_COVERAGE "Build with gcov instrumentation" OFF)
if(TV_CPP_COVERAGE)
  add_compile_options(--coverage -O0 -g)
  add_link_options(--coverage)
endif()

find_package(PkgConfig REQUIRED)
pkg_check_modules(GTKMM REQUIRED IMPORTED_TARGET gtkmm-3.0)
pkg_check_modules(MPV REQUIRED IMPORTED_TARGET mpv)
pkg_check_modules(CURL REQUIRED IMPORTED_TARGET libcurl)
find_package(nlohmann_json 3.2.0 REQUIRED)

# Logging: prefer the distro package (libspdlog-dev); otherwise fetch a pinned
# release so a fresh checkout still builds. Force the fetch with
# -DTV_CPP_FETCH_SPDLOG=ON.
option(TV_CPP_FETCH_SPDLOG "Always fetch spdlog instead of using a system package" OFF)
if(NOT TV_CPP_FETCH_SPDLOG)
  find_package(spdlog 1.12 CONFIG QUIET)
endif()
if(spdlog_FOUND)
  message(STATUS "Using system spdlog ${spdlog_VERSION}")
else()
  message(STATUS "Fetching spdlog v1.15.3")
  include(FetchContent)
  FetchContent_Declare(
    spdlog
    GIT_REPOSITORY https://github.com/gabime/spdlog.git
    GIT_TAG v1.15.3
    GIT_SHALLOW TRUE
    SYSTEM  # its headers are not ours to warn about
  )
  set(SPDLOG_INSTALL OFF CACHE BOOL "" FORCE)
  set(SPDLOG_BUILD_SHARED OFF CACHE BOOL "" FORCE)
  FetchContent_MakeAvailable(spdlog)
endif()

add_library(tv_core STATIC
  src/infra/paths.cpp
  src/infra/log.cpp
  src/infra/log_bridges.cpp
  src/model/channel_store.cpp
  src/model/settings.cpp
  src/model/hdhomerun.cpp
  src/model/hdhr_discover.cpp
  src/model/hdhr_guide.cpp
  src/model/hdhr_signal.cpp
  src/model/jellyfin.cpp
  src/model/md5.cpp
  src/model/lan_scan.cpp
  src/model/navidrome.cpp
  src/model/media_provider.cpp
  src/model/virtual_channel.cpp
)
target_include_directories(tv_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src)
tv_cpp_warnings(tv_core)
target_link_libraries(tv_core PUBLIC nlohmann_json::nlohmann_json PkgConfig::CURL
                                     spdlog::spdlog)
target_compile_definitions(tv_core PUBLIC TV_CPP_VERSION="${TV_CPP_VERSION_FULL}")

# Background work, UI-thread watchdog and the guide/signal controllers. Needs
# only glibmm (no GTK), so tests can drive them with a plain GLib main loop.
pkg_check_modules(GLIBMM REQUIRED IMPORTED_TARGET glibmm-2.4)
add_library(tv_async STATIC
  src/infra/background.cpp
  src/infra/ordered_writer.cpp
  src/infra/ui_exceptions.cpp
  src/infra/ui_watchdog.cpp
  src/presenter/guide_controller.cpp
  src/presenter/signal_controller.cpp
  src/presenter/virtual_card.cpp
  src/presenter/virtual_controller.cpp
)
target_include_directories(tv_async PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src)
tv_cpp_warnings(tv_async)
target_link_libraries(tv_async PUBLIC tv_core PkgConfig::GLIBMM)

add_library(tv_player STATIC
  src/infra/mpv_player.cpp
)
target_include_directories(tv_player PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src)
tv_cpp_warnings(tv_player)
target_link_libraries(tv_player PUBLIC tv_async PkgConfig::MPV)

# Everything but main(): windows, views, the main presenter and app start-up.
# A library, so the UI tests (tests/ui) drive the same code the app runs.
add_library(tv_ui STATIC
  src/app.cpp
  src/presenter/main_presenter.cpp
  src/view/main_window.cpp
  src/view/channel_list.cpp
  src/view/playback_bar.cpp
  src/view/dialogs.cpp
  src/view/connection_panel.cpp
  src/view/connections_dialog.cpp
  src/view/import_dialog.cpp
  src/view/server_dialog.cpp
  src/view/virtual_wizard.cpp
  src/view/guide_grid.cpp
  src/infra/theme.cpp
  src/infra/app_icon.cpp
  src/infra/perf.cpp
  src/infra/glib_log_bridge.cpp
)
target_include_directories(tv_ui PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src)
tv_cpp_warnings(tv_ui)
# X11 wid embedding
find_package(X11 REQUIRED)
target_link_libraries(tv_ui PUBLIC tv_core tv_async tv_player PkgConfig::GTKMM X11::X11)
target_compile_definitions(tv_ui PUBLIC
  TV_CPP_ICON_DIR="${CMAKE_CURRENT_SOURCE_DIR}/data/icons"
)

add_executable(tv-cpp src/main.cpp)
tv_cpp_warnings(tv-cpp)
target_link_libraries(tv-cpp PRIVATE tv_ui)
install(TARGETS tv-cpp RUNTIME DESTINATION bin)

# Icons + desktop entry for shippable installs
include(GNUInstallDirs)
foreach(size IN ITEMS 32 48 64 128 256)
  install(FILES data/icons/tv-cpp-${size}.png
          DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor/${size}x${size}/apps
          RENAME tv-cpp.png)
endforeach()
install(FILES data/icons/tv-cpp.png
        DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor/512x512/apps
        RENAME tv-cpp.png)
# Required so gtk-update-icon-cache can refresh after install under /usr/local.
install(FILES data/icons/hicolor-index.theme
        DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor
        RENAME index.theme)
configure_file(data/tv-cpp.desktop.in
               ${CMAKE_CURRENT_BINARY_DIR}/tv-cpp.desktop @ONLY)
install(FILES ${CMAKE_CURRENT_BINARY_DIR}/tv-cpp.desktop
        DESTINATION ${CMAKE_INSTALL_DATADIR}/applications)
install(CODE "
  execute_process(
    COMMAND gtk-update-icon-cache -f -t
            \"\$ENV{DESTDIR}${CMAKE_INSTALL_PREFIX}/${CMAKE_INSTALL_DATADIR}/icons/hicolor\"
    ERROR_QUIET OUTPUT_QUIET)
  execute_process(
    COMMAND update-desktop-database
            \"\$ENV{DESTDIR}${CMAKE_INSTALL_PREFIX}/${CMAKE_INSTALL_DATADIR}/applications\"
    ERROR_QUIET OUTPUT_QUIET)
")

enable_testing()
add_subdirectory(tests)

# Optional performance smoke (skipped when ffmpeg/xvfb/binary are missing).
add_custom_target(perf-smoke
  COMMAND ${CMAKE_COMMAND} -E env
          "CMAKE_BINARY_DIR=${CMAKE_BINARY_DIR}"
          bash "${CMAKE_SOURCE_DIR}/scripts/perf_smoke.sh"
  WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
  DEPENDS tv-cpp
  COMMENT "Running launch/RSS/FPS performance smoke under Xvfb"
  USES_TERMINAL
)
