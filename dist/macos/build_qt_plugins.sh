#!/bin/bash
# Builds Qt's cocoa platform plugin from the sources of the installed
# Homebrew qtbase, with Clementine's patches applied, against that installed
# Qt. dist/macdeploy.py bundles it in place of Homebrew's when
# CLEMENTINE_PATCHED_QT_PLUGINS names the output dir.
#
# Usage: build_qt_plugins.sh <patch dir> <output dir>
#
# Every *.patch in <patch dir> is applied with patch -p1 in the qtbase
# source dir, and the build fails if one doesn't apply: when Homebrew moves
# to a Qt with the fix, drop the patch. The plugin is written to
# <output dir>/platforms/libqcocoa.dylib.
set -euo pipefail

if [[ $# -ne 2 ]]; then
  echo "Usage: $0 <patch dir> <output dir>" >&2
  exit 2
fi

script_dir="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
patch_dir="$(cd "$1" && pwd)"
mkdir -p "$2"
output_dir="$(cd "$2" && pwd)"
jobs="${JOBS:-$(( $(sysctl -n hw.ncpu) / 2 ))}"
(( jobs >= 1 )) || jobs=1

qtbase_prefix="$(brew --prefix qtbase)"
qt_version="$(brew list --versions qtbase | awk '{print $2}')"
qt_version="${qt_version%_*}"  # Drop a Homebrew revision such as _1.
if [[ -z "$qt_version" ]]; then
  echo "qtbase isn't installed" >&2
  exit 1
fi
echo "Installed qtbase: $qt_version at $qtbase_prefix"

# Target the same macOS version as the installed Qt.
qtcore="$qtbase_prefix/lib/QtCore.framework/Versions/A/QtCore"
deployment_target="$(otool -l "$qtcore" | awk '/LC_BUILD_VERSION/ { f = 1 } f && $1 == "minos" { print $2; exit }')"
if [[ -z "$deployment_target" ]]; then
  echo "Couldn't read the macOS version QtCore targets" >&2
  exit 1
fi
echo "macOS deployment target: $deployment_target"

# The sources Homebrew built the installed qtbase from.
brew fetch --quiet --build-from-source qtbase
tarball="$(brew --cache --build-from-source qtbase)"
src_name="qtbase-everywhere-src-$qt_version"
case "$(basename "$tarball")" in
  *"$src_name".tar.*) ;;
  *)
    echo "Source tarball $tarball isn't for qtbase $qt_version" >&2
    exit 1
    ;;
esac

work_dir="$(mktemp -d -t qt-patched-plugins)"
trap 'rm -rf "$work_dir"' EXIT

echo "Extracting $tarball"
tar -xf "$tarball" -C "$work_dir" "$src_name/src/plugins/platforms/cocoa"
src_dir="$work_dir/$src_name"

shopt -s nullglob
patches=("$patch_dir"/*.patch)
shopt -u nullglob
if [[ ${#patches[@]} -eq 0 ]]; then
  echo "No patches in $patch_dir" >&2
  exit 1
fi
for p in "${patches[@]}"; do
  echo "Applying $(basename "$p")"
  patch -p1 --forward --batch -d "$src_dir" < "$p"
done

# Homebrew's qtbase is built with Vulkan, so the plugin's sources include
# the Vulkan and MoltenVK headers. They're build-only dependencies of
# qtbase, so take them from the Homebrew bottles without installing them.
vulkan_include="$work_dir/vulkan/include"
mkdir -p "$vulkan_include"
for formula in vulkan-headers molten-vk; do
  brew fetch --quiet "$formula"
  bottle="$(brew --cache "$formula")"
  echo "Extracting headers from $bottle"
  tar -xzf "$bottle" -C "$work_dir/vulkan" "$formula/*/include"
  cp -R "$work_dir/vulkan/$formula"/*/include/. "$vulkan_include/"
done

cmake -S "$script_dir/qt-plugins" -B "$work_dir/build" \
  -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_PREFIX_PATH="$qtbase_prefix" \
  -DCMAKE_OSX_DEPLOYMENT_TARGET="$deployment_target" \
  -DQT_VERSION="$qt_version" \
  -DQTBASE_SOURCE_DIR="$src_dir" \
  -DVulkan_INCLUDE_DIR="$vulkan_include"
cmake --build "$work_dir/build" --target QCocoaIntegrationPlugin -j "$jobs"

plugin="$(find "$work_dir/build" -name libqcocoa.dylib -type f | head -n 1)"
if [[ -z "$plugin" ]]; then
  echo "libqcocoa.dylib wasn't built" >&2
  exit 1
fi
out="$output_dir/platforms/libqcocoa.dylib"
mkdir -p "$output_dir/platforms"
cp "$plugin" "$out"

# Refer to Qt's frameworks the way Homebrew's own plugins do: through
# @rpath, with an rpath from share/qt/plugins/platforms to lib.
otool -L "$out" | awk 'NR > 1 { print $1 }' | while read -r dep; do
  if [[ "$dep" == "$qtbase_prefix/lib/"* ]]; then
    install_name_tool -change "$dep" "@rpath/${dep#"$qtbase_prefix/lib/"}" "$out"
  fi
done
otool -l "$out" | awk '$1 == "cmd" && $2 == "LC_RPATH" { f = 1 } f && $1 == "path" { print $2; f = 0 }' |
  while read -r rpath; do
    install_name_tool -delete_rpath "$rpath" "$out"
  done
install_name_tool -add_rpath "@loader_path/../../../../lib" "$out"
codesign --force --sign - "$out"

echo "Wrote $out"
