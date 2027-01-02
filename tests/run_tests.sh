#!/bin/sh
# Host unit tests for the speaker power logic (src/power_ctrl.cpp), the button (src/button.cpp), the equalizer,
# leveller and limiter (src/audio/dsp.cpp), the settings (src/settings.cpp), the USB drive
# (src/usb_drive.cpp), the device names (src/device_names.cpp), the frequency bars (src/audio/spectrum.cpp) and the
# audio from the computer (src/usb_audio.cpp).
# Built and run side by side. Exit status 0 only if all pass.
# Run from WSL or Linux:  sh tests/run_tests.sh
cd "$(dirname "$0")/.." || exit 1
OUT=${TMPDIR:-/tmp}
FLAGS="-std=c++17 -O1 -fsanitize=undefined -fno-sanitize-recover=undefined -Wall -Wextra -Werror"

run_test() # name, source, another source it needs
{
    g++ $FLAGS -Isrc "src/$2" ${3:+"src/$3"} "tests/$1_test.cpp" -o "$OUT/audio_switch_$1_test" && "$OUT/audio_switch_$1_test"
}

run_test power_ctrl power_ctrl.cpp & power_ctrl=$!
run_test button button.cpp & button=$!
run_test dsp audio/dsp.cpp & dsp=$!
run_test settings settings.cpp audio/dsp.cpp & settings=$!
run_test usb_drive usb_drive.cpp & usb_drive=$!
run_test device_names device_names.cpp & device_names=$!
run_test spectrum audio/spectrum.cpp & spectrum=$!
run_test usb_audio usb_audio.cpp & usb_audio=$!

status=0
for pid in $power_ctrl $button $dsp $settings $usb_drive $device_names $spectrum $usb_audio; do
    wait "$pid" || status=1
done
exit $status
