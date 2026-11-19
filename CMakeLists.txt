cmake_minimum_required(VERSION 3.20)
project(Flick VERSION 0.1.0 LANGUAGES CXX RC)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

add_executable(Flick WIN32
  src/main.cpp
  src/app.cpp
  src/decoder.cpp
  src/renderer.cpp
  src/folder.cpp
  src/trace.cpp
  src/res/app.rc)

target_compile_definitions(Flick PRIVATE
  UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX
  _WIN32_WINNT=0x0A00 WINVER=0x0A00 NTDDI_VERSION=0x0A000006)
target_compile_options(Flick PRIVATE -Wall -Wextra)
# -static：libc++/libunwind 静态链接，产物是单个 exe，只依赖系统 DLL（UCRT 为 Win10 自带）。
target_link_options(Flick PRIVATE -municode -static $<$<CONFIG:Release>:-s>)
target_link_libraries(Flick PRIVATE
  d2d1 d3d11 dxgi dcomp dwrite windowscodecs
  ole32 shell32 shlwapi user32 uuid)
