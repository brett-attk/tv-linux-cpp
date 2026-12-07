include(FetchContent)
FetchContent_Declare(
  Catch2
  GIT_REPOSITORY https://github.com/catchorg/Catch2.git
  GIT_TAG v3.5.4
  SYSTEM  # its headers are not ours to warn about
)
FetchContent_MakeAvailable(Catch2)

add_executable(tv_core_tests
  test_core.cpp test_log.cpp test_discover.cpp test_guide.cpp test_signal.cpp
  test_async.cpp test_controllers.cpp test_http.cpp test_player.cpp
  test_jellyfin.cpp test_virtual_schedule.cpp test_virtual_controller.cpp
  test_virtual_card.cpp test_navidrome.cpp test_ordered_writer.cpp)
target_link_libraries(tv_core_tests PRIVATE tv_core tv_async tv_player Catch2::Catch2WithMain)
target_include_directories(tv_core_tests PRIVATE ${CMAKE_SOURCE_DIR}/src)
tv_cpp_warnings(tv_core_tests)
target_compile_definitions(tv_core_tests PRIVATE TV_CPP_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
find_package(X11 REQUIRED)
target_link_libraries(tv_core_tests PRIVATE X11::X11)

include(CTest)
include(Catch)
catch_discover_tests(tv_core_tests)

add_test(NAME logging_guard
         COMMAND bash ${CMAKE_SOURCE_DIR}/scripts/check_logging.sh ${CMAKE_SOURCE_DIR})

# UI tests: the real gtkmm windows, driven in-process on a virtual X display.
# Without xvfb-run they are skipped (exit 77), never failed.
add_executable(tv_ui_tests ui/ui_main.cpp ui/test_connections_ui.cpp ui/test_wizard_ui.cpp ui/test_widgets_ui.cpp ui/test_journeys_ui.cpp)
target_link_libraries(tv_ui_tests PRIVATE tv_ui Catch2::Catch2)
target_include_directories(tv_ui_tests PRIVATE ${CMAKE_SOURCE_DIR}/src)
tv_cpp_warnings(tv_ui_tests)
target_compile_definitions(tv_ui_tests PRIVATE TV_CPP_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
# Each test runs in its own process on its own display (scripts/xvfb_test.sh).
set_target_properties(tv_ui_tests PROPERTIES
  CROSSCOMPILING_EMULATOR "${CMAKE_SOURCE_DIR}/scripts/xvfb_test.sh")
catch_discover_tests(tv_ui_tests
  TEST_PREFIX "ui: "
  DISCOVERY_MODE PRE_TEST
  PROPERTIES SKIP_RETURN_CODE 77 RESOURCE_LOCK x11 TIMEOUT 120)

# The real app: starts, plays a synthetic stream, quits cleanly on SIGTERM,
# logs no errors (scripts/app_smoke.sh). Skipped without ffmpeg or xvfb-run.
add_test(NAME app_smoke COMMAND ${CMAKE_SOURCE_DIR}/scripts/app_smoke.sh $<TARGET_FILE:tv-cpp>)
set_tests_properties(app_smoke PROPERTIES SKIP_RETURN_CODE 77 RESOURCE_LOCK x11 TIMEOUT 400)
