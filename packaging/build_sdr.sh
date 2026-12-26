#!/bin/bash
# build_sdr.sh <prefix>: SoapySDR with the LimeSDR and PlutoSDR modules and what they need, for the Linux archive.
# Needs cmake, ninja, patchelf and the development files of libusb-1.0 and avahi-client.
set -euo pipefail
prefix=$(realpath -m "$1")
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
mkdir -p "$prefix/licenses"
echo "The sources of the libraries in lib/. SoapyPlutoSDR: without its scan for a local device." >"$prefix/licenses/SOURCES.txt"

# <repository> <name> <commit>
fetch() {
  git init -q "$work/$2"
  git -C "$work/$2" fetch -q --depth 1 "https://github.com/$1" "$3"
  git -C "$work/$2" checkout -q FETCH_HEAD
}

# <repository> <commit> <name> <license file> <cmake option>...
build() {
  local repository=$1 commit=$2 name=$3 license=$4
  shift 4
  [ -e "$work/$name" ] || fetch "$repository" "$name" "$commit"
  cmake -S "$work/$name" -B "$work/$name/out" -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX="$prefix" -DCMAKE_INSTALL_LIBDIR=lib \
    -DCMAKE_PREFIX_PATH="$prefix" -DCMAKE_POLICY_VERSION_MINIMUM=3.5 "$@" >"$work/$name.log" || { cat "$work/$name.log"; exit 1; }
  cmake --build "$work/$name/out" >>"$work/$name.log" 2>&1 || { tail -50 "$work/$name.log"; exit 1; }
  cmake --install "$work/$name/out" >>"$work/$name.log"
  install -m 644 "$work/$name/$license" "$prefix/licenses/$name.txt"
  echo "$name: https://github.com/$repository commit $commit" | tee -a "$prefix/licenses/SOURCES.txt"
}

build pothosware/SoapySDR 1cf5a539a21414ff509ff7d0eedfc5fa8edb90c6 SoapySDR LICENSE_1_0.txt -DENABLE_PYTHON=OFF -DENABLE_PYTHON2=OFF -DENABLE_PYTHON3=OFF -DENABLE_DOCS=OFF -DENABLE_TESTS=OFF
build myriadrf/LimeSuite c2d9e87754586304577beff4dc5b16fb9b72c826 LimeSuite COPYING -DENABLE_GUI=OFF -DENABLE_DESKTOP=OFF -DENABLE_OCTAVE=OFF -DENABLE_QUICKTEST=OFF \
  -DENABLE_LIME_UTIL=OFF -DENABLE_EXAMPLES=OFF -DENABLE_UTILITIES=OFF -DENABLE_SIMD_FLAGS=none
build GNOME/libxml2 04af2cabb9f859c198b8a553c028a87481199410 libxml2 Copyright -DLIBXML2_WITH_PYTHON=OFF -DLIBXML2_WITH_ICONV=OFF -DLIBXML2_WITH_ICU=OFF -DLIBXML2_WITH_LZMA=OFF \
  -DLIBXML2_WITH_ZLIB=OFF -DLIBXML2_WITH_PROGRAMS=OFF -DLIBXML2_WITH_TESTS=OFF
build analogdevicesinc/libiio a0eca0d2bf10326506fb762f0eec14255b27bef5 libiio COPYING.txt -DWITH_IIOD=OFF -DWITH_TESTS=OFF -DWITH_LOCAL_BACKEND=OFF -DWITH_USB_BACKEND=ON \
  -DWITH_NETWORK_BACKEND=ON -DHAVE_DNS_SD=ON -DINSTALL_UDEV_RULE=OFF
build analogdevicesinc/libad9361-iio 7cc4cdbf575571d3b8581b183bea4591861e99fb libad9361 LICENSE -DWITH_DOC=OFF
fetch pothosware/SoapyPlutoSDR SoapyPlutoSDR 422a9b306f765499dd3e9a4c3400fa39816dcfdb
sed -i 's/{"local", /{/' "$work/SoapyPlutoSDR/PlutoSDR_Registration.cpp" # this computer is no PlutoSDR: a warning at every start
build pothosware/SoapyPlutoSDR 422a9b306f765499dd3e9a4c3400fa39816dcfdb SoapyPlutoSDR LICENSE

# From the distribution, where they are; libudev and libsystemd belong to the running system.
for library in libusb-1.0.so.0 libavahi-client.so.3 libavahi-common.so.3 libdbus-1.so.3; do
  cp -L "$(ldconfig -p | awk -v name="$library" '$1 == name { print $NF; exit }')" "$prefix/lib/$library"
done
for package in libusb-1.0-0 libavahi-client3 libdbus-1-3; do
  cp -L "/usr/share/doc/$package/copyright" "$prefix/licenses/$package.txt"
  # shellcheck disable=SC2016 # fields of dpkg-query
  dpkg-query -W -f '${Package}: source package ${source:Package} ${source:Version} of '"$(. /etc/os-release && echo "$PRETTY_NAME")"'\n' "$package" | tee -a "$prefix/licenses/SOURCES.txt"
done
chmod u+w "$prefix"/lib/*.so*
find "$prefix/lib" -maxdepth 1 -name '*.so*' -type f -exec patchelf --set-rpath '$ORIGIN' {} +
patchelf --set-rpath '$ORIGIN/../..' "$prefix"/lib/SoapySDR/modules0.8/*.so
