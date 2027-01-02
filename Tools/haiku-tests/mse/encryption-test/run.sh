#!/bin/sh
# Copyright (c) 2027 Dru Satori @ Druware Software Designs
# SPDX-License-Identifier: MIT
#
# run.sh FIXTURES BUILDDIR [W3C_CONTENT]: builds EncryptionTest on the build host and runs it on the files of make-fixtures.sh and
# what variants.py makes of them (needs python3 and the openssl command). W3C_CONTENT: the folder encrypted-media/content of
# web-platform-tests, for its files too. FFMPEG_CFLAGS / FFMPEG_LIBS and OPENSSL_CFLAGS / OPENSSL_LIBS override the locations
# (default: Homebrew's). SANITIZERS=address,undefined leaves out ThreadSanitizer, for an FFmpeg that is built with the other two.
# FUZZ_SECONDS: see EncryptionTest.cpp. Exit status 0 when every case passes.
set -eu
fixtures=$(cd "${1:?usage: run.sh FIXTURES BUILDDIR [W3C_CONTENT]}" && pwd)
build=${2:?usage: run.sh FIXTURES BUILDDIR [W3C_CONTENT]}
w3c=${3:-}
here=$(cd "$(dirname "$0")" && pwd)
source=$here/../../../../Source/WebCore/platform/graphics/haiku
: "${FFMPEG_CFLAGS:=-I/opt/homebrew/opt/ffmpeg/include}"
: "${FFMPEG_LIBS:=-L/opt/homebrew/opt/ffmpeg/lib -lavformat -lavcodec -lavutil}"
: "${OPENSSL_CFLAGS:=-I/opt/homebrew/opt/openssl@3/include}"
: "${OPENSSL_LIBS:=-L/opt/homebrew/opt/openssl@3/lib -lcrypto}"
mkdir -p "$build"
: "${SANITIZERS:=address,undefined thread}"
for sanitizer in $SANITIZERS; do
	# shellcheck disable=SC2086
	${CXX:-c++} -std=c++20 -O1 -g -Wall -Wextra -Werror -fsanitize=$sanitizer -pthread -I"$here/../demuxer-test" -I"$source" $FFMPEG_CFLAGS $OPENSSL_CFLAGS \
		"$here/EncryptionTest.cpp" "$source/MediaSourceDemuxerHaiku.cpp" "$source/EncryptionReaderHaiku.cpp" "$source/ClearKeyDecryptorHaiku.cpp" \
		$FFMPEG_LIBS $OPENSSL_LIBS -o "$build/EncryptionTest-$sanitizer"
done
t=$build/EncryptionTest-address,undefined
status=0
run() {
	echo "== $*"
	"$t" "$@" || status=1
}
f=$fixtures
# 4 s: 100 pictures, 189 AAC frames, 201 Opus frames. Init data: the moov's or one key ID, and one for each new key.
run units
run same "$f/avc-clear.mp4" "$f/avc-cenc.mp4" --encrypted 100 --keys 1 --init-data 1
run same "$f/avc-clear.mp4" "$f/avc-lead.mp4" --encrypted 50 --clear 50 --keys 1 --init-data 1
run same "$f/avc-clear.mp4" "$f/avc-cbcs.mp4" --encrypted 100 --keys 1
run same "$f/avc-clear.mp4" "$f/avc-cbcs-5-5.mp4" --encrypted 100 --keys 1
run same "$f/avc-clear.mp4" "$f/avc-cbcs-10-0.mp4" --encrypted 100 --keys 1
run same "$f/avc-clear.mp4" "$f/avc-rotation.mp4" --encrypted 100 --keys 3 --init-data 4
run same "$f/avc-clear.mp4" "$f/avc-cenc-rotation.mp4" --encrypted 100 --keys 3 --init-data 4
run same "$f/av1-clear.mp4" "$f/av1-cenc.mp4" --encrypted 100
run same "$f/av1-clear.mp4" "$f/av1-cbcs.mp4" --encrypted 100
run same "$f/av1-clear.mp4" "$f/av1-rotation.mp4" --encrypted 100 --keys 4
run same "$f/av1-clear.mp4" "$f/av1-lead.mp4" --encrypted 50
run same "$f/aac-clear.mp4" "$f/aac-cenc.mp4" --encrypted 189
run same "$f/aac-clear.mp4" "$f/aac-cbcs.mp4" --encrypted 189
run same "$f/aac-clear.mp4" "$f/aac-rotation.mp4" --encrypted 189 --keys 5 --init-data 5
run same "$f/aac-clear.mp4" "$f/aac-lead.mp4" --encrypted 95
for name in vp9 vp8 opus; do
	run same "$f/$name-clear.webm" "$f/$name-cenc.webm" --clear 0 --keys 1 --init-data 1
	run same "$f/$name-clear.webm" "$f/$name-lead.webm" --keys 1 --init-data 1
done
run rejects "$f/avc-cens.mp4" "$f/avc-cbc1.mp4"

rm -rf "$build/variants"
python3 "$here/variants.py" "$f" "$build/variants"
for file in "$build"/variants/good-*; do
	clear=${file##*/good-}
	options=
	case $file in *mixed*) options="--encrypted 64 --clear 36 --keys 2" ;; *plain*) options="--encrypted 0 --init-data 0" ;; *pssh-*) options="--encrypted 100 --init-data 1" ;; *pssh*) options="--init-data 9" ;; esac
	# shellcheck disable=SC2086
	run same "$f/${clear%%-*}-clear.mp4" "$file" $options
done
run rejects "$build"/variants/bad-*
run nested "$build"/variants/nested-*
if [ -n "$w3c" ]; then
	v=$w3c/video_512x288_h264-360k
	run same "${v}_clear_dashinit.mp4" "${v}_enc_dashinit.mp4" --encrypted 122 --keys 1
	run decodes "${v}_clear_enc_dashinit.mp4" 0
	run decodes "${v}_enc_clear_dashinit.mp4" 0
	run decodes "${v}_multikey_dashinit.mp4" 0
	# Frame 28 is damaged in the file: the openssl command decrypts it to the same bytes.
	run decodes "${v}_enc_2keys_2sess.mp4" 1
	run decodes "$w3c/audio_aac-lc_128k_enc_dashinit.mp4" 0
fi
run threads
run fuzz "$f"/*-clear.* "$f"/*-cenc.* "$f"/*-cbcs.* "$f"/*-rotation.* "$f"/*-lead.* "$build"/variants/good-*
case $SANITIZERS in *thread*)
	t=$build/EncryptionTest-thread
	run threads ;;
esac
[ $status = 0 ] && echo "ALL PASSED" || echo "SOME FAILED"
exit $status
