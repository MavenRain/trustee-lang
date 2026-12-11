#!/bin/sh
# The Wasm no-trap scanner gate (S5 U3). `make check` runs it from the repo
# root. It needs wat2wasm and wasm-validate on PATH.
set -eu
fail=0
checked=0
tmp=$(mktemp -d "${TMPDIR:-/tmp}/trustee-notrap.XXXXXX")
trap 'rm -rf "$tmp"' EXIT HUP INT TERM

# Valid fixtures: wat2wasm, wasm-validate, and build/notraptool must exit 0
# with no output from notraptool.
while read -r name; do
  [ -n "$name" ] || continue
  checked=$((checked + 1))
  if ! wat2wasm "test/notrap/ok/$name.wat" -o "$tmp/$name.wasm" 2>"$tmp/$name.err"; then
    echo "FAIL notrap ok $name: wat2wasm failed: $(head -n 1 "$tmp/$name.err")"
    fail=$((fail + 1))
    continue
  fi
  if ! wasm-validate "$tmp/$name.wasm" 2>"$tmp/$name.err"; then
    echo "FAIL notrap ok $name: wasm-validate failed: $(head -n 1 "$tmp/$name.err")"
    fail=$((fail + 1))
    continue
  fi
  status=0
  got=$(build/notraptool "$tmp/$name.wasm" 2>&1) || status=$?
  if [ "$status" -ne 0 ] || [ -n "$got" ]; then
    echo "FAIL notrap ok $name: want exit 0 and no output, got exit $status: $got"
    fail=$((fail + 1))
  fi
done < test/notrap/ok/list.txt

# Bad fixtures: wat2wasm compiles each fixture and build/notraptool must exit
# 1 with `notraptool: FILE: REASON`.
while read -r name msg; do
  [ -n "$name" ] || continue
  checked=$((checked + 1))
  if ! wat2wasm "test/notrap/bad/$name.wat" -o "$tmp/$name.wasm" 2>"$tmp/$name.err"; then
    echo "FAIL notrap bad $name: wat2wasm failed: $(head -n 1 "$tmp/$name.err")"
    fail=$((fail + 1))
    continue
  fi
  status=0
  got=$(build/notraptool "$tmp/$name.wasm" 2>&1) || status=$?
  want="notraptool: $tmp/$name.wasm: $msg"
  if [ "$status" -ne 1 ] || [ "$got" != "$want" ]; then
    echo "FAIL notrap bad $name: want exit 1 and $msg, got exit $status: $got"
    fail=$((fail + 1))
  fi
done < test/notrap/bad/expect.txt

# Usage and missing-file errors must exit 2.
checked=$((checked + 1))
status=0
build/notraptool >/dev/null 2>&1 || status=$?
if [ "$status" -ne 2 ]; then
  echo "FAIL notrap usage: want exit 2, got exit $status"
  fail=$((fail + 1))
fi

checked=$((checked + 1))
status=0
build/notraptool "$tmp/missing.wasm" >/dev/null 2>&1 || status=$?
if [ "$status" -ne 2 ]; then
  echo "FAIL notrap missing: want exit 2, got exit $status"
  fail=$((fail + 1))
fi

echo "notrap: $checked checked"
echo "notrap gate: $fail failures"
[ "$fail" -eq 0 ]
