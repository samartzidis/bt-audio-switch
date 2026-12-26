#!/bin/sh
# Host unit tests for the speaker power logic (src/power_ctrl.cpp) and the button (src/button.cpp).
# Run from WSL or Linux:  sh tests/run_tests.sh
set -e
cd "$(dirname "$0")/.."
OUT=${TMPDIR:-/tmp}
FLAGS="-std=c++17 -Wall -Wextra -Werror"
g++ $FLAGS -Isrc src/power_ctrl.cpp tests/power_ctrl_test.cpp -o "$OUT/audio_switch_power_ctrl_test"
g++ $FLAGS -Isrc src/button.cpp tests/button_test.cpp -o "$OUT/audio_switch_button_test"
"$OUT/audio_switch_power_ctrl_test"
"$OUT/audio_switch_button_test"
