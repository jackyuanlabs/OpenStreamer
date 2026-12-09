# The manager does not link ffmpeg: a codec/demuxer crash can only take down one worker.
add_library(openstreamer_manager_lib STATIC
  src/Config.cpp
  src/MediaPath.cpp
  src/NodeClient.cpp
  src/Supervisor.cpp
  src/WorkerServer.cpp)
target_include_directories(openstreamer_manager_lib PUBLIC src)
target_link_libraries(openstreamer_manager_lib PUBLIC openstreamer_common nlohmann_json::nlohmann_json)

add_executable(OpenStreamerManager src/main.cpp)
target_link_libraries(OpenStreamerManager PRIVATE openstreamer_manager_lib)

# Default configuration next to the executable.
add_custom_command(TARGET OpenStreamerManager POST_BUILD
  COMMAND ${CMAKE_COMMAND} -E copy_if_different
          "${CMAKE_CURRENT_SOURCE_DIR}/manager.example.json"
          "$<TARGET_FILE_DIR:OpenStreamerManager>/manager.example.json")
