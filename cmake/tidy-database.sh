#!/bin/sh
# Writes build/tidy/compile_commands.json for clang-tidy: one entry per file of ours, without the flags that clang does not know.
set -e
cd "$(dirname "$0")/.."
mkdir -p build/tidy
jq 'map(select((.output | contains("Debug")) and (.file | test("/\\.cpm-cache/|/build/") | not))
        | .command |= gsub(" -fcontract[^ ]*"; "")) | unique_by(.file)' \
  build/native-linux/compile_commands.json > build/tidy/compile_commands.json
