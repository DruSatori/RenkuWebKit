#!/bin/sh
# Copyright (c) 2026 Dru Satori @ Druware Software Designs
# SPDX-License-Identifier: MIT
#
# make-fixtures.sh OUTDIR: generates the MSE byte stream fixtures used by run.sh and by the manual test page
# (../mse-append.html) with a local ffmpeg (needs libx264, libvpx, libopus; libsvtav1 for the AV1 one).
# All are 2 s of test pattern and a sine tone. "keyint 12, 2 B-frames" makes PTS != DTS in the H.264 ones.
set -eu
out=${1:?usage: make-fixtures.sh OUTDIR}
mkdir -p "$out"
cd "$out"
ff="ffmpeg -hide_banner -loglevel error -y"
video="-f lavfi -i testsrc2=size=320x240:rate=25"
audio="-f lavfi -i sine=frequency=440:sample_rate=48000"
frag="-movflags +frag_keyframe+empty_moov+default_base_moof"

# Fragmented MP4: audio + video, video only, audio only.
$ff $video $audio -t 2 -c:v libx264 -g 12 -bf 2 -c:a aac $frag avc-aac.mp4
$ff $video -t 2 -c:v libx264 -g 12 -bf 2 $frag avc.mp4
$ff $audio -t 2 -c:a aac $frag aac.mp4
# DASH-style separate init + media segments (with "styp"/"sidx" boxes), one track each, as MSE players append them.
mkdir -p dash-mp4
$ff $video $audio -t 2 -c:v libx264 -g 12 -bf 2 -c:a aac -f dash -seg_duration 0.5 -use_template 1 -use_timeline 0 \
	-init_seg_name 'init-$RepresentationID$.m4s' -media_seg_name 'seg-$RepresentationID$-$Number%03d$.m4s' dash-mp4/manifest.mpd
# WebM: VP9 + Opus, VP8 + Vorbis (ffmpeg's native, experimental Vorbis encoder), and a live-style one (no Cues,
# unknown Segment size).
$ff $video $audio -t 2 -c:v libvpx-vp9 -g 12 -deadline realtime -c:a libopus vp9-opus.webm
$ff $video $audio -t 2 -c:v libvpx -g 12 -deadline realtime -c:a vorbis -strict experimental -ac 2 vp8-vorbis.webm
$ff $video $audio -t 2 -c:v libvpx-vp9 -g 12 -deadline realtime -c:a libopus -live 1 -f webm vp9-opus-live.webm
mkdir -p dash-webm
$ff $video $audio -t 2 -c:v libvpx-vp9 -g 12 -deadline realtime -c:a libopus -f dash -dash_segment_type webm \
	-seg_duration 0.5 -use_template 1 -use_timeline 0 \
	-init_seg_name 'init-$RepresentationID$.webm' -media_seg_name 'seg-$RepresentationID$-$Number%03d$.webm' dash-webm/manifest.mpd
# AV1 in fragmented MP4, if this ffmpeg has an AV1 encoder.
if ffmpeg -hide_banner -encoders 2>/dev/null | grep -q libsvtav1; then
	$ff $video -t 2 -c:v libsvtav1 -g 12 -preset 12 $frag av1.mp4
fi
ls -l . dash-mp4 dash-webm
