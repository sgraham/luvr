#!/bin/sh
# Renders each fig/*.dot to an .svg next to it. The .svg files are checked in
# so that the lessons can be read without graphviz.
set -e
cd "$(dirname "$0")/fig"
for f in *.dot; do
    dot -Tsvg "$f" -o "${f%.dot}.svg"
done
