#!/usr/bin/env python3
"""Packs a directory of projectM presets into bundles for a Qt resource file.

There are ~10,000 presets, and they're much alike. Compressed one by one they
take 35 MB, but compressed together they take a few, so each directory of
presets becomes one bundle, which rcc then compresses.

Usage:

  pack_projectm_presets.py PRESETS_DIR OUTPUT_DIR QRC_FILE

    Writes the bundles into OUTPUT_DIR, and a QRC_FILE that puts them in the
    resource file.

src/visualisations/projectmpresetbundle.cpp reads them. In the resource file,
under /projectm-presets:

  index        The path of every preset, relative to /projectm-presets.
  bundles/DIR  The names and contents of the presets in DIR.

Both are a list as QDataStream writes one: the number of items, then each
item's length and bytes. In a bundle the names and contents alternate. The
names are in UTF-8.
"""

import os
import shutil
import struct
import sys
from xml.sax.saxutils import escape, quoteattr


def write_list(path, items):
  with open(path, "wb") as f:
    f.write(struct.pack(">I", len(items)))
    for item in items:
      f.write(struct.pack(">I", len(item)))
      f.write(item)


def find_presets(presets_dir):
  """Returns {directory: [preset names]}, with paths relative and using /."""
  ret = {}
  for root, _, names in os.walk(presets_dir):
    presets = sorted(n for n in names if n.lower().endswith((".milk", ".prjm")))
    if presets:
      directory = os.path.relpath(root, presets_dir).replace(os.sep, "/")
      ret["" if directory == "." else directory] = presets
  return ret


def main(presets_dir, output_dir, qrc_file):
  directories = find_presets(presets_dir)
  if not directories:
    sys.exit("No projectM presets in " + presets_dir)
  if "" in directories:
    sys.exit("projectM presets have to be in a subdirectory of " + presets_dir)
  for directory in directories:
    parent = os.path.dirname(directory)
    while parent:
      # A resource can't be both a bundle and a directory of them.
      if parent in directories:
        sys.exit(f"{parent} has projectM presets, but so does {directory}")
      parent = os.path.dirname(parent)

  shutil.rmtree(output_dir, ignore_errors=True)
  os.makedirs(output_dir)

  index = []
  files = [("index", "index")]
  for i, (directory, names) in enumerate(sorted(directories.items())):
    items = []
    for name in names:
      with open(os.path.join(presets_dir, directory, name), "rb") as f:
        items += [name.encode(), f.read()]
      index.append(f"{directory}/{name}".encode())
    # Numbered, as Windows limits the length of a path.
    write_list(os.path.join(output_dir, str(i)), items)
    files.append(("bundles/" + directory, str(i)))
  write_list(os.path.join(output_dir, "index"), index)

  with open(qrc_file, "w", encoding="utf-8") as f:
    f.write('<RCC>\n  <qresource prefix="/projectm-presets">\n')
    for alias, name in files:
      path = os.path.abspath(os.path.join(output_dir, name)).replace(
          os.sep, "/")
      f.write(f"    <file alias={quoteattr(alias)}>{escape(path)}</file>\n")
    f.write("  </qresource>\n</RCC>\n")


if __name__ == "__main__":
  if len(sys.argv) != 4:
    sys.exit(__doc__)
  main(*sys.argv[1:])
