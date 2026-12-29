#!/bin/sh
# Copyright (c) 2026 Dru Satori @ Druware Software Designs
# SPDX-License-Identifier: MIT
#
# make-files.sh OUTDIR: 8 s files, noise with a box of one colour (32, 160, 64) in the middle and noise to hear, in the
# containers and codecs the progressive player may claim, for media-capabilities.html?mode=files. The page has the list of their
# types. All but small.mp3 are larger than 32 kB: the Media Kit does not open smaller ones over HTTP.
set -eu
out=${1:?usage: make-files.sh OUTDIR}
mkdir -p "$out"; cd "$out"
export SVT_LOG=1 # Errors only.
make() { # NAME OPTIONS...
	name=$1; shift
	ffmpeg -hide_banner -loglevel error -y -f lavfi -i "testsrc2=size=320x240:rate=25,noise=alls=20:allf=t,format=rgb24,drawbox=x=100:y=60:w=120:h=120:color=0x20a040:t=fill,scale=out_color_matrix=bt709:out_range=tv" -f lavfi -i "anoisesrc=sample_rate=48000:amplitude=0.1" -t ${seconds:-8} -colorspace bt709 -color_primaries bt709 -color_trc bt709 "$@" "$name" || { echo "cannot make $name"; rm -f "$name"; }
}
v="-map 0:v" a="-map 1:a"
mp4="-movflags +faststart"
make h264.mp4 $v $a -c:v libx264 -pix_fmt yuv420p -c:a aac $mp4
make h264-10.mp4 $v -c:v libx264 -pix_fmt yuv420p10le $mp4
make h264-444.mp4 $v -c:v libx264 -pix_fmt yuv444p $mp4
make h264.mov $v $a -c:v libx264 -pix_fmt yuv420p -c:a aac
make hevc.mp4 $v -c:v libx265 -tag:v hvc1 -pix_fmt yuv420p -x265-params log-level=error $mp4
make hevc-10.mp4 $v -c:v libx265 -tag:v hvc1 -pix_fmt yuv420p10le -x265-params log-level=error $mp4
make hevc-12.mp4 $v -c:v libx265 -tag:v hvc1 -pix_fmt yuv420p12le -x265-params log-level=error $mp4
make av1.mp4 $v -c:v libsvtav1 -pix_fmt yuv420p $mp4
make av1-10.mp4 $v -c:v libsvtav1 -pix_fmt yuv420p10le $mp4
make vp9.mp4 $v -c:v libvpx-vp9 -pix_fmt yuv420p $mp4
make vp8.webm $v -c:v libvpx -pix_fmt yuv420p
make vp9.webm $v $a -c:v libvpx-vp9 -pix_fmt yuv420p -c:a libopus
make vp9-10.webm $v -c:v libvpx-vp9 -profile:v 2 -pix_fmt yuv420p10le
make av1.webm $v -c:v libsvtav1 -pix_fmt yuv420p
make aac.mp4 $a -c:a aac $mp4
make mp3.mp4 $a -c:a libmp3lame $mp4
make opus.mp4 $a -c:a libopus $mp4
make flac.mp4 $a -c:a flac -strict -2 $mp4
make opus.webm $a -c:a libopus
make vorbis.webm $a -c:a vorbis -strict -2 -ac 2
make vorbis.ogg $a -c:a vorbis -strict -2 -ac 2
make opus.ogg $a -c:a libopus
make flac.ogg $a -c:a flac
make mp3.mp3 $a -c:a libmp3lame
(seconds=1; make small.mp3 $a -c:a libmp3lame -b:a 64k)
make flac.flac $a -c:a flac
make wav.wav $a -c:a pcm_s16le
ls -l
