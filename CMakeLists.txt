cmake_minimum_required(VERSION 3.20)
project(termclerk VERSION 1.0.4 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

option(TERMCLERK_BUILD_TESTS "Build unit tests" OFF)
option(TERMCLERK_USE_CURL "Use libcurl (preferred on Unix)" ON)

# nlohmann/json (vendored single header)
add_library(nlohmann_json INTERFACE)
target_include_directories(nlohmann_json INTERFACE ${CMAKE_SOURCE_DIR}/third_party)

set(TERMCLERK_SOURCES
  src/main.cpp
  src/infra/config.cpp
  src/infra/log.cpp
  src/infra/utf8.cpp
  src/infra/paths.cpp
  src/infra/http.cpp
  src/llm/client.cpp
  src/llm/message.cpp
  src/agent/loop.cpp
  src/agent/permissions.cpp
  src/agent/goal.cpp
  src/agent/plan.cpp
  src/tools/registry.cpp
  src/tools/fs_tools.cpp
  src/tools/shell_tool.cpp
  src/tools/grep_glob.cpp
  src/tools/git_diff.cpp
  src/tools/web_search.cpp
  src/tools/ask_user.cpp
  src/tools/call_agent.cpp
  src/tools/switch_model.cpp
  src/tools/code_graph.cpp
  src/tools/skill_tools.cpp
  src/tools/compact_tool.cpp
  src/tools/vision_tool.cpp
  src/memory/compact.cpp
  src/session/store.cpp
  src/skills/loader.cpp
  src/tui/term.cpp
  src/tui/screen.cpp
  src/tui/markdown.cpp
  src/tui/widgets.cpp
  src/tui/brand.cpp
  src/tui/theme.cpp
  src/tui/mascot.cpp
  src/tui/ime.cpp
  src/app/repl.cpp
  src/app/slash.cpp
  src/app/settings_ui.cpp
)

add_executable(termclerk ${TERMCLERK_SOURCES})
target_include_directories(termclerk PRIVATE
  ${CMAKE_SOURCE_DIR}/include
  ${CMAKE_SOURCE_DIR}/third_party
)
target_link_libraries(termclerk PRIVATE nlohmann_json)

if(WIN32)
  # Embed application icon for shortcuts / taskbar
  if(EXISTS "${CMAKE_SOURCE_DIR}/src/img/logo.ico")
    enable_language(RC)
    set(TERMCLERK_RC "${CMAKE_SOURCE_DIR}/src/app/termclerk.rc")
    target_sources(termclerk PRIVATE ${TERMCLERK_RC})
    set_source_files_properties(${TERMCLERK_RC} PROPERTIES
      OBJECT_DEPENDS "${CMAKE_SOURCE_DIR}/src/img/logo.ico")
    # windres looks up ICON filename relative to -I paths / cwd
    set(CMAKE_RC_FLAGS "${CMAKE_RC_FLAGS} -I\"${CMAKE_SOURCE_DIR}/src/img\"")
  endif()
  target_compile_definitions(termclerk PRIVATE TERMCLERK_WINDOWS NOMINMAX WIN32_LEAN_AND_MEAN)
  target_link_libraries(termclerk PRIVATE winhttp bcrypt crypt32 ws2_32)
  # UTF-8 source/execution on MSVC; MinGW uses -finput-charset
  if(MSVC)
    target_compile_options(termclerk PRIVATE /utf-8 /W4)
  else()
    target_compile_options(termclerk PRIVATE -Wall -Wextra -Wno-unused-parameter)
    # Standalone .exe without MinGW DLLs on PATH
    target_link_options(termclerk PRIVATE -static-libgcc -static-libstdc++ -static)
  endif()
else()
  target_compile_definitions(termclerk PRIVATE TERMCLERK_POSIX)
  target_compile_options(termclerk PRIVATE -Wall -Wextra -Wno-unused-parameter)
  find_package(CURL)
  if(CURL_FOUND AND TERMCLERK_USE_CURL)
    target_compile_definitions(termclerk PRIVATE TERMCLERK_HAS_CURL)
    target_link_libraries(termclerk PRIVATE CURL::libcurl)
  else()
    message(WARNING "libcurl not found; HTTP may be limited on this platform")
  endif()
  target_link_libraries(termclerk PRIVATE pthread)
endif()

# Install
include(GNUInstallDirs)
install(TARGETS termclerk RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})

# Optional install helper (does not fail the build if bin/ is locked)
add_custom_target(install-bin
  COMMAND ${CMAKE_COMMAND} -E make_directory ${CMAKE_SOURCE_DIR}/bin
  COMMAND ${CMAKE_COMMAND} -E copy $<TARGET_FILE:termclerk> ${CMAKE_SOURCE_DIR}/bin/termclerk-new.exe
  DEPENDS termclerk
  COMMENT "Copy termclerk-new.exe to bin/"
)

message(STATUS "TermClerk ${PROJECT_VERSION} — C++${CMAKE_CXX_STANDARD}")
