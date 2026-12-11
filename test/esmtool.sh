#!/bin/sh
# The ES module no-throw scanner gate (S5 U5). `make check` runs it from the
# repo root. It needs node on PATH (`node --check`).
set -eu
fail=0
checked=0
tmp=$(mktemp -d "${TMPDIR:-/tmp}/trustee-esmtool.XXXXXX")
trap 'rm -rf "$tmp"' EXIT HUP INT TERM

# Valid fixtures: build/esmtool must exit 0 with no output, and node must
# parse each fixture as an ES module.
while read -r name; do
  [ -n "$name" ] || continue
  checked=$((checked + 1))
  status=0
  got=$(build/esmtool "test/esm/ok/$name.mjs" 2>&1) || status=$?
  if [ "$status" -ne 0 ] || [ -n "$got" ]; then
    echo "FAIL esmtool ok $name: want exit 0 and no output, got exit $status: $got"
    fail=$((fail + 1))
    continue
  fi
  if ! node --check "test/esm/ok/$name.mjs" 2>"$tmp/$name.err"; then
    echo "FAIL esmtool ok $name: node --check failed: $(head -n 1 "$tmp/$name.err")"
    fail=$((fail + 1))
  fi
done < test/esm/ok/list.txt

# Bad fixtures: each line of test/esm/bad/expect.txt is `NAME MESSAGE`.
# build/esmtool must exit 1 and print `esmtool: test/esm/bad/NAME.mjs: MESSAGE`.
while read -r name msg; do
  [ -n "$name" ] || continue
  checked=$((checked + 1))
  status=0
  got=$(build/esmtool "test/esm/bad/$name.mjs" 2>&1) || status=$?
  want="esmtool: test/esm/bad/$name.mjs: $msg"
  if [ "$status" -ne 1 ] || [ "$got" != "$want" ]; then
    echo "FAIL esmtool bad $name: want exit 1 and $msg, got exit $status: $got"
    fail=$((fail + 1))
  fi
done < test/esm/bad/expect.txt

# Token table growth: a module with more than 1,048,576 tokens must pass.
checked=$((checked + 1))
{
  echo 'export const big = ['
  yes '0n,' | head -n 600000
  echo '0n];'
} >"$tmp/big.mjs"
status=0
got=$(build/esmtool "$tmp/big.mjs" 2>&1) || status=$?
if [ "$status" -ne 0 ] || [ -n "$got" ]; then
  echo "FAIL esmtool big: want exit 0 and no output, got exit $status: $got"
  fail=$((fail + 1))
fi

# Size cap: a file of 32 MiB + 1 byte must exit 1 with the size message.
checked=$((checked + 1))
head -c 33554433 /dev/zero >"$tmp/huge.mjs"
status=0
got=$(build/esmtool "$tmp/huge.mjs" 2>&1) || status=$?
want="esmtool: $tmp/huge.mjs: the file is larger than 32 MiB"
if [ "$status" -ne 1 ] || [ "$got" != "$want" ]; then
  echo "FAIL esmtool huge: want exit 1 and the size message, got exit $status: $got"
  fail=$((fail + 1))
fi
rm -f "$tmp/huge.mjs" "$tmp/big.mjs"

# Usage and missing-file errors must exit 2.
checked=$((checked + 1))
status=0
build/esmtool >/dev/null 2>&1 || status=$?
if [ "$status" -ne 2 ]; then
  echo "FAIL esmtool usage: want exit 2, got exit $status"
  fail=$((fail + 1))
fi

checked=$((checked + 1))
status=0
build/esmtool "$tmp/missing.mjs" >/dev/null 2>&1 || status=$?
if [ "$status" -ne 2 ]; then
  echo "FAIL esmtool missing: want exit 2, got exit $status"
  fail=$((fail + 1))
fi

echo "esmtool: $checked checked"
echo "esmtool gate: $fail failures"
[ "$fail" -eq 0 ]
