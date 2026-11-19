# 在 Linux 上交叉编译 Windows x64。默认使用 ~/.local/opt/llvm-mingw（免 root 便携工具链），
# 可用 -DLLVM_MINGW=/path 覆盖。
set(CMAKE_SYSTEM_NAME Windows)
set(CMAKE_SYSTEM_PROCESSOR x86_64)

set(LLVM_MINGW "$ENV{HOME}/.local/opt/llvm-mingw" CACHE PATH "llvm-mingw root")
set(_triple x86_64-w64-mingw32)
set(CMAKE_C_COMPILER   ${LLVM_MINGW}/bin/${_triple}-clang)
set(CMAKE_CXX_COMPILER ${LLVM_MINGW}/bin/${_triple}-clang++)
set(CMAKE_RC_COMPILER  ${LLVM_MINGW}/bin/${_triple}-windres)

set(CMAKE_FIND_ROOT_PATH ${LLVM_MINGW}/${_triple})
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
