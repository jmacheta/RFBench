#!/bin/sh
# smoke.sh <unpacked archive>: the plugins load, the simulation is found and the web UI is served.
set -eu
cd "$1"
rfb=./rfb
[ -e rfb.exe ] && rfb=./rfb.exe
log=$(mktemp)
# the license of every library that is in the archive
while read -r file license; do
  # shellcheck disable=SC2086 # a pattern
  if ls $file >/dev/null 2>&1 && ! [ -s "licenses/$license.txt" ]; then
    echo "licenses/$license.txt is missing" && exit 1
  fi
done <<'END'
rfb* argparse
rfb* civetweb
rfb* clsx
rfb* ibm-plex-sans
rfb* nlohmann_json
rfb* pocketfft
rfb* spdlog
rfb* svelte
rfb* turbo
rfb* uplot
lib/libstdc++* gcc
lib/libstdc++* GPL-3
lib/libusb* libusb-1.0-0
lib/libavahi* libavahi-client3
lib/libdbus* libdbus-1-3
libusb* libusb
*LimeSuite.dll FTD3XX
*/*SoapySDR* SOURCES
*/*SoapySDR* SoapySDR
*/*SoapySDR* LimeSuite
*/*SoapySDR* kissFFT
*/*SoapySDR* cpp-feather-ini-parser
*/*SoapySDR* libxml2
*/*SoapySDR* libiio
*/*SoapySDR* libad9361
*/*SoapySDR* SoapyPlutoSDR
END
if [ -d lib/SoapySDR ] && ! ls plugins/rfbench_plugin_soapy* >/dev/null 2>&1; then
  echo "the SDR modules are there, the plugin is not" && exit 1
fi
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
[ -s profiles/itu_r_sm.329-13.json ]
if grep -E 'rfbench_plugin_|loadModule' "$log"; then
  echo "a plugin or a SoapySDR module did not load" && exit 1
fi
echo "smoke ok"
