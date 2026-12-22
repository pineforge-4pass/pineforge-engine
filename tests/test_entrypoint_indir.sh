#!/usr/bin/env bash
# Verifies entrypoint honors PINEFORGE_IN_DIR and uses a per-run work dir
# (no fixed /tmp/strategy.* collisions). Stubs g++, codegen and the runner so it needs
# no real toolchain — it only exercises the path/work-dir logic of the script.
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
ENTRY="$HERE/../docker/entrypoint.sh"

work="$(mktemp -d)"
trap 'rm -rf "$work"' EXIT

# Fake prefix + toolchain. g++ writes the .so it is told to (-o arg);
# The installed runner prints a sentinel JSON. Put the compiler first on PATH.
mkdir -p "$work/bin" "$work/prefix/bin" "$work/prefix/lib" "$work/prefix/include" \
    "$work/packages/pineforge_codegen"
: > "$work/packages/pineforge_codegen/__init__.py"
cat > "$work/packages/pineforge_codegen/cpp_allowlist.py" <<'PY'
def check_generated_cpp(text):
    return [] if text == "int main(){}\n" else [object()]
PY
cat > "$work/bin/g++" <<'SH'
#!/usr/bin/env bash
out=""; prev=""
for a in "$@"; do [ "$prev" = "-o" ] && out="$a"; prev="$a"; done
: > "$out"
SH
cat > "$work/prefix/bin/pineforge-run" <<'SH'
#!/usr/bin/env bash
printf '%s\n' '{"ok": true, "marker": "indir"}'
SH
: > "$work/prefix/lib/libpineforge.a"
chmod +x "$work/bin/g++" "$work/prefix/bin/pineforge-run"

# A custom input dir (NOT /in) with a pre-transpiled cpp + csv.
indir="$work/indir"; mkdir -p "$indir"
echo "int main(){}" > "$indir/strategy.cpp"
echo "timestamp,open,high,low,close,volume" > "$indir/ohlcv.csv"

out="$(PATH="$work/bin:$PATH" \
     PYTHONPATH="$work/packages" \
     PINEFORGE_PREFIX="$work/prefix" \
     PINEFORGE_IN_DIR="$indir" \
     PINEFORGE_ALLOW_UNATTESTED_CPP=1 \
     bash "$ENTRY")"

echo "$out" | grep -q '"marker": "indir"' || { echo "FAIL: did not run from PINEFORGE_IN_DIR"; exit 1; }
# Fixed legacy paths must NOT have been created by the run.
[ ! -e /tmp/strategy.so ] || { echo "FAIL: wrote fixed /tmp/strategy.so"; exit 1; }
echo "PASS"
