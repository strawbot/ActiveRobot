#!/bin/bash
cd "$(dirname "$0")"
for i in $(seq 1 10); do echo "via-app $i: $(python3 bus3.py 2>&1 | tr '\n' ' ')"; done
for i in 1 2 3; do echo "factory $i: $(python3 bus3.py --factory 2>&1 | tr '\n' ' ')"; done
echo DONE
