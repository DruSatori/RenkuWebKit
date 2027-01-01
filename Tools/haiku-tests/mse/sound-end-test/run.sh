#!/bin/bash
# Copyright (c) 2027 Dru Satori @ Druware Software Designs
# SPDX-License-Identifier: MIT
# run.sh [ROUNDS]: builds SoundEndTest with the address checker and with the thread checker and runs both. On a Mac or Linux. SOURCE: another SoundPlayerHaiku.cpp.
cd "$(dirname "$0")" || exit 2; G=../../../../Source/WebCore/platform/graphics/haiku; O=$(mktemp -d); trap 'rm -rf "$O"' EXIT; result=0
for check in address,undefined thread; do
	${CXX:-clang++} -std=c++23 -O1 -g -fsanitize=$check -Istand-ins -I$G "${SOURCE:-$G/SoundPlayerHaiku.cpp}" SoundEndTest.cpp -o "$O/test" -pthread || exit 2
	echo "== $check"; ASAN_OPTIONS=exitcode=77 TSAN_OPTIONS=exitcode=66:halt_on_error=1 "$O/test" "${1:-100}" > "$O/log" 2>&1 || result=1
	cat "$O/log"
	# The process can be gone before a checker has ended it, so that the test does not notice.
	grep -qE "(ERROR|WARNING): (Address|Thread)Sanitizer|runtime error:" "$O/log" && { echo "FAIL: reports of the checker"; result=1; }
done
exit $result
