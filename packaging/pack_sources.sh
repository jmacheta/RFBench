#!/bin/bash
# pack_sources.sh <prefix of build_sdr.sh> <package directory>: the sources of the LGPL libraries, named after the archive beside them.
set -euo pipefail
archive=$(basename "$(ls "$2"/rfbench-*.tar.gz "$2"/rfbench-*.zip 2>/dev/null | grep -v library-sources | head -1)")
name=${archive%.tar.gz}
tar -czf "$2/${name%.zip}-library-sources.tar.gz" -C "$1" sources
tar -tzf "$2/${name%.zip}-library-sources.tar.gz"
