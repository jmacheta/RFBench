#!/bin/sh
# Runs a cross-built program under Wine: run.sh <msvc-wine directory> <program> [arguments]. The C++ runtimes are not
# part of a Wine prefix, so their directories go into WINEPATH.
msvc=$1
shift
for directory in "$msvc"/VC/Redist/MSVC/*/debug_nonredist/x64/Microsoft.*.DebugCRT "$msvc"/VC/Redist/MSVC/*/x64/Microsoft.*.CRT \
  "$msvc/Windows Kits/10/bin/"*/x64/ucrt; do
  WINEPATH="${WINEPATH:+$WINEPATH;}$directory"
done
export WINEPATH WINEDEBUG="${WINEDEBUG:--all}"
exec wine "$@"
