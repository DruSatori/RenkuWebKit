#!/bin/sh
# Copyright (c) 2027 Dru Satori @ Druware Software Designs
# SPDX-License-Identifier: MIT
#
# run-key-wait.sh FIXTURES BUILDDIR: builds KeyWaitTest on the build host, with ASan/UBSan and with TSan, and runs it on the files of
# make-fixtures.sh. FFMPEG_CFLAGS / FFMPEG_LIBS and OPENSSL_CFLAGS / OPENSSL_LIBS as for run.sh.
set -eu
fixtures=${1:?usage: run-key-wait.sh FIXTURES BUILDDIR}
build=${2:?usage: run-key-wait.sh FIXTURES BUILDDIR}
here=$(cd "$(dirname "$0")" && pwd)
source=$here/../../../../Source/WebCore/platform/graphics/haiku
: "${FFMPEG_CFLAGS:=-I/opt/homebrew/opt/ffmpeg/include}"
: "${FFMPEG_LIBS:=-L/opt/homebrew/opt/ffmpeg/lib -lavfilter -lavformat -lavcodec -lavutil -lswresample}"
: "${OPENSSL_CFLAGS:=-I/opt/homebrew/opt/openssl@3/include}"
: "${OPENSSL_LIBS:=-L/opt/homebrew/opt/openssl@3/lib -lcrypto}"
mkdir -p "$build"
# As for ../video-test: FFmpeg, dav1d and OpenSSL are not built with TSan.
printf 'race:libavcodec\nrace:libavutil\nrace:libdav1d\nrace:libswresample\nrace:libavfilter\nrace:libcrypto\n' > "$build/tsan.supp"
export TSAN_OPTIONS="suppressions=$build/tsan.supp"
status=0
for sanitizer in address,undefined thread; do
	# shellcheck disable=SC2086
	${CXX:-c++} -std=c++20 -O1 -g -Wall -Wextra -Werror -fsanitize=$sanitizer -pthread -include "$here/../audio-test/TestPoint.h" -I"$here/../demuxer-test" -I"$source" $FFMPEG_CFLAGS $OPENSSL_CFLAGS \
		"$here/KeyWaitTest.cpp" "$source/AudioDecoderHaiku.cpp" "$source/AudioRendererHaiku.cpp" "$source/AudioTempoHaiku.cpp" "$source/ClearKeyDecryptorHaiku.cpp" "$source/EncryptionReaderHaiku.cpp" \
		"$source/MediaSourceDemuxerHaiku.cpp" "$source/VideoDecoderHaiku.cpp" $FFMPEG_LIBS $OPENSSL_LIBS -o "$build/KeyWaitTest-$sanitizer"
	echo "##### $sanitizer"
	"$build/KeyWaitTest-$sanitizer" "$fixtures" || status=1
done
[ $status = 0 ] && echo "ALL PASSED" || echo "SOME FAILED"
exit $status
