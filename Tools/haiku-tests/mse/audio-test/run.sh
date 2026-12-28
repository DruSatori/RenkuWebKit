#!/bin/sh
# Copyright (c) 2026 Dru Satori @ Druware Software Designs
# SPDX-License-Identifier: MIT
#
# run.sh FIXTURES BUILDDIR: builds AudioTest on the host, with ASan/UBSan and with TSan, and runs it on the fixtures
# made by make-fixtures.sh. FFMPEG_CFLAGS / FFMPEG_LIBS as for ../demuxer-test/run.sh.
set -eu
fixtures=${1:?usage: run.sh FIXTURES BUILDDIR}
build=${2:?usage: run.sh FIXTURES BUILDDIR}
here=$(cd "$(dirname "$0")" && pwd)
source=$here/../../../../Source/WebCore/platform/graphics/haiku
libs="libavfilter libavformat libavcodec libavutil libswresample"
if [ -z "${FFMPEG_CFLAGS:-}" ]; then
	if command -v pkg-config >/dev/null && pkg-config --exists libavformat; then
		FFMPEG_CFLAGS=$(pkg-config --cflags $libs)
		FFMPEG_LIBS=$(pkg-config --libs $libs)
	else
		FFMPEG_CFLAGS=-I/opt/homebrew/opt/ffmpeg/include
		FFMPEG_LIBS="-L/opt/homebrew/opt/ffmpeg/lib -lavfilter -lavformat -lavcodec -lavutil -lswresample"
	fi
fi
mkdir -p "$build"
# FFmpeg is not built with TSan, which therefore does not see how its threads synchronize. Races in our code, and
# on memory that only our code and libswresample touch (the pictures), are still reported.
printf 'race:libavcodec\nrace:libavutil\nrace:libswresample\nrace:libavfilter\n' > "$build/tsan.supp"
export TSAN_OPTIONS="suppressions=$build/tsan.supp"
status=0
for sanitizer in address,undefined thread; do
	# shellcheck disable=SC2086
	${CXX:-c++} -std=c++20 -O1 -g -Wall -Wextra -Werror -Wno-missing-field-initializers -fsanitize=$sanitizer -pthread -include "$here/TestPoint.h" -I"$here/../demuxer-test" -I"$source" $FFMPEG_CFLAGS \
		"$here/AudioTest.cpp" "$source/AudioDecoderHaiku.cpp" "$source/AudioRendererHaiku.cpp" "$source/AudioTempoHaiku.cpp" $FFMPEG_LIBS -o "$build/AudioTest-$sanitizer"
	echo "##### $sanitizer"
	"$build/AudioTest-$sanitizer" "$fixtures" || status=1
done
[ $status = 0 ] && echo "ALL PASSED" || echo "SOME FAILED"
exit $status
