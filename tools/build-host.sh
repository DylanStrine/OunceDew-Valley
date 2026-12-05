#!/bin/sh
# SPDX-License-Identifier: MIT
# Runs inside the ounce-devkit Docker image (see the Makefile). Installs the STS2 libounce
# fork into the container, as the STS2 build does before every link, then builds the NRO.
set -eu
# work/sts2 is mounted at /work and this project at /proj (see the Makefile).
sh /work/engine/build-libounce.sh
. /opt/devkitpro/switch2vars.sh
# Recompile main.cpp every time so the build stamp in native.log line 1 is current.
touch /proj/host/source/main.cpp
make -C /proj/host STS2=/work APP="${APP:-hello}" -j"${JOBS:-8}"
