#!/bin/sh
set -e
cd "$(dirname "$0")/../../scratch"
quickemu --vm windows-11.conf --display none
