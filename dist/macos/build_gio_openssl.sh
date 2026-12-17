#!/bin/bash
# Builds glib-networking's OpenSSL TLS module from the sources of the
# installed Homebrew glib-networking, against Homebrew's glib and the OpenSSL
# that Homebrew's Qt links. Homebrew builds only the GnuTLS module, and its
# GnuTLS has no ML-KEM, so GStreamer's HTTPS streams would get TLS 1.3 but
# no post-quantum key exchange. dist/macdeploy.py bundles this module in
# place of GnuTLS's when CLEMENTINE_GIO_OPENSSL_MODULE names the output dir.
#
# Usage: build_gio_openssl.sh <output dir>
#
# The module is written to <output dir>/libgioopenssl.so.
set -euo pipefail

if [[ $# -ne 1 ]]; then
  echo "Usage: $0 <output dir>" >&2
  exit 2
fi

mkdir -p "$1"
output_dir="$(cd "$1" && pwd)"

version="$(brew list --versions glib-networking | awk '{print $2}')"
version="${version%_*}"  # Drop a Homebrew revision such as _1.
if [[ -z "$version" ]]; then
  echo "glib-networking isn't installed" >&2
  exit 1
fi
echo "Installed glib-networking: $version"

# The OpenSSL that QtNetwork links, so the bundle carries one copy.
qtnetwork="$(brew --prefix qtbase)/lib/QtNetwork.framework/Versions/A/QtNetwork"
libssl="$(otool -L "$qtnetwork" | awk '$1 ~ /\/libssl\.[0-9]+\.dylib$/ { print $1; exit }')"
if [[ -z "$libssl" ]]; then
  echo "QtNetwork doesn't link libssl" >&2
  exit 1
fi
openssl_prefix="$(dirname "$(dirname "$libssl")")"
echo "OpenSSL: $openssl_prefix"

# Target the same macOS version as the installed libgio.
libgio="$(brew --prefix glib)/lib/libgio-2.0.0.dylib"
deployment_target="$(otool -l "$libgio" | awk '/LC_BUILD_VERSION/ { f = 1 } f && $1 == "minos" { print $2; exit }')"
if [[ -z "$deployment_target" ]]; then
  echo "Couldn't read the macOS version libgio targets" >&2
  exit 1
fi
echo "macOS deployment target: $deployment_target"

# The sources Homebrew built the installed glib-networking from.
brew fetch --quiet --build-from-source glib-networking
tarball="$(brew --cache --build-from-source glib-networking)"
src_name="glib-networking-$version"
case "$(basename "$tarball")" in
  *"$src_name".tar.*) ;;
  *)
    echo "Source tarball $tarball isn't for glib-networking $version" >&2
    exit 1
    ;;
esac

work_dir="$(mktemp -d -t gio-openssl)"
trap 'rm -rf "$work_dir"' EXIT

echo "Extracting $tarball"
tar -xf "$tarball" -C "$work_dir"
src_dir="$work_dir/$src_name"

# The OpenSSL backend's macOS-only code declares variables after statements
# (gtlsdatabase-openssl.c), which the project's own
# -Werror=declaration-after-statement rejects. Nobody upstream builds it on
# macOS, so drop that flag. Fail if it's gone, so this gets revisited.
if ! grep -qF "'-Werror=declaration-after-statement'," "$src_dir/meson.build"; then
  echo "meson.build no longer sets -Werror=declaration-after-statement" >&2
  exit 1
fi
sed -i '' "s/'-Werror=declaration-after-statement',//" "$src_dir/meson.build"

export MACOSX_DEPLOYMENT_TARGET="$deployment_target"
export PKG_CONFIG_PATH="$openssl_prefix/lib/pkgconfig${PKG_CONFIG_PATH:+:$PKG_CONFIG_PATH}"
meson setup "$work_dir/build" "$src_dir" \
  --buildtype=release \
  -Dgnutls=disabled \
  -Dopenssl=enabled \
  -Dlibproxy=disabled \
  -Dgnome_proxy=disabled \
  -Denvironment_proxy=disabled \
  -Dtests=false
meson compile -C "$work_dir/build"

module="$(find "$work_dir/build" -name libgioopenssl.so -type f | head -n 1)"
if [[ -z "$module" ]]; then
  echo "libgioopenssl.so wasn't built" >&2
  exit 1
fi
if ! otool -L "$module" | grep -qF "$openssl_prefix/lib/"; then
  echo "libgioopenssl.so doesn't link $openssl_prefix" >&2
  otool -L "$module" >&2
  exit 1
fi
out="$output_dir/libgioopenssl.so"
cp "$module" "$out"
codesign --force --sign - "$out"

echo "Wrote $out"
