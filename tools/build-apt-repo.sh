#!/bin/bash
# Build the signed APT repository that GitHub Pages serves at
#   https://reevoy24.github.io/ugreen-idx6011-panel
# from release .deb files. CI (.github/workflows/apt-repo.yml) runs this with
# the debs of the newest releases; it also works locally for testing.
#
# Usage: tools/build-apt-repo.sh <output dir> <suite>=<deb dir> [<suite>=<deb dir> ...]
#   e.g. tools/build-apt-repo.sh site stable=debs/stable beta=debs/beta
#
# Signs with the default secret key in gpg's keyring, or with $APT_SIGNING_KEY
# (a key id or fingerprint) when set. Needs apt-ftparchive (apt-utils) and gpg.
#
# Suites:
#   stable  stable releases only
#   beta    stable releases plus the current betas, so apt always picks the
#           newest of the two (1.8.0~beta1 < 1.8.0: a beta user moves on to
#           the stable release by itself)
# Components in each suite:
#   main          ug-paneld (blacklists i2c-hid-acpi) and ug-fand
#   no-blacklist  ug-paneld without the i2c-hid-acpi blacklist
# Both ug-paneld variants share the package name, so a user picks one by the
# component in their sources line. Every suite has its own pool, so its
# package index lists exactly its own files.
set -euo pipefail

OUT="${1:?usage: $0 <out dir> <suite>=<deb dir> ...}"
shift
[ $# -gt 0 ] || { echo "usage: $0 <out dir> <suite>=<deb dir> ..." >&2; exit 1; }
COMPONENTS="main no-blacklist"
URL="https://reevoy24.github.io/ugreen-idx6011-panel"

SIGN=()
[ -n "${APT_SIGNING_KEY:-}" ] && SIGN=(--local-user "$APT_SIGNING_KEY")

rm -rf "$OUT"
mkdir -p "$OUT"
OUT="$(cd "$OUT" && pwd)"
shopt -s nullglob

suites=()
for arg in "$@"; do
    suite="${arg%%=*}"
    src="${arg#*=}"
    [ "$suite" != "$arg" ] && [ -n "$suite" ] || { echo "bad argument: $arg" >&2; exit 1; }
    suites+=("$suite")
    debs=("$src"/*.deb)
    [ ${#debs[@]} -gt 0 ] || { echo "no .deb files in $src" >&2; exit 1; }

    for deb in "${debs[@]}"; do
        name="$(basename "$deb")"
        case "$name" in
            *_no-blacklist_*) comp=no-blacklist ;;
            *) comp=main ;;
        esac
        pkg="$(dpkg-deb --field "$deb" Package)"
        dest="$OUT/pool/$suite/$comp/${pkg:0:1}/$pkg"
        mkdir -p "$dest"
        cp "$deb" "$dest/"
    done

    cd "$OUT"
    for comp in $COMPONENTS; do
        dir="dists/$suite/$comp/binary-amd64"
        mkdir -p "$dir" "pool/$suite/$comp"
        # paths in Packages are relative to the repository root, so run from there
        apt-ftparchive packages "pool/$suite/$comp" > "$dir/Packages"
        gzip -9nk "$dir/Packages"
    done

    apt-ftparchive \
        -o APT::FTPArchive::Release::Origin="ugreen-idx6011-panel" \
        -o APT::FTPArchive::Release::Label="ug-paneld" \
        -o APT::FTPArchive::Release::Suite="$suite" \
        -o APT::FTPArchive::Release::Codename="$suite" \
        -o APT::FTPArchive::Release::Architectures="amd64" \
        -o APT::FTPArchive::Release::Components="$COMPONENTS" \
        -o APT::FTPArchive::Release::Description="ug-paneld and ug-fand for the UGREEN iDX6011 ($suite)" \
        release "dists/$suite" > "dists/$suite/Release"

    gpg --batch --yes "${SIGN[@]}" --digest-algo SHA512 --clearsign \
        -o "dists/$suite/InRelease" "dists/$suite/Release"
    gpg --batch --yes "${SIGN[@]}" --digest-algo SHA512 --armor --detach-sign \
        -o "dists/$suite/Release.gpg" "dists/$suite/Release"
    cd - >/dev/null
done

cd "$OUT"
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
echo "deb [signed-by=/usr/share/keyrings/ug-paneld.gpg] $URL stable main" &gt; /etc/apt/sources.list.d/ug-paneld.list
apt update
apt install ug-paneld</pre>
<p>After that, <code>apt update &amp;&amp; apt upgrade</code> installs new versions. Write <code>beta</code> instead of <code>stable</code> to get beta versions too.</p>
<p>Suites: ${suites[*]}. Signing key fingerprint: <code>$fpr</code></p>
HTML

echo "APT repository built in $OUT (suites: ${suites[*]}, key $fpr)"
find "$OUT" -type f | sort
