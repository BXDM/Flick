cmake_minimum_required(VERSION 3.20)
project(Flick VERSION 0.1.0 LANGUAGES CXX RC)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

# exe 和 dll 共用的全部代码（窗口、解码、渲染……）
set(FLICK_SOURCES
  src/entry.cpp
  src/app.cpp
  src/decoder.cpp
  src/renderer.cpp
  src/folder.cpp
  src/filecache.cpp
  src/thumbs.cpp
  src/clipboard.cpp
  src/svgicon.cpp
  src/register.cpp
  src/trace.cpp
  src/res/app.rc)

# Flick.exe：原生版
add_executable(Flick WIN32 src/main.cpp ${FLICK_SOURCES})
# Flick.dll：Python 版（python/flick.pyw 用 ctypes 加载），与 exe 同一份代码
add_library(FlickDll SHARED src/dllmain.cpp ${FLICK_SOURCES})
set_target_properties(FlickDll PROPERTIES OUTPUT_NAME Flick PREFIX "")

# app.rc 引用的图标、SVG、清单改了也要重新编资源（windres 不会自动报告这些依赖）
file(GLOB FLICK_RC_DEPS CONFIGURE_DEPENDS
  ${CMAKE_SOURCE_DIR}/src/res/app.ico
  ${CMAKE_SOURCE_DIR}/src/res/app.manifest
  ${CMAKE_SOURCE_DIR}/src/res/resource.h
  ${CMAKE_SOURCE_DIR}/src/res/icons/*.svg
  ${CMAKE_SOURCE_DIR}/src/res/filetypes/*.ico)
set_source_files_properties(src/res/app.rc PROPERTIES OBJECT_DEPENDS "${FLICK_RC_DEPS}")

foreach(t Flick FlickDll)
  target_compile_definitions(${t} PRIVATE
    UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX
    _WIN32_WINNT=0x0A00 WINVER=0x0A00 NTDDI_VERSION=0x0A000006)
  target_compile_options(${t} PRIVATE -Wall -Wextra)
  target_link_libraries(${t} PRIVATE
    d2d1 d3d11 dxgi dcomp dwmapi dwrite windowscodecs
    dxguid gdi32 imm32 ole32 shell32 shlwapi user32 uuid)
endforeach()
# -static：libc++/libunwind 静态链接，产物只依赖系统 DLL（UCRT 为 Win10 自带）。
target_link_options(Flick PRIVATE -municode -static $<$<CONFIG:Release>:-s>)
target_link_options(FlickDll PRIVATE -static $<$<CONFIG:Release>:-s>)
