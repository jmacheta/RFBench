#!/bin/sh
# make_deb.sh <archive.tar.gz>: the same files as a Debian package beside the archive, with the USB rules, the command rfb and a menu entry.
set -eu
umask 022
archive=$(realpath "$1")
name=$(basename "$archive" .tar.gz) # rfbench-<version>-linux-<architecture>
version=$(echo "$name" | cut -d- -f2)
case $name in *-x86_64) architecture=amd64 ;; *) architecture=arm64 ;; esac
tree=$(mktemp -d)
trap 'rm -rf "$tree"' EXIT
chmod 755 "$tree"
mkdir -p "$tree/DEBIAN" "$tree/opt/rfbench" "$tree/usr/bin" "$tree/usr/lib/udev/rules.d" "$tree/usr/share/applications"
tar xf "$archive" -C "$tree/opt/rfbench" --strip-components=1
mv "$tree/opt/rfbench/udev/60-rfbench.rules" "$tree/usr/lib/udev/rules.d/" && rmdir "$tree/opt/rfbench/udev"
ln -s /opt/rfbench/rfb "$tree/usr/bin/rfb"
cat >"$tree/usr/share/applications/rfbench.desktop" <<END
[Desktop Entry]
Type=Application
Name=RFBench
Comment=Control RF instruments from the browser
Exec=/opt/rfbench/rfb
Terminal=true
Categories=Science;Electronics;HamRadio;
END
cat >"$tree/DEBIAN/control" <<END
Package: rfbench
Version: $version
Architecture: $architecture
Maintainer: RFBench <https://github.com/jmacheta/RFBench>
Homepage: https://github.com/jmacheta/RFBench
Section: electronics
Priority: optional
Depends: libc6 (>= 2.35), libudev1, libsystemd0
Recommends: xdg-utils
Description: spectrum analyzers, network analyzers and SDRs in a browser
 Controls tinySA, NanoVNA, LibreVNA, LibreCAL, LimeSDR, PlutoSDR, R&S FSH, Siglent SSA and Tektronix RSA.
END
cat >"$tree/DEBIAN/postinst" <<'END'
#!/bin/sh
udevadm control --reload 2>/dev/null && udevadm trigger --subsystem-match=usb --subsystem-match=tty 2>/dev/null || true
END
chmod 755 "$tree/DEBIAN/postinst"
dpkg-deb --root-owner-group --build "$tree" "$(dirname "$archive")/$name.deb"
