#!/usr/bin/env bash
# Build, pack and try the ready programs for live prices: pineforge-live from this tree and
# pineforge-feed from a checkout of pineforge-data. For the release's jobs, on an Ubuntu 22.04
# of the wanted kind with the packages that release.yml installs, and docker:
#
#   bash scripts/build_prebuilt_live.sh TAG VERSION linux-x86_64|linux-aarch64 DATA CURL_DIR
#
# DATA is the checkout of pineforge-data, CURL_DIR the CMake package that the action
# setup-live-curl has built. curl, OpenSSL, SQLite and zlib go into the programs, so that
# they need nothing but the C and C++ runtime. The archive and its .sha256 are left here.
set -euo pipefail
export LC_ALL=C

fail() {
    printf 'prebuilt-live: %s\n' "$*" >&2
    exit 1
}

[[ $# == 5 ]] || fail "requires tag, version, platform, the checkout of pineforge-data and the curl package"
tag=$1 version=$2 platform=$3 data=$4 curl_dir=$5
[[ "${version}" =~ ^[0-9]+\.[0-9]+\.[0-9]+(-rc\.[1-9][0-9]*)?$ && "${tag}" == "v${version}" ]] \
    || fail "invalid release version: ${tag}, ${version}"
[[ "$(cat VERSION)" == "${version}" ]] || fail "VERSION is not ${version}"
[[ "${platform}" == "linux-$(uname -m)" ]] || fail "this machine cannot build for ${platform}"
libraries="/usr/lib/$(uname -m)-linux-gnu"
feed="$(realpath "${data}")/native/feed"
name="pineforge-live-${tag}-${platform}"
stage="stage-live/${name}"

inside=(
    -G Ninja
    -DCMAKE_BUILD_TYPE=Release
    "-DCURL_DIR=${curl_dir}"
    -DOPENSSL_USE_STATIC_LIBS=TRUE
    "-DZLIB_LIBRARY=${libraries}/libz.a"
)
cmake --version
g++ --version
cmake -S . -B build-live "${inside[@]}" \
    "-DSQLite3_LIBRARY=${libraries}/libsqlite3.a" \
    -DEigen3_DIR:PATH=/usr/share/eigen3/cmake \
    -DFETCHCONTENT_FULLY_DISCONNECTED=ON \
    -DPINEFORGE_BUILD_TESTS=OFF \
    -DPINEFORGE_BUILD_TUTORIAL=OFF \
    -DPINEFORGE_BUILD_BATCH_RUNNER=OFF \
    -DPINEFORGE_BUILD_LIVE_RUNNER=ON \
    -DPINEFORGE_VERSION_SOURCE=FILE
cmake --build build-live --target pineforge-live native_live_example
cmake -S "${feed}" -B build-feed "${inside[@]}" -DBUILD_TESTING=OFF
cmake --build build-feed --target pineforge-feed

mkdir -p "${stage}/bin" "${stage}/licenses"
cp build-live/bin/pineforge-live build-feed/pineforge-feed "${stage}/bin/"
cp VERSION "${stage}/"

# Everything that is linked into the two programs brings its licence along.
licence() {  # <name in the archive> <its text>
    [[ -s "$2" ]] || fail "no licence text: $2"
    cp "$2" "${stage}/licenses/$1.txt"
}
# pineforge-live looks for the market profiles beside its own bin.
cp -R share "${stage}/"
curl_version="$(bash scripts/build_live_curl.sh --metadata | sed -n 's/^version=//p')"
licence pineforge-engine-LICENSE LICENSE
licence pineforge-engine-NOTICE NOTICE
licence pineforge-feed-LICENSE "${feed}/LICENSE"
licence pineforge-feed-NOTICE "${feed}/NOTICE"
licence curl "${curl_dir%/curl-install/*}/curl-${curl_version}/COPYING"
licence openssl /usr/share/doc/libssl-dev/copyright
licence sqlite /usr/share/doc/libsqlite3-dev/copyright
licence zlib /usr/share/doc/zlib1g-dev/copyright
licence eigen /usr/share/doc/libeigen3-dev/copyright
licence civetweb build-feed/_deps/civetweb-src/LICENSE.md

cat > "${stage}/README.md" <<EOF
# Live prices without a compiler: ${tag}, ${platform}

\`bin/pineforge-feed\` fetches an exchange's public prices. \`bin/pineforge-live\` runs a
compiled strategy on them and keeps its orders in a ledger file.

\`\`\`sh
bin/pineforge-feed warmup --venue VENUE --market MARKET --symbol SYMBOL --start FROM --end NOW --output warmup.csv
bin/pineforge-feed run --venue VENUE --market MARKET --symbol SYMBOL --mode bars --state-dir feed-state --start NOW | bin/pineforge-live run --strategy strategy.so --warmup warmup.csv --mode bars --script-tf 1 --feed - --ledger orders.sqlite3 --symbol VENUE:SYMBOL
bin/pineforge-live actions --ledger orders.sqlite3 --after 0 --follow
\`\`\`

- \`bin/pineforge-feed --help\` lists the words for VENUE, MARKET and SYMBOL.
- FROM and NOW are full minutes in UTC, for example 2026-12-23T09:00:00Z. NOW has just
  passed, and FROM lies as many bars before it as the strategy looks back.
- \`strategy.so\` is your strategy, compiled by the ready image. This lesson shows how, also for a
  system that is older than the image:
  https://github.com/pineforge-4pass/pineforge-engine/blob/${tag}/docs/pages/lessons.md#lesson-6-live-with-the-same-script-lesson_live
- \`--script-tf 1\` is a one-minute chart. \`--input-tf 1 --script-tf 15\` makes a chart of 15
  minutes out of the same prices.
- The third line prints the orders as they come; start it in a second window.
- \`--market-profile NAME\` gives \`bin/pineforge-live run\` the hours, the days off and the other
  facts of a market. \`bin/pineforge-live --list-market-profiles\` prints the names.

The programs need a Linux with glibc 2.35 or newer (Ubuntu 22.04, Debian 12 and later) and
the certificates in /etc/ssl/certs/ca-certificates.crt (package ca-certificates). A strategy
that the image compiled can need a system as new as the image, which is Debian 13.

All options: https://github.com/pineforge-4pass/pineforge-engine/blob/${tag}/runner/README.md
and https://github.com/pineforge-4pass/pineforge-data/blob/$(git -C "${data}" rev-parse HEAD)/native/feed/README.md

\`licenses/\` holds the licences and notices of both programs and of what is inside them:
curl, OpenSSL, SQLite, zlib, Eigen and CivetWeb.
EOF

python3 scripts/check_live_programs.py system "${stage}/bin/pineforge-live" "${stage}/bin/pineforge-feed"
tar -czf "${name}.tar.gz" -C stage-live "${name}"

# A stranger's machine: Debian 12 with Python for the stand-in exchange, no compiler, no network.
docker run --rm --network none \
    --mount "type=bind,source=${PWD}/scripts,target=/check,readonly" \
    --mount "type=bind,source=${PWD}/${name}.tar.gz,target=/given/${name}.tar.gz,readonly" \
    --mount "type=bind,source=${feed}/tests,target=/given/exchange,readonly" \
    --mount "type=bind,source=${PWD}/build-live/lib/native-live-example.so,target=/given/strategy.so,readonly" \
    python:3.12-slim-bookworm \
    python3 -B /check/check_live_programs.py play "/given/${name}.tar.gz" /given/exchange /given/strategy.so

sha256sum "${name}.tar.gz" > "${name}.tar.gz.sha256"
{
    echo "digest=$(cut -d ' ' -f 1 "${name}.tar.gz.sha256")"
    echo "tarball=${name}.tar.gz"
    echo "sha256=${name}.tar.gz.sha256"
} >> "${GITHUB_OUTPUT:-/dev/stdout}"
