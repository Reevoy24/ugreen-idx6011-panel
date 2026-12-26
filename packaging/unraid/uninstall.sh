#!/bin/sh
# ug-paneld uninstaller for Unraid (run as root).
PERSIST=/boot/config/ug-paneld
GO=/boot/config/go

[ "$(id -u)" = "0" ] || { echo "Run as root." >&2; exit 1; }

pkill -x ug-paneld 2>/dev/null
sed -i '/# >>> ug-paneld >>>/,/# <<< ug-paneld <<</d' "$GO" 2>/dev/null
rm -f /usr/local/bin/ug-paneld
rm -f /etc/modprobe.d/ug-paneld-no-i2c-hid.conf
# The bundled fan daemon, unless the standalone ug-fand package is installed too
# (it uses the same binary path and config).
if [ -f "$PERSIST/ug-fand" ] && [ ! -d /boot/config/ug-fand ]; then
    pkill -x ug-fand 2>/dev/null &&
        echo "ug-fand stopped. The fans stay at 70% until the next reboot or until another fan control takes over."
    rm -f /usr/local/bin/ug-fand
    rm -rf /etc/ug-fand
fi
rm -rf /etc/ug-paneld "$PERSIST"
echo "ug-paneld removed."
