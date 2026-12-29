#!/bin/bash
# Copyright (c) 2026 Dru Satori @ Druware Software Designs
# SPDX-License-Identifier: MIT
# make-adaptive.sh OUTDIR: the material of the adaptive player (mse-adaptive.html). 64 s, so that both tracks repeat without a gap:
# 1920 video frames at 30 fps and 3000 AAC frames. Along the bottom of each picture 16 blocks say in black and white which frame
# it is (bit 0 left, 11 bits), then a white and a black block, and the quality (2 bits); so a script can tell what is on screen.
set -eu
out=${1:?usage: make-adaptive.sh OUTDIR}; mkdir -p "$out"
video() { # NAME WxH KBIT GOP QUALITY SECONDS
	w=${2%x*}; h=${2#*x}; b=$((w / 16)); f=
	for i in 0 1 2 3 4 5 6 7 8 9 10; do f="$f,drawbox=x=$((i * b)):y=$((h - h / 10)):w=$b:h=$((h / 10)):color=white:t=fill:enable='mod(floor(n/$((1 << i))),2)'"; done
	f="$f,drawbox=x=$((11 * b)):y=$((h - h / 10)):w=$b:h=$((h / 10)):color=white:t=fill"
	[ $(($5 & 1)) = 0 ] || f="$f,drawbox=x=$((13 * b)):y=$((h - h / 10)):w=$b:h=$((h / 10)):color=white:t=fill"
	[ $(($5 & 2)) = 0 ] || f="$f,drawbox=x=$((14 * b)):y=$((h - h / 10)):w=$b:h=$((h / 10)):color=white:t=fill"
	ffmpeg -hide_banner -loglevel error -y -f lavfi -i "testsrc2=size=$2:rate=30,noise=alls=10:allf=t,drawbox=x=0:y=$((h - h / 10)):w=$w:h=$((h / 10)):color=black:t=fill$f" -t "$6" -pix_fmt yuv420p \
		-c:v libx264 -preset medium -profile:v high -bf 2 -g "$4" -keyint_min "$4" -sc_threshold 0 -b:v "${3}k" -maxrate "$(($3 * 3 / 2))k" -bufsize "$(($3 * 2))k" -movflags +frag_keyframe+empty_moov+default_base_moof "$out/$1.mp4"
}
video low 640x360 500 60 0 64
video high 1280x720 2500 60 1 64
video full 1920x1080 5000 60 2 64
# Groups of 5 s, only for measuring a switch.
video low-5s 640x360 500 150 0 60
video high-5s 1280x720 2500 150 1 60
video full-5s 1920x1080 5000 150 2 60
# Pieces of 200 ms, for data that trickles in.
ffmpeg -hide_banner -loglevel error -y -i "$out/low.mp4" -c copy -movflags +empty_moov+default_base_moof -frag_duration 190000 "$out/low-pieces.mp4"
ffmpeg -hide_banner -loglevel error -y -f lavfi -i "aevalsrc='0.2*sin(2*PI*(220+110*mod(floor(t),4))*t)|0.2*sin(2*PI*330*t)':s=48000" -t 64 -c:a aac -b:a 128k -movflags +empty_moov+default_base_moof -frag_duration 1990000 "$out/audio.mp4"
ffmpeg -hide_banner -loglevel error -y -i "$out/audio.mp4" -c copy -movflags +empty_moov+default_base_moof -frag_duration 190000 "$out/audio-pieces.mp4"
ls -l "$out"
