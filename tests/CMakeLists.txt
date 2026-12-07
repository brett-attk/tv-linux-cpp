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
