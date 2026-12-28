#!/bin/sh
# Copyright (c) 2026 Dru Satori @ Druware Software Designs
# SPDX-License-Identifier: MIT
#
# make-fixtures.sh OUTDIR: audio fixtures for AudioTest, each 2 s of a 440 Hz sine at half of full scale.
set -eu
out=${1:?usage: make-fixtures.sh OUTDIR}
mkdir -p "$out"
cd "$out"
sine() { # NAME RATE CHANNELS [encoder options]
	name=$1 rate=$2 channels=$3
	shift 3
	expression="0.5*sin(2*PI*440*t)"
	all=$expression
	i=1
	while [ $i -lt "$channels" ]; do all="$all|$expression"; i=$((i + 1)); done
	ffmpeg -hide_banner -loglevel error -y -f lavfi -i "aevalsrc=exprs=$all:s=$rate:d=2" "$@" "$name"
}
frag="-movflags +frag_keyframe+empty_moov+default_base_moof -frag_duration 500000"
sine aac-44100.mp4 44100 2 -c:a aac -b:a 160k $frag
sine aac-48000.mp4 48000 2 -c:a aac -b:a 160k $frag
sine aac-mono.mp4 48000 1 -c:a aac -b:a 96k $frag
sine aac-51.mp4 48000 6 -c:a aac -b:a 384k $frag
sine opus.webm 48000 2 -c:a libopus -b:a 128k
sine vorbis.webm 44100 2 -c:a vorbis -strict -2 -b:a 160k
ls -l
