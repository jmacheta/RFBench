#!/bin/bash
# build_sdr.sh <prefix>: SoapySDR with the LimeSDR and PlutoSDR modules and what they need, for the release archives.
# The sources of the LGPL libraries go to <prefix>/sources.
# Linux: cmake, ninja, patchelf, the development files of libusb-1.0 and avahi-client, and apt's source packages.
# Windows: Git's bash with cmake, ninja and MSVC in the environment.
set -euo pipefail
windows=
[ "${OS:-}" = Windows_NT ] && windows=1
native() { if command -v cygpath >/dev/null; then cygpath -m "$1"; else echo "$1"; fi; }
prefix=$(native "$(realpath -m "$1")")
work=$(native "$(mktemp -d)")
trap 'rm -rf "$work"' EXIT
mkdir -p "$prefix/licenses" "$prefix/sources"
cp "$0" "$prefix/sources/"
list=$prefix/licenses/SOURCES.txt
cat >"$list" <<'TEXT'
Where the SDR libraries of this archive come from. The sources of libusb, libiio, libad9361, SoapyPlutoSDR and Avahi (LGPL 2.1)
are also in rfbench-<version>-<system>-library-sources.tar.gz beside this archive, with the script that builds them.
SoapyPlutoSDR is changed: it does not look for a local device.
TEXT
if [ "$windows" ]; then
  cat >>"$list" <<'TEXT'
LimeSuite is changed: it reaches the LimeSDR-USB through libusb.
plugins/rfbench_plugin_librevna.dll holds libusb itself; to change it there, build RFBench from its source with the changed libusb.
TEXT
fi

# <repository> <name> <commit>
fetch() {
  git init -q "$work/$2"
  git -C "$work/$2" config core.autocrlf false
  for pause in 10 30 0; do
    git -C "$work/$2" fetch -q --depth 1 "https://github.com/$1" "$3" && break
    [ "$pause" = 0 ] && return 1
    sleep "$pause"
  done
  git -C "$work/$2" checkout -q FETCH_HEAD
}

# <repository> <commit> <name> <license file> <cmake option>...
build() {
  local repository=$1 commit=$2 name=$3 license=$4
  shift 4
  [ -e "$work/$name" ] || fetch "$repository" "$name" "$commit"
  if grep -q "LESSER GENERAL PUBLIC LICENSE" "$work/$name/$license"; then
    tar -cz --exclude .git -C "$work" "$name" >"$prefix/sources/$name.tar.gz"
  fi
  cmake -S "$work/$name" -B "$work/$name/out" -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX="$prefix" -DCMAKE_INSTALL_LIBDIR=lib \
    -DCMAKE_PREFIX_PATH="$prefix" -DCMAKE_POLICY_VERSION_MINIMUM=3.5 "$@" >"$work/$name.log" 2>&1 || { cat "$work/$name.log"; exit 1; }
  cmake --build "$work/$name/out" >>"$work/$name.log" 2>&1 || { tail -50 "$work/$name.log"; exit 1; }
  cmake --install "$work/$name/out" >>"$work/$name.log"
  install -m 644 "$work/$name/$license" "$prefix/licenses/$name.txt"
  echo "$name: https://github.com/$repository commit $commit" | tee -a "$list"
}

usb=()
if [ "$windows" ]; then
  export CC=cl CXX=cl
  export CXXFLAGS="-EHsc -FIchrono" # LimeSuite counts on other headers to bring <chrono>
  export PKG_CONFIG_LIBDIR="$prefix/lib/pkgconfig" # not the libusb of another system
  build libusb/libusb-cmake 92e156b075c0a33873d760a4b8ee37f06fdcb66d libusb libusb/COPYING -DLIBUSB_BUILD_SHARED_LIBS=ON
  usb=(-DLIBUSB_LIBRARIES="$prefix/lib/usb-1.0.lib" -DLIBUSB_INCLUDE_DIR="$prefix/include/libusb-1.0"
    -DLIBUSB_1_LIBRARY="$prefix/lib/usb-1.0.lib" -DLIBUSB_1_INCLUDE_DIR="$prefix/include/libusb-1.0")
fi
build pothosware/SoapySDR 1cf5a539a21414ff509ff7d0eedfc5fa8edb90c6 SoapySDR LICENSE_1_0.txt -DENABLE_PYTHON=OFF -DENABLE_PYTHON2=OFF -DENABLE_PYTHON3=OFF -DENABLE_DOCS=OFF -DENABLE_TESTS=OFF

fetch myriadrf/LimeSuite LimeSuite c2d9e87754586304577beff4dc5b16fb9b72c826
if [ "$windows" ]; then
  # Cypress lets only the makers of a device pass on its CyAPI, so the libusb code of Linux is built
  sed -i 's/\b__unix__\b/_WIN32/; s/LOG_LEVEL, 3/LOG_LEVEL, 1/' "$work"/LimeSuite/src/ConnectionFX3/*.{cpp,h} # level 3 names every device without WinUSB
  sed -i 's/^if(WIN32)/if(FALSE)/; s/^elseif(UNIX)/else()/' "$work/LimeSuite/src/ConnectionFX3/CMakeLists.txt"
  sed -i '1i // Changed for RFBench, 2026-12: libusb on Windows' "$work"/LimeSuite/src/ConnectionFX3/*.{cpp,h}
  sed -i '1i # Changed for RFBench, 2026-12: libusb on Windows' "$work/LimeSuite/src/ConnectionFX3/CMakeLists.txt"
  sed -n '3,/WHQL/p; /RE-CERTIFICATION/p' "$work/LimeSuite/src/ConnectionFTDI/FTD3XXLibrary/FTD3XX.h" | iconv -f latin1 -t utf-8 >"$prefix/licenses/FTD3XX.txt"
fi
build myriadrf/LimeSuite c2d9e87754586304577beff4dc5b16fb9b72c826 LimeSuite COPYING "${usb[@]}" -DENABLE_GUI=OFF -DENABLE_DESKTOP=OFF -DENABLE_OCTAVE=OFF \
  -DENABLE_QUICKTEST=OFF -DENABLE_LIME_UTIL=OFF -DENABLE_EXAMPLES=OFF -DENABLE_UTILITIES=OFF -DENABLE_SIMD_FLAGS=none
install -m 644 "$work/LimeSuite/external/kissFFT/COPYING" "$prefix/licenses/kissFFT.txt"
install -m 644 "$work/LimeSuite/external/cpp-feather-ini-parser/LICENSE" "$prefix/licenses/cpp-feather-ini-parser.txt"

build GNOME/libxml2 04af2cabb9f859c198b8a553c028a87481199410 libxml2 Copyright -DLIBXML2_WITH_PYTHON=OFF -DLIBXML2_WITH_ICONV=OFF -DLIBXML2_WITH_ICU=OFF -DLIBXML2_WITH_LZMA=OFF \
  -DLIBXML2_WITH_ZLIB=OFF -DLIBXML2_WITH_PROGRAMS=OFF -DLIBXML2_WITH_TESTS=OFF
build analogdevicesinc/libiio a0eca0d2bf10326506fb762f0eec14255b27bef5 libiio COPYING.txt "${usb[@]}" -DWITH_IIOD=OFF -DWITH_TESTS=OFF -DWITH_LOCAL_BACKEND=OFF \
  -DWITH_USB_BACKEND=ON -DWITH_NETWORK_BACKEND=ON -DHAVE_DNS_SD=ON -DINSTALL_UDEV_RULE=OFF
build analogdevicesinc/libad9361-iio 7cc4cdbf575571d3b8581b183bea4591861e99fb libad9361 LICENSE -DWITH_DOC=OFF
fetch pothosware/SoapyPlutoSDR SoapyPlutoSDR 422a9b306f765499dd3e9a4c3400fa39816dcfdb
sed -i 's/{"local", /{/' "$work/SoapyPlutoSDR/PlutoSDR_Registration.cpp" # this computer is no PlutoSDR: a warning at every start
sed -i '1i // Changed for RFBench, 2026-12: no local device' "$work/SoapyPlutoSDR/PlutoSDR_Registration.cpp" # the LGPL asks for it
build pothosware/SoapyPlutoSDR 422a9b306f765499dd3e9a4c3400fa39816dcfdb SoapyPlutoSDR LICENSE
[ "$windows" ] && exit
echo "libstdc++, libgcc_s: https://launchpad.net/~ubuntu-toolchain-r/+archive/ubuntu/test, source package $(dpkg-query -W -f '${source:Package} ${source:Version}' libstdc++6)" >>"$list"

# From the distribution, where they are; libudev and libsystemd belong to the running system.
for library in libusb-1.0.so.0 libavahi-client.so.3 libavahi-common.so.3 libdbus-1.so.3; do
  cp -L "$(ldconfig -p | awk -v name="$library" '$1 == name { print $NF; exit }')" "$prefix/lib/$library"
done
for package in libusb-1.0-0 libavahi-client3 libdbus-1-3; do
  cp -L "/usr/share/doc/$package/copyright" "$prefix/licenses/$package.txt"
  # shellcheck disable=SC2016 # fields of dpkg-query
  dpkg-query -W -f '${Package}: source package ${source:Package} ${source:Version} of '"$(. /etc/os-release && echo "$PRETTY_NAME")"'\n' "$package" | tee -a "$list"
done
# shellcheck disable=SC2016 # fields of dpkg-query
(cd "$prefix/sources" && dpkg-query -W -f '${source:Package}=${source:Version}\n' libusb-1.0-0 libavahi-client3 | xargs apt-get source -qq --download-only)
chmod u+w "$prefix"/lib/*.so*
find "$prefix/lib" -maxdepth 1 -name '*.so*' -type f -exec patchelf --set-rpath '$ORIGIN' {} +
patchelf --set-rpath '$ORIGIN/../..' "$prefix"/lib/SoapySDR/modules0.8/*.so
