# Maintainer scripts for both .deb packages, sourced by build-deb.sh and
# build-fand.sh.
#
# Usage: write_deb_scripts <stage dir> <package> "<services>" <last old version>
#
# Services are enabled on a fresh install only, so one the user disabled stays
# disabled across upgrades. Packages up to <last old version> disabled their
# services on every upgrade; coming from one of those they are enabled again.
#
# /etc/ug-fand/config is seeded, not shipped: the display and the web dashboard
# edit it, and as a conffile every change to the shipped one made dpkg ask.
write_deb_scripts() {
    local dir="$1/DEBIAN" pkg="$2" services="$3" last_old="$4"

    cat > "$dir/preinst" <<SCRIPT
#!/bin/sh
case "\$1" in
    install) : > /run/$pkg.enable ;;
    upgrade) ! dpkg --compare-versions "\$2" le "$last_old" || : > /run/$pkg.enable ;;
esac
exit 0
SCRIPT

    cat > "$dir/postinst" <<SCRIPT
#!/bin/sh
[ -f /etc/ug-fand/config ] || cp /etc/ug-fand/config.example /etc/ug-fand/config
if [ -f /etc/ug-paneld/config.json.example ] && [ ! -f /etc/ug-paneld/config.json ]; then
    cp /etc/ug-paneld/config.json.example /etc/ug-paneld/config.json
fi
systemctl daemon-reload
for s in $services; do
    [ ! -f /run/$pkg.enable ] || systemctl enable "\$s" 2>/dev/null
    if systemctl is-enabled --quiet "\$s" 2>/dev/null; then
        systemctl restart "\$s" 2>/dev/null
    else
        systemctl try-restart "\$s" 2>/dev/null
    fi
done
rm -f /run/$pkg.enable
echo "$pkg installed."
if [ -x /usr/bin/ug-paneld ]; then   # what changed in this version
    echo
    /usr/bin/ug-paneld --changelog 2>/dev/null
fi
exit 0
SCRIPT

    cat > "$dir/prerm" <<SCRIPT
#!/bin/sh
if [ "\$1" != upgrade ]; then
    for s in $services; do
        systemctl disable --now "\$s" 2>/dev/null
    done
fi
exit 0
SCRIPT
    chmod 755 "$dir/preinst" "$dir/postinst" "$dir/prerm"
}
