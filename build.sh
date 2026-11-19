#!/usr/bin/env bash
# ./build.sh          交叉编译 Release → build/win-release/Flick.exe
# ./build.sh debug    交叉编译 Debug（带符号）
# ./build.sh test     宿主机编译并运行核心逻辑单测（不需要 Windows）
set -euo pipefail
cd "$(dirname "$0")"
export PATH="$HOME/.local/bin:$PATH"

mode="${1:-release}"
case "$mode" in
  test)
    mkdir -p build/host
    g++ -std=c++20 -Wall -Wextra -O1 tests/test_core.cpp -o build/host/test_core
    build/host/test_core
    ;;
  release|debug)
    type=$([ "$mode" = debug ] && echo Debug || echo Release)
    if [ ! -f "build/win-$mode/CMakeCache.txt" ]; then
      cmake -S . -B "build/win-$mode" -G Ninja \
        -DCMAKE_TOOLCHAIN_FILE=cmake/llvm-mingw.cmake -DCMAKE_BUILD_TYPE="$type" >/dev/null
    fi
    cmake --build "build/win-$mode"
    exe="build/win-$mode/Flick.exe"
    ls -l "$exe"
    echo "DLL 依赖："
    "$HOME/.local/opt/llvm-mingw/bin/llvm-readobj" --coff-imports "$exe" | awk '/Name: .*\.dll/{print "  " $2}' | sort -u
    ;;
  *) echo "usage: $0 [release|debug|test]"; exit 2 ;;
esac
