cmake_minimum_required(VERSION 3.20)
project(market_data_engine LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

option(MDE_LIVE "Build the live WebSocket feed (needs TLS: OpenSSL on Linux, SecureTransport on macOS)" ON)
option(MDE_NATIVE "Compile with -march=native" ON)

include(FetchContent)
set(FETCHCONTENT_QUIET ON)
# CMake 4.x rejects dependencies that declare cmake_minimum_required < 3.5 (e.g. doctest 2.4.11).
set(CMAKE_POLICY_VERSION_MINIMUM 3.5)

# --- simdjson (JSON parsing) ---
FetchContent_Declare(simdjson
  GIT_REPOSITORY https://github.com/simdjson/simdjson.git
  GIT_TAG v3.12.3
  GIT_SHALLOW TRUE)
set(SIMDJSON_DEVELOPER_MODE OFF CACHE BOOL "" FORCE)
FetchContent_MakeAvailable(simdjson)

# --- doctest (unit tests) ---
FetchContent_Declare(doctest
  GIT_REPOSITORY https://github.com/doctest/doctest.git
  GIT_TAG v2.4.11
  GIT_SHALLOW TRUE)
FetchContent_MakeAvailable(doctest)

# --- IXWebSocket (live feed) ---
if(MDE_LIVE)
  set(USE_TLS ON CACHE BOOL "" FORCE)
  set(USE_ZLIB OFF CACHE BOOL "" FORCE)
  set(IXWEBSOCKET_INSTALL OFF CACHE BOOL "" FORCE)
  FetchContent_Declare(ixwebsocket
    GIT_REPOSITORY https://github.com/machinezone/IXWebSocket.git
    GIT_TAG v11.4.5
    GIT_SHALLOW TRUE)
  FetchContent_MakeAvailable(ixwebsocket)
endif()

find_package(SQLite3 REQUIRED)
find_package(ZLIB REQUIRED)
find_package(Threads REQUIRED)

set(MDE_WARN -Wall -Wextra -Wpedantic)
set(MDE_OPT)
if(MDE_NATIVE AND NOT CMAKE_SYSTEM_PROCESSOR MATCHES "arm|aarch64")
  set(MDE_OPT -march=native)
endif()

# --- core library (no network) ---
add_library(mde_core
  src/coinbase_parser.cpp
  src/order_book.cpp
  src/latency.cpp
  src/strategy.cpp
  src/store.cpp
  src/engine.cpp
  src/replay_feed.cpp
  src/synthetic_feed.cpp
  src/recorder.cpp)
target_include_directories(mde_core PUBLIC include)
target_link_libraries(mde_core PUBLIC simdjson::simdjson SQLite::SQLite3 ZLIB::ZLIB Threads::Threads)
target_compile_options(mde_core PRIVATE ${MDE_WARN} ${MDE_OPT})

# --- main binary ---
add_executable(mde src/main.cpp)
target_link_libraries(mde PRIVATE mde_core)
target_compile_options(mde PRIVATE ${MDE_WARN} ${MDE_OPT})
if(MDE_LIVE)
  target_sources(mde PRIVATE src/live_feed.cpp)
  target_link_libraries(mde PRIVATE ixwebsocket)
  target_compile_definitions(mde PRIVATE MDE_HAVE_LIVE=1)
  if(APPLE)
    # Power assertions that keep the Mac awake during live runs (live_feed.cpp).
    target_link_libraries(mde PRIVATE "-framework IOKit" "-framework CoreFoundation")
  endif()
endif()

# --- tests ---
enable_testing()
add_executable(mde_tests
  tests/test_main.cpp
  tests/test_spsc_ring.cpp
  tests/test_decimal.cpp
  tests/test_order_book.cpp
  tests/test_coinbase_parser.cpp
  tests/test_strategy.cpp
  tests/test_pipeline.cpp)
target_link_libraries(mde_tests PRIVATE mde_core doctest::doctest)
add_test(NAME mde_tests COMMAND mde_tests)

# --- benchmarks ---
add_executable(bench_queue bench/bench_queue.cpp)
target_link_libraries(bench_queue PRIVATE mde_core)
target_compile_options(bench_queue PRIVATE ${MDE_OPT})
add_executable(bench_book bench/bench_book.cpp)
target_link_libraries(bench_book PRIVATE mde_core)
target_compile_options(bench_book PRIVATE ${MDE_OPT})
