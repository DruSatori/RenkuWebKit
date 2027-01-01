#!/bin/sh
# Copyright (c) 2026 Dru Satori @ Druware Software Designs
# SPDX-License-Identifier: MIT
#
# make-fixtures.sh OUTDIR: video fixtures with known colours, for VideoTest and ../mse-append.html. Each is 3 s at
# 25 fps, whose picture is one colour a second: red, green, blue (sRGB 200/40/40, 40/160/40, 40/40/200).
set -eu
out=${1:?usage: make-fixtures.sh OUTDIR}
mkdir -p "$out"
cd "$out"
colours() { # NAME SIZE MATRIX RANGE [encoder options]
	name=$1 size=$2 matrix=$3 range=$4
	shift 4
	ffmpeg -hide_banner -loglevel error -y -f lavfi -i "color=0xC82828:size=$size:rate=25:duration=1[a];color=0x28A028:size=$size:rate=25:duration=1[b];color=0x2828C8:size=$size:rate=25:duration=1[c];[a][b][c]concat=n=3" \
		-vf "scale=out_color_matrix=$matrix:out_range=$range" -color_range "$range" -colorspace "$matrix" "$@" "$name"
}
frag="-movflags +frag_keyframe+empty_moov+default_base_moof"
h264="-c:v libx264 -g 10 -bf 2 -crf 12"
colours colours-601.mp4 320x240 smpte170m tv -pix_fmt yuv420p $h264 $frag
colours colours-709.mp4 640x360 bt709 tv -pix_fmt yuv420p $h264 $frag
colours colours-full.mp4 320x240 smpte170m pc -pix_fmt yuvj420p $h264 $frag
colours colours-444.mp4 322x242 bt709 tv -pix_fmt yuv444p $h264 $frag
colours colours-vp9.webm 320x240 smpte170m tv -pix_fmt yuv420p -c:v libvpx-vp9 -g 10 -deadline realtime -b:v 500k
colours colours-odd.webm 321x181 smpte170m tv -pix_fmt yuv420p -c:v libvpx-vp9 -g 10 -deadline realtime -b:v 500k
colours colours-10bit.webm 320x240 bt709 tv -pix_fmt yuv420p10le -c:v libvpx-vp9 -profile:v 2 -g 10 -deadline realtime -b:v 500k
colours colours-vp8.webm 320x240 smpte170m tv -pix_fmt yuv420p -c:v libvpx -g 10 -deadline realtime -b:v 500k
colours colours-av1.mp4 320x240 bt709 tv -pix_fmt yuv420p -c:v libsvtav1 -preset 10 -g 10 -crf 20 $frag
# Larger than the decoder accepts.
ffmpeg -hide_banner -loglevel error -y -f lavfi -i color=red:size=5120x2880:rate=25 -frames:v 30 -pix_fmt yuv420p -c:v libx264 -preset ultrafast $frag huge.mp4
ls -l
