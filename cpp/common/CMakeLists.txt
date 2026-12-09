# --- Generated protobuf / gRPC code ----------------------------------------------------------
set(OPENSTREAMER_PROTO_FILES
  "${OPENSTREAMER_PROTO_DIR}/openstreamer/v1/stream.proto"
  "${OPENSTREAMER_PROTO_DIR}/openstreamer/v1/worker.proto"
  "${OPENSTREAMER_PROTO_DIR}/openstreamer/v1/node.proto")

set(PROTO_GEN_DIR "${CMAKE_CURRENT_BINARY_DIR}/gen")
file(MAKE_DIRECTORY "${PROTO_GEN_DIR}")

add_library(openstreamer_proto STATIC ${OPENSTREAMER_PROTO_FILES})
protobuf_generate(
  TARGET openstreamer_proto
  LANGUAGE cpp
  IMPORT_DIRS "${OPENSTREAMER_PROTO_DIR}"
  PROTOC_OUT_DIR "${PROTO_GEN_DIR}")
protobuf_generate(
  TARGET openstreamer_proto
  LANGUAGE grpc
  GENERATE_EXTENSIONS .grpc.pb.h .grpc.pb.cc
  PLUGIN "protoc-gen-grpc=\$<TARGET_FILE:gRPC::grpc_cpp_plugin>"
  IMPORT_DIRS "${OPENSTREAMER_PROTO_DIR}"
  PROTOC_OUT_DIR "${PROTO_GEN_DIR}")
# Generated code is not ours to lint; SYSTEM also silences warnings in consumers.
target_include_directories(openstreamer_proto SYSTEM PUBLIC "${PROTO_GEN_DIR}")
target_link_libraries(openstreamer_proto PUBLIC protobuf::libprotobuf gRPC::grpc++)
if(MSVC)
  target_compile_options(openstreamer_proto PRIVATE /W0)
endif()

# --- Shared helpers (platform layer, logging, time) ------------------------------------------
add_library(openstreamer_common STATIC
  src/Time.cpp
  src/Logging.cpp
  src/Random.cpp
  $<IF:$<PLATFORM_ID:Windows>,src/Platform_win.cpp,src/Platform_posix.cpp>)
target_include_directories(openstreamer_common PUBLIC include)
target_link_libraries(openstreamer_common PUBLIC openstreamer_proto spdlog::spdlog)
target_compile_definitions(openstreamer_common PUBLIC
  OPENSTREAMER_VERSION="${PROJECT_VERSION}")
