add_executable(openstreamer_tests
  EndpointsTest.cpp
  MediaPathTest.cpp
  PlatformTest.cpp
  SupervisorTest.cpp)
target_link_libraries(openstreamer_tests PRIVATE
  openstreamer_worker_lib
  openstreamer_manager_lib
  GTest::gtest_main)
openstreamer_copy_ffmpeg_runtime(openstreamer_tests)

include(GoogleTest)
gtest_discover_tests(openstreamer_tests DISCOVERY_MODE PRE_TEST)
