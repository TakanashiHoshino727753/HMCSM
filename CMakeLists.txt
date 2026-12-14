cmake_minimum_required(VERSION 3.16)
project(hmcsm VERSION 0.4.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Debug CACHE STRING "Build type" FORCE)
endif()

find_package(Threads REQUIRED)
find_package(SQLite3 REQUIRED)
find_package(CURL REQUIRED)
find_package(OpenSSL REQUIRED)
find_package(ZLIB REQUIRED)

# 内核实现（C++，不对外暴露）
add_library(hmcsm_core STATIC
  src/core/common.cpp
  src/core/json.cpp
  src/core/logging.cpp
  src/core/crypto.cpp
  src/core/http.cpp
  src/core/event_bus.cpp
  src/core/storage.cpp
  src/core/instance.cpp
  src/core/instance_registry.cpp
  src/core/process_supervisor.cpp
  src/core/download.cpp
  src/core/source.cpp
  src/core/management.cpp
  src/core/file_service.cpp
  src/core/settings_editor.cpp
  src/core/backup.cpp
  src/core/java_manager.cpp
  src/core/job.cpp
  src/core/mod_manager.cpp
  src/core/player_manager.cpp
  src/core/diagnostics.cpp
  src/core/performance.cpp
  src/core/watchdog.cpp
  src/core/tls_manager.cpp
  src/core/ws_transport.cpp
  src/core/run_lock.cpp
  src/core/pairing.cpp
  src/core/remote_server.cpp
  src/core/kernel.cpp
)
target_include_directories(hmcsm_core PUBLIC
  ${CMAKE_CURRENT_SOURCE_DIR}/include
  ${CMAKE_CURRENT_SOURCE_DIR}/src
)
target_link_libraries(hmcsm_core PUBLIC
  SQLite::SQLite3 Threads::Threads CURL::libcurl OpenSSL::SSL OpenSSL::Crypto
  ZLIB::ZLIB)
target_compile_options(hmcsm_core PRIVATE -Wall -Wextra -Wpedantic)

# C ABI 动态库（GUI / CLI / 其他语言入口）
add_library(hmcsm_c SHARED src/core/abi.cpp)
target_link_libraries(hmcsm_c PRIVATE hmcsm_core)
set_target_properties(hmcsm_c PROPERTIES OUTPUT_NAME hmcsm)
target_compile_options(hmcsm_c PRIVATE -Wall -Wextra -Wpedantic -fvisibility=hidden)

# CLI（只通过 C ABI 访问内核）
add_executable(hmcsm_cli src/cli/main.cpp)
target_link_libraries(hmcsm_cli PRIVATE hmcsm_c hmcsm_core)
set_target_properties(hmcsm_cli PROPERTIES OUTPUT_NAME hmcsm)
target_compile_options(hmcsm_cli PRIVATE -Wall -Wextra -Wpedantic)

enable_testing()
add_executable(hmcsm_tests
  tests/test_main.cpp
  tests/test_json.cpp
  tests/test_event_bus.cpp
  tests/test_registry.cpp
  tests/test_abi.cpp
  tests/test_job.cpp
  tests/test_download.cpp
  tests/test_source.cpp
  tests/test_file_settings.cpp
  tests/test_backup.cpp
  tests/test_java.cpp
  tests/test_mod_manager.cpp
  tests/test_player_manager.cpp
  tests/test_performance.cpp
  tests/test_watchdog.cpp
  tests/test_remote.cpp
  tests/test_tls.cpp
  tests/test_ws.cpp
  tests/test_pairing.cpp
  tests/test_attach.cpp
  tests/test_diagnostics.cpp
)
target_link_libraries(hmcsm_tests PRIVATE hmcsm_core hmcsm_c Threads::Threads)
target_compile_options(hmcsm_tests PRIVATE -Wall -Wextra -Wpedantic)

add_test(NAME hmcsm_tests COMMAND hmcsm_tests)
