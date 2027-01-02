#!/bin/sh
# Copyright (c) 2027 Dru Satori @ Druware Software Designs
# SPDX-License-Identifier: MIT
#
# run-wrong-key.sh FIXTURES BUILDDIR FFMPEG_PREFIX SECONDS [SEED]: builds WrongKeyFuzz with ASan and UBSan against a static FFmpeg
# that was configured with --extra-cflags=-fsanitize=address,undefined, and runs it. FFMPEG_EXTRA_LIBS: what that FFmpeg needs
# besides itself. UBSan reports are only printed (FFmpeg has known harmless ones), ASan's end the run; both go to
# BUILDDIR/wrong-key.log. Exit status 0 if there was no ASan report.
set -eu
fixtures=$(cd "${1:?}" && pwd)
mkdir -p "${2:?}"
build=$(cd "$2" && pwd)
ffmpeg=$(cd "${3:?}" && pwd)
seconds=${4:?}
seed=${5:-$(date +%s)}
here=$(cd "$(dirname "$0")" && pwd)
source=$here/../../../../Source/WebCore/platform/graphics/haiku
: "${OPENSSL_CFLAGS:=-I/opt/homebrew/opt/openssl@3/include}"
: "${OPENSSL_LIBS:=-L/opt/homebrew/opt/openssl@3/lib -lcrypto}"
: "${FFMPEG_EXTRA_LIBS:=-L/opt/homebrew/opt/dav1d/lib -ldav1d}"
# shellcheck disable=SC2086
${CXX:-c++} -std=c++20 -O1 -g -Wall -Wextra -fsanitize=address,undefined -I"$here/../demuxer-test" -I"$source" -I"$ffmpeg/include" $OPENSSL_CFLAGS \
	"$here/WrongKeyFuzz.cpp" "$source/MediaSourceDemuxerHaiku.cpp" "$source/EncryptionReaderHaiku.cpp" "$source/ClearKeyDecryptorHaiku.cpp" \
	"$ffmpeg/lib/libavformat.a" "$ffmpeg/lib/libavcodec.a" "$ffmpeg/lib/libswresample.a" "$ffmpeg/lib/libavutil.a" $FFMPEG_EXTRA_LIBS $OPENSSL_LIBS -o "$build/WrongKeyFuzz"
cd "$build"
status=0
"./WrongKeyFuzz" "$seconds" "$seed" "$fixtures"/*-cenc.* "$fixtures"/*-cbcs*.* "$fixtures"/*-rotation.* "$fixtures"/*-lead.* > wrong-key.log 2>&1 || status=$?
grep -E 'runtime error' wrong-key.log | sed 's/.*src\///; s/: .*runtime error/: runtime error/' | sort | uniq -c | sort -rn | head -40 || true
grep -A25 'ERROR: AddressSanitizer' wrong-key.log || true
tail -25 wrong-key.log | grep -E 'runs|PASSED' || true
echo "first seed $seed, last run: $(cat wrong-key-last-run.txt)"
exit $status
