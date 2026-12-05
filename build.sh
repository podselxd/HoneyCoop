#!/bin/sh
# Builds honeycoop.dll (32-bit) with the project's LLVM-MinGW toolchain.
set -e
cd "$(dirname "$0")"
B="/c/Users/Pioam/AppData/Local/Microsoft/WinGet/Packages/MartinStorsjo.LLVM-MinGW.UCRT_Microsoft.Winget.Source_8wekyb3d8bbwe/llvm-mingw-20261117-ucrt-x86_64/bin"
mkdir -p out
"$B/i686-w64-mingw32-clang++.exe" -std=c++20 -O2 -Wall -Wno-unused-function -shared src/honeycoop.cpp \
  -static -static-libgcc -static-libstdc++ -lws2_32 -lgdi32 -o out/honeycoop.dll
echo "built out/honeycoop.dll"
