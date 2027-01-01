cmake_minimum_required(VERSION 3.28...3.30)

include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/common/bootstrap.cmake" NO_POLICY_SCOPE)

project(${_name} VERSION ${_version})

# buildspec.json holds name and version: configure again whenever it changes
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/buildspec.json")

option(ENABLE_FRONTEND_API "Use obs-frontend-api for UI functionality" ON)
option(ENABLE_QT "Use Qt functionality" ON)

include(compilerconfig)
include(defaults)
include(helpers)

add_library(${CMAKE_PROJECT_NAME} MODULE)

find_package(libobs REQUIRED)
target_link_libraries(${CMAKE_PROJECT_NAME} PRIVATE OBS::libobs)

if(ENABLE_FRONTEND_API)
  find_package(obs-frontend-api REQUIRED)
  target_link_libraries(${CMAKE_PROJECT_NAME} PRIVATE OBS::obs-frontend-api)
endif()

if(ENABLE_QT)
  find_package(Qt6 COMPONENTS Widgets Core)
  target_link_libraries(${CMAKE_PROJECT_NAME} PRIVATE Qt6::Core Qt6::Widgets)
  target_compile_options(
    ${CMAKE_PROJECT_NAME}
    PRIVATE $<$<C_COMPILER_ID:Clang,AppleClang>:-Wno-quoted-include-in-framework-header -Wno-comma>
  )
  set_target_properties(
    ${CMAKE_PROJECT_NAME}
    PROPERTIES AUTOMOC ON AUTOUIC ON AUTORCC ON
  )
endif()

include(FetchContent)
FetchContent_Declare(
  nlohmann_json
  URL https://github.com/nlohmann/json/releases/download/v3.11.3/json.tar.xz
)
FetchContent_MakeAvailable(nlohmann_json)

target_sources(
  ${CMAKE_PROJECT_NAME}
  PRIVATE src/plugin-main.c
          src/core/livestage-core.hpp
          src/core/livestage-core.cpp
          src/core/control.cpp
          src/core/control.hpp
          src/core/reader.cpp
          src/core/reader.hpp
          src/core/panel-actions.cpp
          src/core/panel-actions.hpp
          src/dock/reader-panel.cpp
          src/dock/reader-panel.hpp
          src/core/agent-actions.cpp
          src/core/agent-templates.cpp
          src/source/agent-sources.cpp
          src/core/journal.cpp
          src/core/journal.hpp
          src/core/providers.cpp
          src/core/providers.hpp
          src/core/templates.cpp
          src/core/bus.hpp
          src/core/bus.cpp
          src/core/http-server.hpp
          src/core/http-server.cpp
          src/core/test-feed.hpp
          src/core/test-feed.cpp
          src/core/ws-util.hpp
          src/core/ws-util.cpp
          src/core/config.hpp
          src/core/config.cpp
          src/core/diagnostics.hpp
          src/core/diagnostics.cpp
          src/dock/livestage-dock.hpp
          src/dock/livestage-dock.cpp
          src/dock/obs-dock.cpp
          src/source/livestage-source.hpp
          src/source/livestage-source.cpp
          src/core/status.hpp
          src/core/process.hpp
          src/core/process.cpp
          src/caption/caption-manager.hpp
          src/caption/caption-manager.cpp
          src/danmaku/danmaku-manager.hpp
          src/danmaku/danmaku-manager.cpp
)

target_include_directories(${CMAKE_PROJECT_NAME} PRIVATE src)
target_link_libraries(${CMAKE_PROJECT_NAME} PRIVATE nlohmann_json::nlohmann_json ws2_32 crypt32 advapi32 shell32 ole32)

set_target_properties_plugin(${CMAKE_PROJECT_NAME} PROPERTIES OUTPUT_NAME ${_name})

if(MSVC)
  # Keep local build paths out of the packaged DLL's CodeView record.
  target_link_options(${CMAKE_PROJECT_NAME} PRIVATE "/PDBALTPATH:obs-livestage.pdb")
endif()

set(LIVESTAGE_READER_PROJECT "${CMAKE_CURRENT_SOURCE_DIR}/../livestage-reader" CACHE PATH "Standalone Livestage reader source")
if(EXISTS "${LIVESTAGE_READER_PROJECT}/LivestageReader.csproj")
  find_program(DOTNET_EXECUTABLE dotnet REQUIRED)
  add_custom_target(livestage-reader
    COMMAND "${CMAKE_COMMAND}" -E env DOTNET_CLI_TELEMETRY_OPTOUT=1 "DOTNET_CLI_HOME=${LIVESTAGE_READER_PROJECT}/.work"
      "${DOTNET_EXECUTABLE}" publish LivestageReader.csproj -c Release -r win-x64 --self-contained false
      -p:PublishSingleFile=true -p:EnableSingleFileAnalyzer=false -p:DebugType=None --source .work
      -o "${CMAKE_CURRENT_BINARY_DIR}/reader"
    WORKING_DIRECTORY "${LIVESTAGE_READER_PROJECT}" VERBATIM)
  add_dependencies(${CMAKE_PROJECT_NAME} livestage-reader)
  add_custom_target(reader-stage ALL
    COMMAND "${CMAKE_COMMAND}" -E copy_directory "${CMAKE_CURRENT_BINARY_DIR}/reader"
       "${CMAKE_CURRENT_BINARY_DIR}/rundir/$<CONFIG>/obs-livestage/reader" VERBATIM)
  add_dependencies(reader-stage ${CMAKE_PROJECT_NAME})
else()
  message(WARNING "Set LIVESTAGE_READER_PROJECT to build the optional Windows voice companion")
endif()

option(LIVESTAGE_BUILD_TESTS "Build isolated tests without starting OBS or connecting to any provider" OFF)
if(LIVESTAGE_BUILD_TESTS)
  enable_testing()
  add_executable(test-segmenter scripts/tests/test-segmenter.cpp)
  add_executable(test-journal scripts/tests/test-journal.cpp src/core/journal.cpp src/core/bus.cpp)
  target_link_libraries(test-journal PRIVATE Qt6::Core nlohmann_json::nlohmann_json)
  add_executable(test-agent-templates scripts/tests/test-agent-templates.cpp src/core/agent-templates.cpp)
  target_link_libraries(test-agent-templates PRIVATE Qt6::Core nlohmann_json::nlohmann_json)
  add_executable(test-bus scripts/tests/test-bus.cpp src/core/bus.cpp src/core/diagnostics.cpp)
  target_link_libraries(test-bus PRIVATE nlohmann_json::nlohmann_json)
  add_executable(test-feed scripts/tests/test-feed.cpp src/core/bus.cpp src/core/test-feed.cpp)
  target_link_libraries(test-feed PRIVATE nlohmann_json::nlohmann_json)
  add_executable(test-config scripts/tests/test-config.cpp src/core/config.cpp)
  add_executable(test-providers scripts/tests/test-providers.cpp src/core/providers.cpp
                 src/core/bus.cpp src/core/config.cpp src/core/diagnostics.cpp)
  add_executable(test-dock scripts/tests/test-dock.cpp src/dock/livestage-dock.cpp
                 src/core/reader.cpp src/core/panel-actions.cpp src/dock/reader-panel.cpp
                 src/dock/livestage-dock.hpp src/core/config.cpp src/core/templates.cpp
                 src/core/providers.cpp src/core/diagnostics.cpp src/core/bus.cpp src/core/test-feed.cpp)
  set_target_properties(test-dock PROPERTIES AUTOMOC ON)
  target_link_libraries(test-dock PRIVATE Qt6::Widgets)
  foreach(test_name IN ITEMS test-config test-providers test-dock)
    target_compile_definitions(${test_name} PRIVATE LIVESTAGE_CONFIG_TEST)
    target_link_libraries(${test_name} PRIVATE Qt6::Core nlohmann_json::nlohmann_json crypt32)
  endforeach()
  foreach(test_name IN ITEMS test-bus test-segmenter test-config test-providers test-feed test-dock test-journal test-agent-templates)
    target_include_directories(${test_name} PRIVATE src)
    add_test(NAME ${test_name} COMMAND ${test_name})
    set_tests_properties(${test_name} PROPERTIES TIMEOUT 30
      ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
  endforeach()
  set_tests_properties(test-dock PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=minimal;QT_PLUGIN_PATH=$<TARGET_FILE_DIR:Qt6::Core>/../plugins")
endif()
