#!/usr/bin/env bash
set -eu

project_dir="$(cd "$(dirname "$0")/.." && pwd)"
cmake -S "$project_dir" -B "$project_dir/build" -DBUILD_TESTING=ON
cmake --build "$project_dir/build" -j 4
ctest --test-dir "$project_dir/build" --output-on-failure
