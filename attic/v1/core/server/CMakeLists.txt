# The API server of the engine: JSON-RPC over WebSocket, with the JSON forms of the API's types
add_library(rfbench_server STATIC)
target_sources(
  rfbench_server
  PRIVATE api_json.cpp security.cpp server.cpp
  PUBLIC FILE_SET
         HEADERS
         BASE_DIRS
         include
         FILES
         include/rfbench/api_json.hpp
         include/rfbench/security.hpp
         include/rfbench/server.hpp
)
target_compile_features(rfbench_server PUBLIC cxx_std_26)
target_link_libraries(rfbench_server PUBLIC rfbench_host rfbench_acquisition rfbench_analysis nlohmann_json::nlohmann_json PRIVATE Boost::beast)
if (OpenSSL_FOUND)
  target_link_libraries(rfbench_server PRIVATE OpenSSL::SSL OpenSSL::Crypto)
  target_compile_definitions(rfbench_server PRIVATE RFBENCH_TLS)
endif ()

# Asio and Beast trigger -Wnull-dereference in optimized builds once their code is inlined into ours
target_compile_options(rfbench_server PRIVATE $<$<NOT:$<CONFIG:Debug>>:-Wno-null-dereference>)
