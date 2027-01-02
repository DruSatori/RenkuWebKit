#!/bin/sh
# Copyright (c) 2027 Dru Satori @ Druware Software Designs
# SPDX-License-Identifier: MIT
#
# fetch-w3c.sh OUTDIR [REVISION]: the encrypted-media tests of web-platform-tests (3-clause BSD licence) and what they need, for
# eme-w3c.html. They are not kept here. list.txt has the Clear Key tests that work without the W3C's own server.
set -eu
out=${1:?usage: fetch-w3c.sh OUTDIR [REVISION]}
revision=${2:-master}
mkdir -p "$out"
cd "$out"
[ -d .git ] || git init -q
git remote add origin https://github.com/web-platform-tests/wpt.git 2>/dev/null || true
git sparse-checkout set --no-cone /encrypted-media/ /resources/testharness.js /resources/testharnessreport.js /resources/testharness.css
git fetch -q --depth 1 --filter=blob:none origin "$revision"
git checkout -q FETCH_HEAD
(cd encrypted-media && ls clearkey-*.html | grep -v '\.sub\.' > list.txt)
echo "$(git rev-parse HEAD): $(wc -l < encrypted-media/list.txt) tests"
