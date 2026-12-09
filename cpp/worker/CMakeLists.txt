# Pipeline code is a library so unit tests can link it.
add_library(openstreamer_worker_lib STATIC
  src/Endpoints.cpp
  src/FfmpegLog.cpp
  src/Pipeline.cpp
  src/ControlClient.cpp)
target_include_directories(openstreamer_worker_lib PUBLIC src)
target_link_libraries(openstreamer_worker_lib PUBLIC
  openstreamer_common
  FFmpeg::avformat FFmpeg::avcodec FFmpeg::avutil)

add_executable(OpenStreamer src/main.cpp)
target_link_libraries(OpenStreamer PRIVATE openstreamer_worker_lib)
openstreamer_copy_ffmpeg_runtime(OpenStreamer)
