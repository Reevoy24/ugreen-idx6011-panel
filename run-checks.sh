#!/bin/bash
# Dev helper: rebuild daemon + mock renderer, run the stats sanity check.
set -e
cd "$(dirname "$0")"

echo "=== daemon build ==="
log=$(mktemp)
make -j8 >"$log" 2>&1 || { tail -30 "$log"; rm -f "$log"; echo "BUILD FAILED"; exit 1; }
grep -E "warning|Built" "$log" | grep -v "lvgl/" || true
rm -f "$log"

echo "=== stats check (host) ==="
gcc -Iinclude $(pkg-config --cflags libdrm) \
    test/stats_check.c src/net_stats.c src/disk_stats.c src/pve_stats.c src/gpu_stats.c \
    -o /tmp/stats-check
/tmp/stats-check

echo "=== snmp parser (ASan/UBSan) ==="
gcc -Iinclude -g -fsanitize=address,undefined -fno-sanitize-recover=all \
    test/snmp_check.c src/snmp.c -o /tmp/snmp-check
/tmp/snmp-check

echo "=== fan temperature path (failsafe on a lost sensor) ==="
gcc -Iinclude -pthread -fsanitize=address,undefined \
    test/fand_check.c src/fand_api.c src/system_stats.c src/net_stats.c src/disk_stats.c src/snmp.c \
    -o /tmp/fand-check
/tmp/fand-check

echo "=== ug-fand restart after a crash ==="
gcc -Iinclude -pthread \
    test/fand_supervise_check.c src/fand_api.c src/system_stats.c src/net_stats.c src/disk_stats.c src/snmp.c \
    -o /tmp/fand-supervise-check
/tmp/fand-supervise-check

echo "=== fan config writer ==="
gcc -Iinclude -g -Wall -Wextra -fsanitize=address,undefined -fno-sanitize-recover=all \
    test/fand_config_check.c -o /tmp/fand-config-check
/tmp/fand-config-check

echo "=== stalled-fan detection ==="
gcc -Iinclude -Wall -Wextra -o /tmp/fan-stall-check test/fan_stall_check.c
/tmp/fan-stall-check

echo "=== LED backend (CLI paths, identify, night window) ==="
bash tools/test-leds-backend.sh

echo "=== mockups ==="
bash build-mockups.sh >/dev/null
ls mockups/*.png | head
