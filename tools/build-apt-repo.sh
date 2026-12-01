#!/bin/bash
# Build the signed APT repository that GitHub Pages serves at
#   https://reevoy24.github.io/ugreen-idx6011-panel
# from release .deb files. CI (.github/workflows/apt-repo.yml) runs this with
# the debs of the newest stable releases; it also works locally for testing.
#
# Usage: tools/build-apt-repo.sh <dir with .deb files> <output dir>
#
# Signs with the default secret key in gpg's keyring, or with $APT_SIGNING_KEY
# (a key id or fingerprint) when set. Needs apt-ftparchive (apt-utils) and gpg.
#
# Layout (one suite "stable", two components):
#   main          ug-paneld (blacklists i2c-hid-acpi) and ug-fand
#   no-blacklist  ug-paneld without the i2c-hid-acpi blacklist
# Both ug-paneld variants share the package name, so a user picks one by the
# component in their sources line.
set -euo pipefail

SRC="${1:?usage: $0 <deb dir> <out dir>}"
OUT="${2:?usage: $0 <deb dir> <out dir>}"
SUITE=stable
COMPONENTS="main no-blacklist"
URL="https://reevoy24.github.io/ugreen-idx6011-panel"

SIGN=()
[ -n "${APT_SIGNING_KEY:-}" ] && SIGN=(--local-user "$APT_SIGNING_KEY")

rm -rf "$OUT"
mkdir -p "$OUT"
OUT="$(cd "$OUT" && pwd)"

shopt -s nullglob
debs=("$SRC"/*.deb)
[ ${#debs[@]} -gt 0 ] || { echo "no .deb files in $SRC" >&2; exit 1; }

for deb in "${debs[@]}"; do
    name="$(basename "$deb")"
    case "$name" in
        *_no-blacklist_*) comp=no-blacklist ;;
        *) comp=main ;;
    esac
    pkg="$(dpkg-deb --field "$deb" Package)"
    dest="$OUT/pool/$comp/${pkg:0:1}/$pkg"
    mkdir -p "$dest"
    cp "$deb" "$dest/"
done

cd "$OUT"
for comp in $COMPONENTS; do
    dir="dists/$SUITE/$comp/binary-amd64"
    mkdir -p "$dir" "pool/$comp"
    # paths in Packages are relative to the repository root, so run from there
    apt-ftparchive packages "pool/$comp" > "$dir/Packages"
    gzip -9nk "$dir/Packages"
done

apt-ftparchive \
    -o APT::FTPArchive::Release::Origin="ugreen-idx6011-panel" \
    -o APT::FTPArchive::Release::Label="ug-paneld" \
    -o APT::FTPArchive::Release::Suite="$SUITE" \
    -o APT::FTPArchive::Release::Codename="$SUITE" \
    -o APT::FTPArchive::Release::Architectures="amd64" \
    -o APT::FTPArchive::Release::Components="$COMPONENTS" \
    -o APT::FTPArchive::Release::Description="ug-paneld and ug-fand for the UGREEN iDX6011" \
    release "dists/$SUITE" > "dists/$SUITE/Release"

gpg --batch --yes "${SIGN[@]}" --digest-algo SHA512 --clearsign \
    -o "dists/$SUITE/InRelease" "dists/$SUITE/Release"
gpg --batch --yes "${SIGN[@]}" --digest-algo SHA512 --armor --detach-sign \
    -o "dists/$SUITE/Release.gpg" "dists/$SUITE/Release"

# The public key, binary for /usr/share/keyrings (no gpg needed on the NAS)
# and armored for people who want to read it
key="${APT_SIGNING_KEY:-$(gpg --list-secret-keys --with-colons | awk -F: '/^fpr/ {print $10; exit}')}"
gpg --export "$key" > ug-paneld.gpg
gpg --armor --export "$key" > ug-paneld.asc
fpr="$(gpg --with-colons --fingerprint "$key" | awk -F: '/^fpr/ {print $10; exit}')"

cat > index.html <<HTML
<!doctype html>
<meta charset="utf-8">
<title>ug-paneld APT repository</title>
<style>body{font:16px/1.5 system-ui,sans-serif;max-width:46rem;margin:2rem auto;padding:0 1rem}pre{background:#f4f4f4;padding:.75rem;overflow-x:auto}</style>
<h1>ug-paneld APT repository</h1>
<p>Debian packages for the <a href="https://github.com/Reevoy24/ugreen-idx6011-panel">UGREEN iDX6011 front panel and fan control</a>. Set it up once on Proxmox or Debian:</p>
<pre>wget -O /usr/share/keyrings/ug-paneld.gpg $URL/ug-paneld.gpg
echo "deb [signed-by=/usr/share/keyrings/ug-paneld.gpg] $URL $SUITE main" &gt; /etc/apt/sources.list.d/ug-paneld.list
apt update
apt install ug-paneld</pre>
<p>After that, <code>apt update &amp;&amp; apt upgrade</code> installs new versions.</p>
<p>Signing key fingerprint: <code>$fpr</code></p>
HTML

echo "APT repository built in $OUT (key $fpr)"
find "$OUT" -type f | sort
