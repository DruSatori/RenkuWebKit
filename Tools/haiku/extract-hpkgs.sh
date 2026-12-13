#!/bin/sh
# Copyright 2026 RenkuOS contributors.
# Distributed under the terms of the MIT License.
#
# extract-hpkgs.sh MANIFEST HPKG_DIR DEST
# Checks every package MANIFEST lists ("<sha256>  <file>" lines, # comments) in HPKG_DIR,
# then `package extract`s them all into DEST, which must not exist yet. Fails, without
# creating DEST, if a package is missing or its sha256 does not match. See README-clang.md.
set -e
if [ $# -ne 3 ]; then
	echo "usage: $0 MANIFEST HPKG_DIR DEST" >&2
	exit 2
fi
manifest=$1 hpkgs=$2 dest=$3
if [ -e "$dest" ]; then
	echo "$dest already exists; remove it first" >&2
	exit 1
fi
list=$(grep -v -e '^#' -e '^$' "$manifest")
if ! (cd "$hpkgs" && echo "$list" | sha256sum --check --strict --quiet -); then
	echo "$hpkgs does not match $manifest (missing package or sha256 mismatch)" >&2
	exit 1
fi
rm -rf "$dest.tmp"
mkdir -p "$dest.tmp"
echo "$list" | while read -r sum file; do
	package extract -C "$dest.tmp" "$hpkgs/$file"
done
mv "$dest.tmp" "$dest"
echo "extracted $(echo "$list" | wc -l) packages into $dest"
