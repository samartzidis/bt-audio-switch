#!/bin/sh
# Host unit tests for the speaker power logic (src/power_ctrl.cpp), the button (src/button.cpp), the equalizer,
# leveller and limiter (src/audio/dsp.cpp), the settings (src/settings.cpp), the USB drive
# (src/usb_drive.cpp) and the device names (src/device_names.cpp).
# Built and run side by side. Exit status 0 only if all pass.
# Run from WSL or Linux:  sh tests/run_tests.sh
cd "$(dirname "$0")/.." || exit 1
OUT=${TMPDIR:-/tmp}
FLAGS="-std=c++17 -O1 -fsanitize=undefined -fno-sanitize-recover=undefined -Wall -Wextra -Werror"

run_test() # name, source
{
    g++ $FLAGS -Isrc "src/$2" "tests/$1_test.cpp" -o "$OUT/audio_switch_$1_test" && "$OUT/audio_switch_$1_test"
}

run_test power_ctrl power_ctrl.cpp & power_ctrl=$!
run_test button button.cpp & button=$!
run_test dsp audio/dsp.cpp & dsp=$!
run_test settings settings.cpp & settings=$!
run_test usb_drive usb_drive.cpp & usb_drive=$!
run_test device_names device_names.cpp & device_names=$!

status=0
for pid in $power_ctrl $button $dsp $settings $usb_drive $device_names; do
    wait "$pid" || status=1
done
exit $status
