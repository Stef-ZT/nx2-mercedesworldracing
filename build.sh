#!/bin/sh
# Builds output/mwr.nro from exe/mbwr_pc.exe. Needs Docker. Linux, macOS, or Windows with WSL.
set -eu
cd "$(dirname "$0")"
docker build -t nx2-mwr-builder .
docker run --rm --user "$(id -u):$(id -g)" -v "$PWD:/work" nx2-mwr-builder sh /work/tools/build_nro.sh
