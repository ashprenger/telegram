#!/bin/sh
# Copyright (c) 2026 Alexander Shprenger <alexander@shprenger.com>
# SPDX-License-Identifier: MIT

# Downloads JSONTestSuite (https://github.com/nst/JSONTestSuite) and runs the parser over its corpus.
#   tests/run_json_test_suite.sh [path of the program json_test]
set -e
here=$(cd "$(dirname "$0")" && pwd)
program=${1:-"$here/../build/json_test"}
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
git clone --quiet --depth 1 https://github.com/nst/JSONTestSuite.git "$work/suite"
"$program" "$work/suite/test_parsing"
