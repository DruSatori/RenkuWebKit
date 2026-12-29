#!/bin/sh
# Copyright (c) 2026 Dru Satori @ Druware Software Designs
# SPDX-License-Identifier: MIT
#
# make-clips.sh OUTDIR: 10 s fragmented MP4 / WebM clips for video-bench and the page's benchmark mode. A moving test
# pattern with noise, at bit rates typical for streaming sites, so that the decoders have realistic work.
set -eu
out=${1:?usage: make-clips.sh OUTDIR}
mkdir -p "$out"
cd "$out"
clip() { # NAME WxH FPS KBIT CODEC
	src="testsrc2=size=$2:rate=$3,noise=alls=12:allf=t"
	case "$5" in
	h264) set -- "$1.mp4" "$src" "$4" -c:v libx264 -preset medium -profile:v high -bf 2 -g "$(($3 * 2))" -movflags +frag_keyframe+empty_moov+default_base_moof;;
	av1) set -- "$1.mp4" "$src" "$4" -c:v libsvtav1 -preset 8 -g "$(($3 * 2))" -movflags +frag_keyframe+empty_moov+default_base_moof;;
	vp9) set -- "$1.webm" "$src" "$4" -c:v libvpx-vp9 -deadline realtime -cpu-used 5 -row-mt 1 -tile-columns 2 -g "$(($3 * 2))";;
	esac
	name=$1 source=$2 rate=$3 codec=$5
	shift 3
	[ "$codec" = libsvtav1 ] || set -- "$@" -maxrate "$((rate * 3 / 2))k" -bufsize "$((rate * 2))k" # SVT-AV1 has no peak rate here.
	ffmpeg -hide_banner -loglevel error -y -f lavfi -i "$source" -t 10 -pix_fmt yuv420p "$@" -b:v "${rate}k" "$name"
}
for codec in h264 vp9; do
	clip "480p30-$codec" 854x480 30 1200 $codec
	clip "720p30-$codec" 1280x720 30 2800 $codec
	clip "1080p30-$codec" 1920x1080 30 5500 $codec
done
clip 1080p60-h264 1920x1080 60 9000 h264
clip 720p60-h264 1280x720 60 4500 h264
export SVT_LOG=1 # Errors only.
# The rates YouTube uses for AV1, or a little more.
clip 720p60-av1 1280x720 60 2500 av1
clip 1080p30-av1 1920x1080 30 2800 av1
clip 1080p60-av1 1920x1080 60 4500 av1
ls -l
