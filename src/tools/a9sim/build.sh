#!/bin/bash
# Build a9sim (host). Usage: src/tools/a9sim/build.sh
cd "$(dirname "$0")"
clang -O2 -g -Wall -Wextra -Wno-unused-parameter -o a9sim a9sim.c cpu.c
