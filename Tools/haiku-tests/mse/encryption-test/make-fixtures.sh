#!/bin/sh
# Copyright (c) 2027 Dru Satori @ Druware Software Designs
# SPDX-License-Identifier: MIT
#
# make-fixtures.sh PACKAGER OUTDIR: clear files and the same ones encrypted, for EncryptionTest and the EME test page. 4 s of
# ffmpeg's test pattern and a sine tone each. PACKAGER is Shaka Packager (github.com/shaka-project/shaka-packager, BSD licence),
# used as a tool only; made with v3.9.3. Needs ffmpeg with libx264, libvpx, libopus and libsvtav1. LONG=1: also a film of 4 minutes.
#
# NAME-clear and NAME-KIND have the same frames. All use the first key below, except: "rotation" (a new key every second, which
# the packager derives by rotating key ID and key by a byte each) and "lead" (the first 2 s are clear).
set -eu
packager=${1:?usage: make-fixtures.sh PACKAGER OUTDIR}
out=${2:?usage: make-fixtures.sh PACKAGER OUTDIR}
mkdir -p "$out/source"
cd "$out"
ff="ffmpeg -hide_banner -loglevel error -y"
video="-f lavfi -i testsrc2=size=320x240:rate=25 -t 4"
audio="-f lavfi -i sine=frequency=440:sample_rate=48000 -t 4"
frag="-movflags +frag_keyframe+empty_moov+default_base_moof"
$ff $video -c:v libx264 -g 25 -bf 2 -pix_fmt yuv420p $frag source/avc.mp4
$ff $audio -c:a aac $frag source/aac.mp4
$ff $video -c:v libsvtav1 -g 25 -preset 10 -pix_fmt yuv420p $frag source/av1.mp4
$ff $video -c:v libvpx-vp9 -g 25 -deadline realtime -pix_fmt yuv420p source/vp9.webm
$ff $video -c:v libvpx -g 25 -deadline realtime -pix_fmt yuv420p source/vp8.webm
$ff $audio -c:a libopus source/opus.webm

key="--enable_raw_key_encryption --keys label=:key_id=00112233445566778899aabbccddeeff:key=0123456789abcdeffedcba9876543210 --iv 1122334455667788 --protection_systems Common"
pack() { # SOURCE OUTPUT [options]
	case $1 in aac*|opus*) stream=audio ;; *) stream=video ;; esac
	in=$1 output=$2
	shift 2
	"$packager" "in=source/$in,stream=$stream,output=$output" --segment_duration 1 --fragment_duration 1 --quiet "$@"
}
for name in avc.mp4 aac.mp4 av1.mp4 vp9.webm vp8.webm opus.webm; do
	base=${name%.*} type=${name##*.}
	pack "$name" "$base-clear.$type"
	pack "$name" "$base-cenc.$type" $key --protection_scheme cenc --clear_lead 0
	pack "$name" "$base-lead.$type" $key --protection_scheme cenc --clear_lead 2
done
for name in avc aac av1; do
	pack $name.mp4 $name-cbcs.mp4 $key --protection_scheme cbcs --clear_lead 0
	pack $name.mp4 $name-rotation.mp4 $key --protection_scheme cbcs --clear_lead 0 --crypto_period_duration 1
done
pack avc.mp4 avc-cenc-rotation.mp4 $key --protection_scheme cenc --clear_lead 0 --crypto_period_duration 1
pack avc.mp4 avc-cbcs-5-5.mp4 $key --protection_scheme cbcs --clear_lead 0 --crypt_byte_block 5 --skip_byte_block 5
pack avc.mp4 avc-cbcs-10-0.mp4 $key --protection_scheme cbcs --clear_lead 0 --crypt_byte_block 10 --skip_byte_block 0
# Schemes that EME does not have.
pack avc.mp4 avc-cens.mp4 $key --protection_scheme cens --clear_lead 0
pack avc.mp4 avc-cbc1.mp4 $key --protection_scheme cbc1 --clear_lead 0
# A long film, 720p, 4 minutes: with a new key in the middle, and clear. Only if it is asked for.
if [ -n "${LONG:-}" ]; then
	$ff -f lavfi -i testsrc2=size=1280x720:rate=30 -t 240 -c:v libx264 -preset fast -b:v 1500k -g 60 -keyint_min 60 -sc_threshold 0 -bf 2 -pix_fmt yuv420p $frag source/long.mp4
	$ff -f lavfi -i sine=frequency=440:sample_rate=48000 -t 240 -c:a aac $frag source/aac-long.mp4
	for kind in clear cenc; do
		options=
		[ $kind = clear ] || options="$key --protection_scheme cenc --clear_lead 0 --crypto_period_duration 120"
		"$packager" in=source/long.mp4,stream=video,output=long-$kind.mp4 in=source/aac-long.mp4,stream=audio,output=long-sound-$kind.mp4 --segment_duration 2 --fragment_duration 2 --quiet $options
	done
fi
ls -l
