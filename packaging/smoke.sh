#!/bin/sh
# smoke.sh <unpacked archive>: the plugins load, the simulation is found and the web UI is served.
set -eu
cd "$1"
rfb=./rfb
[ -e rfb.exe ] && rfb=./rfb.exe
log=$(mktemp)
$rfb devices >"$log" 2>&1
cat "$log"
grep -q sim:analyzer "$log"
$rfb serve --port 18080 --no-announce >"$log" 2>&1 &
server=$!
trap 'kill $server' EXIT
page=$(mktemp)
for _ in $(seq 50); do
  curl -fsS http://127.0.0.1:18080/ -o "$page" 2>/dev/null && break
  sleep 0.2
done
cat "$log"
grep -q '<script' "$page"
if grep -E 'rfbench_plugin_|loadModule' "$log"; then
  echo "a plugin or a SoapySDR module did not load" && exit 1
fi
echo "smoke ok"
