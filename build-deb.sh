#!/bin/bash
# Build ug-paneld .deb packages. Single source of truth for the package
# layout — release CI (.github/workflows/release.yml) runs this same script.
# Usage: ./build-deb.sh [version]   (run on Linux/WSL after `make`)
set -e

REPO="$(cd "$(dirname "$0")" && pwd)"
cd "$REPO"
# Version: an explicit arg wins; otherwise derive it from include/version.h
# (the single source shown in the web UI), turning a "-betaN" suffix into
# "~betaN" so dpkg orders the beta before the release.
if [ -n "$1" ]; then
    VERSION="$1"
else
    DISP="$(sed -n 's/.*UG_VERSION "\(.*\)".*/\1/p' include/version.h)"
    VERSION="${DISP/-/\~}"
fi
echo "Building version: $VERSION"

[ -f ug-paneld ] || { echo "ug-paneld binary missing — run 'make' first" >&2; exit 1; }
gcc -O2 -Wall -Iinclude -pthread -o ug-fand \
    src/ug_fand.c src/fand_api.c src/system_stats.c src/net_stats.c src/disk_stats.c src/snmp.c \
    || { echo "ug-fand build failed" >&2; exit 1; }

build_deb() {
    local suffix="$1"
    local blacklist="$2"
    local pkg="ug-paneld_${VERSION}${suffix}_amd64"
    local stage="/tmp/${pkg}"

    rm -rf "$stage"
    mkdir -p "$stage/DEBIAN" "$stage/usr/bin" "$stage/lib/systemd/system" \
             "$stage/etc/ug-paneld" "$stage/etc/ug-fand"

    cp ug-paneld ug-fand "$stage/usr/bin/"
    chmod 755 "$stage/usr/bin/ug-paneld" "$stage/usr/bin/ug-fand"
    cp ug-paneld.service packaging/fand/ug-fand.service "$stage/lib/systemd/system/"
    chmod 644 "$stage/lib/systemd/system/ug-paneld.service" \
              "$stage/lib/systemd/system/ug-fand.service"

    cp packaging/fand/config.example "$stage/etc/ug-fand/config"
    chmod 644 "$stage/etc/ug-fand/config"

    mkdir -p "$stage/usr/share/ug-paneld/wallpapers"
    cp packaging/wallpapers/*.png "$stage/usr/share/ug-paneld/wallpapers/"
    chmod 644 "$stage/usr/share/ug-paneld/wallpapers/"*.png

    # web dashboard assets (served by ug-paneld when api_port is set)
    mkdir -p "$stage/usr/share/ug-paneld/web"
    cp web/* "$stage/usr/share/ug-paneld/web/"
    chmod 644 "$stage/usr/share/ug-paneld/web/"*

    # reference config (postinst seeds config.json from it on a fresh install)
    cp packaging/config.json.example "$stage/etc/ug-paneld/config.json.example"
    chmod 644 "$stage/etc/ug-paneld/config.json.example"

    # keep the user's fan config across upgrades
    printf "/etc/ug-fand/config\n" > "$stage/DEBIAN/conffiles"

    local desc_extra=""
    if [ "$blacklist" = "yes" ]; then
        mkdir -p "$stage/etc/modprobe.d"
        echo "blacklist i2c_hid_acpi" > "$stage/etc/modprobe.d/no-i2c-hid.conf"
        desc_extra=" Blacklists i2c-hid-acpi to free the touchscreen."
        printf "/etc/modprobe.d/no-i2c-hid.conf\n" >> "$stage/DEBIAN/conffiles"
    fi

    cat > "$stage/DEBIAN/control" <<CTRL
Package: ug-paneld
Version: ${VERSION}
Architecture: amd64
Maintainer: Sebastian Kowski
Depends: libdrm2, libcurl4
Conflicts: ug-fand
Description: Front panel display + fan control for Ugreen iDX6011 Pro NAS
 Drives the 258x960 display, backlight and touchscreen, and bundles ug-fand for
 fan monitoring and control, all from userspace.${desc_extra}
CTRL

    cat > "$stage/DEBIAN/postinst" <<'SCRIPT'
#!/bin/sh
# Seed a full, editable config on a fresh install (never overwrite an existing one).
[ -f /etc/ug-paneld/config.json ] || cp /etc/ug-paneld/config.json.example /etc/ug-paneld/config.json 2>/dev/null || true
systemctl daemon-reload
for s in ug-paneld ug-fand; do
    systemctl enable "$s" 2>/dev/null || true
    systemctl restart "$s" 2>/dev/null || true
done
echo "ug-paneld + ug-fand installed and (re)started."
# what changed in this version (built into the binary)
echo
/usr/bin/ug-paneld --changelog 2>/dev/null || true
SCRIPT
    chmod 755 "$stage/DEBIAN/postinst"

    cat > "$stage/DEBIAN/prerm" <<'SCRIPT'
#!/bin/sh
for s in ug-paneld ug-fand; do
    systemctl stop "$s" 2>/dev/null || true
    systemctl disable "$s" 2>/dev/null || true
done
SCRIPT
    chmod 755 "$stage/DEBIAN/prerm"

    dpkg-deb --build --root-owner-group "$stage" "$REPO/${pkg}.deb"
    rm -rf "$stage"
}

build_deb "" "yes"
build_deb "_no-blacklist" "no"

ls -la "$REPO"/ug-paneld_*.deb
