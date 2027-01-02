#!/bin/sh
# Copyright (c) 2026 Dru Satori @ Druware Software Designs
# SPDX-License-Identifier: MIT
#
# run.sh FIXTURES BUILDDIR: builds DemuxerTest on the build host against the host's FFmpeg and runs it on the
# fixtures made by make-fixtures.sh, plus fragment layouts and malformed files derived from them by mp4boxes.py
# (needs python3). FFMPEG_CFLAGS / FFMPEG_LIBS override the FFmpeg location (default: pkg-config,
# else Homebrew's ffmpeg). Exit status 0 when every case passes.
set -eu
fixtures=${1:?usage: run.sh FIXTURES BUILDDIR}
build=${2:?usage: run.sh FIXTURES BUILDDIR}
here=$(cd "$(dirname "$0")" && pwd)
source=$here/../../../../Source/WebCore/platform/graphics/haiku
if [ -z "${FFMPEG_CFLAGS:-}" ]; then
	if command -v pkg-config >/dev/null && pkg-config --exists libavformat; then
		FFMPEG_CFLAGS=$(pkg-config --cflags libavformat libavcodec libavutil)
		FFMPEG_LIBS=$(pkg-config --libs libavformat libavcodec libavutil)
	else
		FFMPEG_CFLAGS=-I/opt/homebrew/opt/ffmpeg/include
		FFMPEG_LIBS="-L/opt/homebrew/opt/ffmpeg/lib -lavformat -lavcodec -lavutil"
	fi
fi
mkdir -p "$build"
# shellcheck disable=SC2086
${CXX:-c++} -std=c++20 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -I"$here" -I"$source" $FFMPEG_CFLAGS \
	"$here/DemuxerTest.cpp" "$source/MediaSourceDemuxerHaiku.cpp" "$source/EncryptionReaderHaiku.cpp" $FFMPEG_LIBS -o "$build/DemuxerTest"

for sanitizer in address,undefined thread; do
	${CXX:-c++} -std=c++20 -O1 -g -Wall -Wextra -Werror -fsanitize=$sanitizer -I"$here" -I"$source" $FFMPEG_CFLAGS \
		"$here/ParserStateTest.cpp" "$source/MediaSourceDemuxerHaiku.cpp" "$source/EncryptionReaderHaiku.cpp" $FFMPEG_LIBS -o "$build/ParserStateTest-$sanitizer"
done

t=$build/DemuxerTest
f=$fixtures
status=0
run() {
	echo "== $*"
	"$t" "$@" || status=1
}
# mp4 [options] -- FILE...: with the frame durations and sizes read from the files' own boxes
mp4() {
	options=
	while [ "$1" != -- ]; do options="$options $1"; shift; done
	shift
	python3 "$here/mp4boxes.py" samples "$@" > "$build/samples.txt" || status=1
	# shellcheck disable=SC2086
	run mp4 --samples "$build/samples.txt" $options "$@"
}
# 2 s at 25 fps = 50 video frames, a sync frame every 12 (GOP); AAC: 1024-sample frames at 48 kHz.
mp4 --expect 1:50:5 --reordered 1 -- "$f/avc-aac.mp4"
mp4 --expect 1:50:5 --reordered 1 -- "$f/avc.mp4"
mp4 -- "$f/aac.mp4"
mp4 --expect 1:50:5 --reordered 1 -- "$f/dash-mp4/init-0.m4s" "$f"/dash-mp4/seg-0-*.m4s
mp4 -- "$f/dash-mp4/init-1.m4s" "$f"/dash-mp4/seg-1-*.m4s
[ -f "$f/av1.mp4" ] && mp4 --expect 1:50:5 -- "$f/av1.mp4"
run webm --expect 1:50:5 "$f/vp9-opus.webm"
run webm --expect 1:50:5 "$f/vp8-vorbis.webm"
run webm --expect 1:50:5 "$f/vp9-opus-live.webm"
run webm --expect 1:50:5 --unknown-sizes "$f/vp9-opus.webm"
run webm --expect 1:50:5 "$f/dash-webm/init-0.webm" "$f"/dash-webm/seg-0-*.webm
# The DASH muxer keeps the stream's number: the audio-only WebM has TrackNumber 2.
run webm --expect 2:100:100 "$f/dash-webm/init-1.webm" "$f"/dash-webm/seg-1-*.webm
run webm --expect 2:100:100 --unknown-sizes "$f/dash-webm/init-1.webm" "$f"/dash-webm/seg-1-*.webm
# Fragment layouts (varying durations, tfhd and trex defaults, several truns, trafs and tracks), malformed boxes.
rm -rf "$build/variants"
python3 "$here/mp4boxes.py" variants "$f/avc-aac.mp4" "$build/variants"
for file in "$build"/variants/good-*.mp4; do mp4 -- "$file"; done
for file in "$build"/variants/bad-*.mp4; do run mp4 --expect-error "$file"; done
# State between appends: memory limit, tiny appends, discarding an append, track changes, two parsers at once.
for case in limits bounds appends discard tracks fuzz threads; do
	t=$build/ParserStateTest-address,undefined
	run $case "$f" "$build/variants/big-unit.mp4"
done
t=$build/ParserStateTest-thread
run threads "$f" "$build/variants/big-unit.mp4"
[ $status = 0 ] && echo "ALL PASSED" || echo "SOME FAILED"
exit $status
