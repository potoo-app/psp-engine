#!/bin/bash
# Checks out PPSSPP at the release's tag $1, with what it needs, without its history.
set -euo pipefail
git submodule update --init --depth 1 ppsspp
git -C ppsspp fetch --depth 1 origin "refs/tags/$1:refs/tags/$1"
git -C ppsspp checkout --quiet "refs/tags/$1"
git -C ppsspp submodule update --init --recursive --depth 1 --jobs 8
