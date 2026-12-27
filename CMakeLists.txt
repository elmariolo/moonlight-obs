cmake_minimum_required(VERSION 3.22)
project(moonlight-source VERSION 0.2.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

set(DEPS "${CMAKE_SOURCE_DIR}/deps")
set(OBS_BIN "${DEPS}/obs-win/bin/64bit")
set(CORE_LIB "${CMAKE_SOURCE_DIR}/core/target/x86_64-pc-windows-gnu/release/libmoonlight_source_core.a")

add_library(obs-sdk INTERFACE)
target_include_directories(obs-sdk SYSTEM INTERFACE "${CMAKE_SOURCE_DIR}/cmake/include" "${DEPS}/obs-studio/libobs" "${DEPS}/obs-deps/include")
# MinGW enlaza directamente contra las DLL que trae OBS.
target_link_libraries(obs-sdk INTERFACE
  "${OBS_BIN}/obs.dll" "${OBS_BIN}/avcodec-62.dll" "${OBS_BIN}/avutil-60.dll")

add_library(moonlight-source MODULE src/plugin.cpp src/source.cpp src/decoder.cpp src/moonlight-source.def)
set_target_properties(moonlight-source PROPERTIES PREFIX "" LINK_DEPENDS "${CORE_LIB}")
target_compile_options(moonlight-source PRIVATE -Wall -Wextra)
target_compile_definitions(moonlight-source PRIVATE PLUGIN_VERSION="${PROJECT_VERSION}" _WIN32_WINNT=0x0A00)
target_link_libraries(moonlight-source PRIVATE "${CORE_LIB}" obs-sdk
  ws2_32 userenv ntdll bcrypt advapi32 kernel32 dbghelp)
target_link_options(moonlight-source PRIVATE -static -static-libgcc -static-libstdc++ -s)

option(BUILD_HARNESS "Compila el programa de prueba" OFF)
if(BUILD_HARNESS)
  add_executable(harness test/harness.cpp)
  target_compile_definitions(harness PRIVATE _WIN32_WINNT=0x0A00)
  target_link_libraries(harness PRIVATE obs-sdk)
  target_link_options(harness PRIVATE -static -static-libgcc -static-libstdc++)
endif()
