#!/bin/sh
# Builds the mod and packages everything into one self-contained dist/HoneyCoop.exe (the release asset).
set -e
cd "$(dirname "$0")"
VERSION=$(tr -d ' \r\n' < VERSION)
B="/c/Users/Pioam/AppData/Local/Microsoft/WinGet/Packages/MartinStorsjo.LLVM-MinGW.UCRT_Microsoft.Winget.Source_8wekyb3d8bbwe/llvm-mingw-20261117-ucrt-x86_64"
sh build.sh

P=dist/payload
rm -rf dist
mkdir -p "$P/files"
# PowerShell 5.1 reads BOM-less scripts as ANSI: add a UTF-8 BOM so accents survive.
printf '\357\273\277' > "$P/HoneyCoop-Launcher.ps1"
cat launcher/HoneyCoop-Launcher.ps1 >> "$P/HoneyCoop-Launcher.ps1"
cp launcher/art/logo.ico launcher/art/logo.png "$P/"
cp out/honeycoop.dll data/globals.txt data/handles.txt data/engine_globals.txt data/cursor.png data/leader_look_vars.txt "$P/files/"
cp ../AurieCore-x86-ORIGINAL-backup.dll "$P/files/AurieCore-x86.dll"
cp ../HoneyCultTest/AurieDeploy32.exe "$P/files/"
cp "$B/i686-w64-mingw32/bin/libc++.dll" "$B/i686-w64-mingw32/bin/libunwind.dll" "$P/files/"
powershell -NoProfile -Command "Compress-Archive -Path 'dist/payload/*' -DestinationPath 'dist/payload.zip' -Force"

(cd launcher/exe && "$B/bin/x86_64-w64-mingw32-windres.exe" icon.rc -O coff -o ../../dist/icon.o)
"$B/bin/x86_64-w64-mingw32-clang++.exe" -std=c++20 -O2 -municode -mwindows launcher/exe/launcher.cpp dist/icon.o \
  -static -static-libgcc -static-libstdc++ -lshell32 -o dist/stub.exe
python -I launcher/exe/pack.py dist/stub.exe dist/payload.zip "$VERSION" dist/HoneyCoop.exe
rm -f dist/stub.exe dist/icon.o
ls -la dist/HoneyCoop.exe
