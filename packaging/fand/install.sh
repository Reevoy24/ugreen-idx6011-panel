#!/bin/sh
# ug-fand installer (fan control only — no display). Auto-detects the platform:
#   Unraid:            sudo sh install.sh                 (persists on /boot/config)
#   TrueNAS SCALE:     sudo sh install.sh /mnt/<pool>/ug-fand
#   Proxmox / Debian:  sudo sh install.sh                 (systemd)
#
# The binary lives next to this script (from the release tarball) or at the repo
# root after `make fand`.
set -e

[ "$(id -u)" = "0" ] || { echo "Run as root (sudo)." >&2; exit 1; }

HERE="$(cd "$(dirname "$0")" && pwd)"
find_file() {
    for c in "./$1" "$HERE/$1" "$HERE/../../$1"; do
        [ -f "$c" ] && { echo "$c"; return 0; }
    done
    return 1
}
find_dir() {
    for c in "./$1" "$HERE/$1" "$HERE/../../$1"; do
        [ -d "$c" ] && { echo "$c"; return 0; }
    done
    return 1
}

BIN="$(find_file ug-fand)"         || { echo "ug-fand binary not found — run 'make fand' first." >&2; exit 1; }
CFG="$(find_file config.example)"  || CFG="$(find_file config)" || CFG="$HERE/config.example"
SVC="$(find_file ug-fand.service)" || SVC="$HERE/ug-fand.service"
START="$(find_file start.sh)"      || START="$HERE/start.sh"
WEB="$(find_dir web)"              || WEB=""   # optional web dashboard frontend

# ---------- Unraid (flash boot; /boot/config persists, rootfs is rebuilt) ----------
if [ -d /boot/config ]; then
    PERSIST=/boot/config/ug-fand
    GO=/boot/config/go
    MARK_BEGIN="# >>> ug-fand >>>"
    MARK_END="# <<< ug-fand <<<"
    mkdir -p "$PERSIST"
    cp -f "$BIN"   "$PERSIST/ug-fand"
    cp -f "$START" "$PERSIST/start.sh"
    [ -f "$PERSIST/config" ] || cp -f "$CFG" "$PERSIST/config"
    [ -n "$WEB" ] && { rm -rf "$PERSIST/web"; cp -rf "$WEB" "$PERSIST/web"; }
    if ! grep -q "$MARK_BEGIN" "$GO" 2>/dev/null; then
        { echo ""; echo "$MARK_BEGIN"; echo "sh $PERSIST/start.sh"; echo "$MARK_END"; } >> "$GO"
        echo "Added start hook to $GO"
    fi
    sh "$PERSIST/start.sh"
    echo "Installed (Unraid). Config: $PERSIST/config — edit it, then: sh $PERSIST/start.sh"
    exit 0
fi

# ---------- TrueNAS SCALE (pool + Post-Init; rootfs is read-only/ephemeral) ----------
DEST="$1"
if [ -n "$DEST" ] || command -v midclt >/dev/null 2>&1; then
    [ -n "$DEST" ] || { echo "TrueNAS: give a pool path, e.g.  sudo sh install.sh /mnt/tank/ug-fand" >&2; exit 1; }
    case "$DEST" in /mnt/*) ;; *) echo "Pool target must be under /mnt (TrueNAS rootfs is read-only)." >&2; exit 1 ;; esac
    mkdir -p "$DEST"
    cp -f "$BIN" "$DEST/ug-fand";          chmod 755 "$DEST/ug-fand"
    cp -f "$START" "$DEST/start.sh";       chmod 755 "$DEST/start.sh"
    [ -f "$DEST/config" ] || cp -f "$CFG" "$DEST/config"
    [ -n "$WEB" ] && { rm -rf "$DEST/web"; cp -rf "$WEB" "$DEST/web"; }

    COMMENT="ug-fand fan control"
    if command -v midclt >/dev/null 2>&1; then
        # Our entry: by comment, or one that runs start.sh from a directory
        # holding ug-fand but not ug-paneld (that is the bundled install).
        # Prints "<id> same" or "<id> update", nothing without an entry.
        ENTRY="{\"type\":\"COMMAND\",\"command\":\"sh $DEST/start.sh\",\"when\":\"POSTINIT\",\"enabled\":true,\"comment\":\"$COMMENT\"}"
        FOUND=$(midclt call initshutdownscript.query 2>/dev/null | python3 -c '
import json, os, re, sys
comment, want = sys.argv[1], "sh %s/start.sh" % sys.argv[2]
try:
    rows = json.load(sys.stdin)
except Exception:
    rows = []
for r in rows if isinstance(rows, list) else []:
    cmd = (r.get("command") or r.get("script") or "").strip()
    m = re.fullmatch(r"(?:sh\s+)?(\S+)/start\.sh", cmd)
    has = lambda f: os.path.exists(os.path.join(m.group(1), f))
    if r.get("comment") == comment or (m and has("ug-fand") and not has("ug-paneld")):
        same = cmd == want and r.get("when") == "POSTINIT" and r.get("enabled")
        print(r.get("id"), "same" if same else "update")
        break
' "$COMMENT" "$DEST") || {   # no python3: go by the comment only
            FOUND=""
            midclt call initshutdownscript.query 2>/dev/null | grep -qF "$COMMENT" && FOUND="? same"
        }
        ID="${FOUND% *}"
        if [ "${FOUND#* }" = same ]; then
            echo "Post-Init script already registered."
        elif [ -n "$FOUND" ] && midclt call initshutdownscript.update "$ID" "$ENTRY" >/dev/null 2>&1; then
            echo "Updated the existing Post-Init script (id $ID) to: sh $DEST/start.sh"
        elif [ -z "$FOUND" ] && midclt call initshutdownscript.create "$ENTRY" >/dev/null 2>&1; then
            echo "Registered Post-Init script via TrueNAS middleware."
        else
            echo "WARNING: register manually under System Settings > Advanced > Init/Shutdown Scripts"
            echo "  (Type: Command, When: Post Init):  sh $DEST/start.sh"
        fi
    else
        echo "midclt not found. Add under System Settings > Advanced > Init/Shutdown Scripts:  sh $DEST/start.sh"
    fi
    sh "$DEST/start.sh"
    echo "Installed (TrueNAS) to $DEST. Edit $DEST/config (mode=silent|default|turbo), then: sh $DEST/start.sh"
    exit 0
fi

# ---------- systemd (Proxmox / Debian) ----------
command -v systemctl >/dev/null 2>&1 || { echo "No systemd. For TrueNAS run: sudo sh install.sh /mnt/<pool>/ug-fand" >&2; exit 1; }
install -m 755 "$BIN" /usr/bin/ug-fand
mkdir -p /etc/ug-fand
[ -f /etc/ug-fand/config ] || install -m 644 "$CFG" /etc/ug-fand/config
install -m 644 "$SVC" /lib/systemd/system/ug-fand.service
# Web dashboard frontend at the default UG_FAND_WEB_DIR (served only if api_port is set)
[ -n "$WEB" ] && { mkdir -p /usr/share/ug-fand/web; install -m 644 "$WEB"/* /usr/share/ug-fand/web/; }
systemctl daemon-reload
systemctl enable ug-fand
systemctl restart ug-fand   # restart so a reinstall always loads the new binary
echo "Installed (systemd). Status: systemctl status ug-fand   |   config: /etc/ug-fand/config"
