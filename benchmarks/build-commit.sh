#!/bin/sh
set -eu

commit=$1
mkdir -p ../bin/commits/$commit
rm -rf ../bin/commits/$commit/source ../bin/commits/$commit/build
git worktree add --detach ../bin/commits/$commit/source "$commit"
cmake -S ../bin/commits/$commit/source -B ../bin/commits/$commit/build -DCMAKE_BUILD_TYPE=Release
cmake --build ../bin/commits/$commit/build -j 2
cp ../bin/commits/$commit/build/sources/odyssey ../bin/commits/$commit/odyssey
git worktree remove --force ../bin/commits/$commit/source
echo ../bin/commits/$commit/odyssey
