#!/usr/bin/env bash
set -eu
for dir in examples/*; do
build/patchir diff --before "$dir/before.ll" --after "$dir/after.ll" --output "$dir/result.patchir" --statistics
cat "$dir/result.patchir"
done
