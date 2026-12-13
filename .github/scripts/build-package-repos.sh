#!/bin/bash
#
# Build the apt and dnf repositories served on GitHub Pages (#131).
#
# Usage: build-package-repos.sh <assets dir> <site dir> <base url> <key fingerprint> [<versions file>]
#
#   <assets dir>       the packages attached to the final GitHub Releases, all in one
#                      directory. A release carries one bundle per distribution,
#                      aurora-ltfs-<version>-<dist>-<arch>.tar.gz with <dist> one of
#                      ubuntu24.04, ubuntu26.04, el9, el10 (#348). The 1.0.x releases
#                      and the releases up to 1.5.0 carry loose files instead:
#                      *.deb for Ubuntu 24.04, *.el9.*.rpm for Rocky Linux 9
#   <site dir>         created; becomes the root of the Pages site
#   <base url>         where the site is served, e.g. https://auroratape.github.io/aurora-ltfs
#   <key fingerprint>  the primary key; its signing subkey, in the gpg keyring, signs
#   <versions file>    written when given: a line "<container image> <version>" for every
#                      repository, with the highest version it serves
#
# The repositories are built from scratch every time, from the Release assets: the
# packages served are exactly the ones attached to the Releases. Needs apt-ftparchive
# (apt-utils), dpkg-deb, createrepo_c and gpg.

set -euo pipefail

if [ $# -lt 4 ] || [ $# -gt 5 ]; then
	echo "Usage: $0 <assets dir> <site dir> <base url> <key fingerprint> [<versions file>]" >&2
	exit 2
fi

ASSETS=$(realpath "$1")
SITE=$2
BASE_URL=${3%/}
KEY=$4
VERSIONS=${5:-}

# The distributions the packages are built on (release.yml): for apt as
# "<dist in the bundle name>:<suite>", for dnf the targets. A suite or target is
# published once a release carries packages for it.
APT_DISTS=(ubuntu24.04:noble ubuntu26.04:resolute)
RPM_TARGETS=(el9 el10)
RPM_ARCH=x86_64
# What the loose files of the 1.0.x releases and the releases up to 1.5.0 are built on
LOOSE_APT_SUITE=noble
LOOSE_RPM_TARGET=el9

mkdir -p "$SITE"
SITE=$(realpath "$SITE")
WORK=$(mktemp -d)
trap 'rm -rf "$WORK"' EXIT

sign() {
	gpg --batch --yes --local-user "$KEY" "$@"
}

# The debug symbols (*.ddeb, *-debuginfo-*, *-debugsource-*) and the src.rpm stay
# Release assets only
publishable_rpm() {
	case "$1" in
	*-debuginfo-*|*-debugsource-*|*.src.rpm) return 1 ;;
	*) return 0 ;;
	esac
}

# Sort the packages into $WORK/apt/<suite> and $WORK/rpm/<target>
shopt -s nullglob
for entry in "${APT_DISTS[@]}"; do
	dist=${entry%%:*} suite=${entry##*:}
	mkdir -p "$WORK/apt/$suite"
	for bundle in "$ASSETS"/aurora-ltfs-*-"$dist"-amd64.tar.gz; do
		mkdir "$WORK/unpack"
		tar -xzf "$bundle" -C "$WORK/unpack"
		find "$WORK/unpack" -name '*.deb' -exec cp {} "$WORK/apt/$suite/" \;
		rm -rf "$WORK/unpack"
	done
done
for deb in "$ASSETS"/*.deb; do
	cp "$deb" "$WORK/apt/$LOOSE_APT_SUITE/"
done
for target in "${RPM_TARGETS[@]}"; do
	mkdir -p "$WORK/rpm/$target"
	for bundle in "$ASSETS"/aurora-ltfs-*-"$target"-"$RPM_ARCH".tar.gz; do
		mkdir "$WORK/unpack"
		tar -xzf "$bundle" -C "$WORK/unpack"
		while IFS= read -r rpm; do
			if publishable_rpm "$rpm"; then cp "$rpm" "$WORK/rpm/$target/"; fi
		done < <(find "$WORK/unpack" -name "*.$target.$RPM_ARCH.rpm")
		rm -rf "$WORK/unpack"
	done
done
for rpm in "$ASSETS"/*."$LOOSE_RPM_TARGET"."$RPM_ARCH".rpm; do
	if publishable_rpm "$rpm"; then cp "$rpm" "$WORK/rpm/$LOOSE_RPM_TARGET/"; fi
done

suites=() targets=()
for entry in "${APT_DISTS[@]}"; do
	suite=${entry##*:}
	found=("$WORK/apt/$suite"/*.deb)
	if [ ${#found[@]} -gt 0 ]; then suites+=("$suite"); fi
done
for target in "${RPM_TARGETS[@]}"; do
	found=("$WORK/rpm/$target"/*.rpm)
	if [ ${#found[@]} -gt 0 ]; then targets+=("$target"); fi
done
shopt -u nullglob
if [ ${#suites[@]} -eq 0 ] || [ ${#targets[@]} -eq 0 ]; then
	echo "No .deb or no .rpm in $ASSETS" >&2
	exit 1
fi

# apt: dists/<suite>/main/binary-amd64, packages in pool/<suite>. One pool per suite:
# the packages of a release have the same file names on every suite.
APT=$SITE/apt
for suite in "${suites[@]}"; do
	mkdir -p "$APT/pool/$suite" "$APT/dists/$suite/main/binary-amd64"
	cp "$WORK/apt/$suite"/*.deb "$APT/pool/$suite/"
	(
		cd "$APT"
		apt-ftparchive packages "pool/$suite" > "dists/$suite/main/binary-amd64/Packages"
		gzip -9 -k "dists/$suite/main/binary-amd64/Packages"
		apt-ftparchive \
			-o APT::FTPArchive::Release::Origin="Aurora LTFS" \
			-o APT::FTPArchive::Release::Label="Aurora LTFS" \
			-o APT::FTPArchive::Release::Suite="$suite" \
			-o APT::FTPArchive::Release::Codename="$suite" \
			-o APT::FTPArchive::Release::Architectures="amd64" \
			-o APT::FTPArchive::Release::Components="main" \
			release "dists/$suite" > Release.tmp
		# Written aside: a Release file already in place would list itself
		mv Release.tmp "dists/$suite/Release"
		sign --clearsign -o "dists/$suite/InRelease" "dists/$suite/Release"
		sign --armor --detach-sign -o "dists/$suite/Release.gpg" "dists/$suite/Release"
	)
done

# dnf: rpm/<target>/<arch>, with a signed repomd.xml (repo_gpgcheck)
for target in "${targets[@]}"; do
	RPM=$SITE/rpm/$target/$RPM_ARCH
	mkdir -p "$RPM"
	cp "$WORK/rpm/$target"/*.rpm "$RPM/"
	createrepo_c --quiet "$RPM"
	sign --armor --detach-sign -o "$RPM/repodata/repomd.xml.asc" "$RPM/repodata/repomd.xml"
done

# The public key, armored for dnf and binary for apt's Signed-By
gpg --batch --export --armor "$KEY" > "$SITE/aurora-ltfs.asc"
gpg --batch --export "$KEY" > "$SITE/aurora-ltfs.gpg"
FINGERPRINT=$(gpg --batch --with-colons --fingerprint "$KEY" | awk -F: '$1 == "fpr" { print $10; exit }')

# One deb822 entry per suite, aurora-ltfs.<suite>.sources. aurora-ltfs.sources is the
# name published while noble was the only suite; it stays the noble entry.
for suite in "${suites[@]}"; do
	cat > "$SITE/aurora-ltfs.$suite.sources" <<EOF
Types: deb
URIs: $BASE_URL/apt
Suites: $suite
Components: main
Signed-By: /etc/apt/keyrings/aurora-ltfs.gpg
EOF
done
if [ -e "$SITE/aurora-ltfs.$LOOSE_APT_SUITE.sources" ]; then
	cp "$SITE/aurora-ltfs.$LOOSE_APT_SUITE.sources" "$SITE/aurora-ltfs.sources"
fi

# $releasever is the major version on Rocky Linux and RHEL: el9, el10
cat > "$SITE/aurora-ltfs.repo" <<EOF
[aurora-ltfs]
name=Aurora LTFS
baseurl=$BASE_URL/rpm/el\$releasever/\$basearch
enabled=1
repo_gpgcheck=1
gpgcheck=0
gpgkey=$BASE_URL/aurora-ltfs.asc
EOF

# A landing page until the documentation site of #91 takes the root
entries=""
for entry in "${APT_DISTS[@]}"; do
	dist=${entry%%:*} suite=${entry##*:}
	if [ -e "$SITE/aurora-ltfs.$suite.sources" ]; then
		entries+="<li>Ubuntu ${dist#ubuntu}: <a href=\"aurora-ltfs.$suite.sources\">aurora-ltfs.$suite.sources</a>, key <a href=\"aurora-ltfs.gpg\">aurora-ltfs.gpg</a></li>"$'\n'
	fi
done
for target in "${targets[@]}"; do
	n=${target#el}
	entries+="<li>Rocky Linux $n / RHEL $n: <a href=\"aurora-ltfs.repo\">aurora-ltfs.repo</a>, key <a href=\"aurora-ltfs.asc\">aurora-ltfs.asc</a></li>"$'\n'
done
cat > "$SITE/index.html" <<EOF
<!doctype html>
<html lang="en">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>Aurora LTFS packages</title>
</head>
<body>
<h1>Aurora LTFS packages</h1>
<p>apt and dnf repositories of the final releases of
<a href="https://github.com/AuroraTape/aurora-ltfs">Aurora LTFS</a>.
The setup is described in the README, under "Installing packages".</p>
<ul>
$entries</ul>
<p>Signing key fingerprint: <code>$FINGERPRINT</code></p>
</body>
</html>
EOF

# The highest version of every repository. A suite or target that only the newer
# releases carry packages for can be behind the others.
if [ -n "$VERSIONS" ]; then
	: > "$VERSIONS"
	for entry in "${APT_DISTS[@]}"; do
		dist=${entry%%:*} suite=${entry##*:}
		[ -d "$APT/pool/$suite" ] || continue
		version=$(for deb in "$APT/pool/$suite"/altfs_*.deb; do
			dpkg-deb -f "$deb" Version
		done | sort -V | tail -n1)
		echo "ubuntu:${dist#ubuntu} $version" >> "$VERSIONS"
	done
	for target in "${targets[@]}"; do
		version=$(for rpm in "$SITE/rpm/$target/$RPM_ARCH"/aurora-ltfs-[0-9]*.rpm; do
			basename "$rpm" | sed -E "s/^aurora-ltfs-(.*)-[^-]+\.$target\.$RPM_ARCH\.rpm$/\1/"
		done | sort -V | tail -n1)
		case "$target" in
		el9) image=rockylinux:9 ;;
		# the official-image repository stops at 9; 10 is published under the org
		*) image=rockylinux/rockylinux:${target#el} ;;
		esac
		echo "$image $version" >> "$VERSIONS"
	done
	cat "$VERSIONS"
fi

echo "apt: ${suites[*]}; dnf: ${targets[*]}; key $FINGERPRINT"
