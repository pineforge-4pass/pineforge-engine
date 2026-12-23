#!/usr/bin/env bash
# Build the release's archive for Apple's processors,
# pineforge-<TAG>-macos-arm64.tar.gz, and its .sha256 into OUT_DIR, laid out as
# the Linux archives, with Eigen 3.4.0 inside (a Mac has no system copy). Then
# unpack it elsewhere and build and run programs against the unpacked copy.
#
#   bash scripts/build_prebuilt_macos.sh TAG VERSION OUT_DIR
#
# release.yml runs it for a release, and the check of the Mac guide runs it to
# have an archive before one is released.
set -euo pipefail
export LC_ALL=C

fail() {
    printf 'prebuilt-macos: %s\n' "$*" >&2
    exit 1
}

[[ $# == 3 ]] || fail "usage: build_prebuilt_macos.sh TAG VERSION OUT_DIR"
tag=$1
version=$2
out=$3
[[ "${tag}" =~ ^v[0-9]+\.[0-9]+\.[0-9]+(-rc\.[1-9][0-9]*)?$ ]] || fail "invalid tag ${tag}"
[[ "$(uname -s)" == Darwin && "$(uname -m)" == arm64 ]] || fail "this builds on a Mac with Apple silicon"

# The library reads numbers with std::from_chars, which Apple's C++ library
# offers from macOS 26.
oldest=26.0
root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
base="pineforge-${tag}-macos-arm64"
mkdir -p "${out}"
out="$(cd "${out}" && pwd)"
work="$(mktemp -d)"
trap 'rm -rf "${work}"' EXIT
stage="${work}/${base}"

# FILE: the version identity is the VERSION file exactly. Eigen is the pinned
# copy the configure step fetches, whatever this machine has installed.
cmake -S "${root}" -B "${work}/build" \
    -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_OSX_ARCHITECTURES=arm64 \
    -DCMAKE_OSX_DEPLOYMENT_TARGET="${oldest}" \
    -DCMAKE_DISABLE_FIND_PACKAGE_Eigen3=ON \
    -DPINEFORGE_BUILD_TESTS=OFF \
    -DPINEFORGE_BUILD_TUTORIAL=OFF \
    -DPINEFORGE_VERSION_SOURCE=FILE \
    -DCMAKE_INSTALL_PREFIX="${stage}"
cmake --build "${work}/build" -j "$(getconf _NPROCESSORS_ONLN)"
cmake --install "${work}/build"
python3 "${root}/scripts/release_version.py" check-install --prefix "${stage}" --expect "${version}"
cp "${root}/LICENSE" "${root}/NOTICE" "${root}/VERSION" "${stage}/"
# No AppleDouble files for extended attributes in the archive.
COPYFILE_DISABLE=1 tar -czf "${out}/${base}.tar.gz" -C "${work}" "${base}"
(cd "${out}" && shasum -a 256 "${base}.tar.gz" > "${base}.tar.gz.sha256")

# Use the archive as somebody who downloaded it would: nothing of the build is
# left to stand in for a file the archive lacks.
rm -rf "${work}/build" "${stage}"
check="${work}/check"
mkdir "${check}"
(cd "${out}" && shasum -a 256 -c "${base}.tar.gz.sha256")
tar -xzf "${out}/${base}.tar.gz" -C "${check}"
prefix="${check}/${base}"
for file in include/pineforge/pineforge.h include/pineforge/version.h include/eigen3/Eigen/Core \
    lib/libpineforge.a lib/libpineforge_kernel.a lib/cmake/PineForge/PineForgeConfig.cmake \
    LICENSE NOTICE VERSION; do
    [[ -s "${prefix}/${file}" ]] || fail "the archive lacks ${file}"
done
[[ "$(lipo -archs "${prefix}/lib/libpineforge.a")" == arm64 ]] || fail "the library is not for arm64"
c++ -std=c++17 -O2 -ffp-contract=off "-mmacosx-version-min=${oldest}" \
    -I"${prefix}/include" -I"${prefix}/include/eigen3" \
    "${root}/examples/native/hello_kernel.cpp" \
    -Wl,-force_load,"${prefix}/lib/libpineforge.a" -o "${check}/hello_kernel"
"${check}/hello_kernel"
cmake -S "${root}/cmake/smoke_consumer" -B "${check}/consumer" \
    -DCMAKE_PREFIX_PATH="${prefix}" -DCMAKE_OSX_DEPLOYMENT_TARGET="${oldest}"
cmake --build "${check}/consumer"
"${check}/consumer/smoke_version"

if [[ -n "${GITHUB_OUTPUT:-}" ]]; then
    digest="$(cd "${out}" && shasum -a 256 "${base}.tar.gz")"
    {
        echo "digest=${digest%% *}"
        echo "tarball=${base}.tar.gz"
        echo "sha256=${base}.tar.gz.sha256"
    } >> "${GITHUB_OUTPUT}"
fi
printf 'prebuilt-macos: %s\n' "${out}/${base}.tar.gz"
