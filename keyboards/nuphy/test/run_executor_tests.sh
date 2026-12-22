#!/bin/sh
# Shared executor-level host tests for nuphy_seq.c.
#
# nuphy_seq.c includes board/QMK headers that cannot compile on the host
# (user_kb.h pulls in usb_main.h and the full QMK stack). This script stages
# fresh copies of the sources next to minimal stub headers (stubs/) in a
# temporary directory, so the quoted includes resolve to the stubs, and links
# them with the test doubles and scenarios. Sources are copied at run time:
# no drift between the tested code and the firmware code.
#
# Usage: sh run_executor_tests.sh   (from this directory, or anywhere)
set -e
cd "$(dirname "$0")"

BUILD=$(mktemp -d)
trap 'rm -rf "$BUILD"' EXIT

cp ../nuphy_seq.c ../nuphy_seq.h ../nuphy_seq_grammar.c ../nuphy_seq_grammar.h "$BUILD/"
cp stubs/*.h "$BUILD/"

# shellcheck disable=SC2046
cc -std=c11 -Wall -Wextra -Werror -I"$BUILD" \
    "$BUILD/nuphy_seq.c" "$BUILD/nuphy_seq_grammar.c" \
    executor_doubles.c test_nuphy_seq_executor.c \
    -o "$BUILD/executor_test"

"$BUILD/executor_test"
