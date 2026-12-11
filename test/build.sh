#!/bin/sh
# The build gate (kit slice K4a). `make check` runs it from the kit directory
# after test/asm.sh. It needs evm (go-ethereum), bc and build/slottool.
set -eu
fail=0
checks=0
builds=0
refused=0
tmp=${TMPDIR:-/tmp}/langc-build.$$
mkdir -p "$tmp"

# The storage helpers hexnorm, word, pad, put, list and map are the chain
# helpers of test/evm.sh (O-c2-1). put writes the rows to $tmp/want.rows.
. test/evmchain.sh

# For each example with a state, `langc build` and `evm run --create --dump`
# must give the storage of `langc eval PROG init` (the reference evaluator).
for prog in examples/contract.lang examples/map.lang examples/storage.lang examples/refusal.lang; do
  builds=$((builds + 1))
  checks=$((checks + 1))
  : >"$tmp/want.rows"
  build/langc --kit eval "$prog" init | awk '{
    s = $0; sub(/^makeState /, "", s); d = 0; a = ""
    for (i = 1; i <= length(s); i++) {
      c = substr(s, i, 1)
      if (c == "(" || c == "[") d++
      if (c == ")" || c == "]") d--
      if (c == " " && d == 0) { print a; a = "" } else a = a c
    }
    if (a != "") print a
  }' >"$tmp/args"
  n=0
  while IFS= read -r arg; do
    slot=$(pad "$(printf '%x' "$n")")
    case $arg in
      "(cons "*|nil) list "$slot" "$arg" ;;
      "(mapOf "*) map "$slot" "$arg" ;;
      *) put "$slot" "$(word "$arg")" ;;
    esac
    n=$((n + 1))
  done <"$tmp/args"
  status=0
  hex=$(build/langc --kit build "$prog" 2>"$tmp/err") || status=$?
  evm run --create --dump --code "$hex" 2>/dev/null >"$tmp/dump" || status=$?
  awk -F'"' 'NF >= 5 && length($2) == 66 && substr($2, 1, 2) == "0x" { print substr($2, 3), $4 }' "$tmp/dump" >"$tmp/rows"
  : >"$tmp/got"
  while read -r key value; do
    echo "$key $(hexnorm "$value")" >>"$tmp/got"
  done <"$tmp/rows"
  sort "$tmp/want.rows" >"$tmp/want.sorted"
  sort "$tmp/got" >"$tmp/got.sorted"
  if [ "$status" -ne 0 ] || ! cmp -s "$tmp/want.sorted" "$tmp/got.sorted"; then
    echo "FAIL build $prog: exit $status: $(head -n 1 "$tmp/err")"
    diff "$tmp/want.sorted" "$tmp/got.sorted" | head -n 6
    fail=$((fail + 1))
  fi
done

# A program with no entry (slice K4b, C-K4b-1, S4 U4): the dispatcher head
# (CALLVALUE, CALLDATASIZE < 4, selector, UNKNOWN_SELECTOR) and the shared
# Refusal(uint256) REVERT block at 0x1b.
head=3460019061001b5750600436105f9061001b57505f3560e01c60035b63f9f116ec60e01b5f5260045260245ffd
checks=$((checks + 1))
if [ "$(build/langc --kit build examples/storage.lang --runtime)" != "$head" ]; then
  echo "FAIL build --runtime: want $head"
  fail=$((fail + 1))
fi

# For each row `FILE CODE` of test/lower/expect.txt, `langc build test/lower/FILE`
# must exit 1, print nothing on stdout and print `langc: CODE: ...` on stderr.
while read -r file code; do
  refused=$((refused + 1))
  checks=$((checks + 1))
  status=0
  build/langc --kit build "test/lower/$file" >"$tmp/out" 2>"$tmp/err" || status=$?
  case "$status:$(head -n 1 "$tmp/err")" in
    "1:langc: $code: "*) [ ! -s "$tmp/out" ] || { echo "FAIL lower $file: output on stdout"; fail=$((fail + 1)); } ;;
    *) echo "FAIL lower $file: want exit 1 and $code, got exit $status: $(head -n 1 "$tmp/err")"; fail=$((fail + 1)) ;;
  esac
done <test/lower/expect.txt

# expect NAME WANT GOT: one build-output check.
expect() {
  checks=$((checks + 1))
  [ "$2" = "$3" ] || { echo "FAIL build output $1: want $2, got $3"; fail=$((fail + 1)); }
}

# The REFUSE_LOWER message of a List field value names the whole value (O-c11-1, O-c14-1).
status=0
build/langc --kit build test/lower/list-write.lang >/dev/null 2>"$tmp/err" || status=$?
expect 'list-write exit' 1 "$status"
expect 'list-write message' 'langc: REFUSE_LOWER: replace: K4c does not lower cons as a List field value (want cons over the old field, or nil)' "$(head -n 1 "$tmp/err")"

# The message names the whole value, not the tail of the chain: here the tail is nil (O-c15-1).
status=0
build/langc --kit build test/lower/list-nil-tail.lang >/dev/null 2>"$tmp/err" || status=$?
expect 'list-nil-tail exit' 1 "$status"
expect 'list-nil-tail message' 'langc: REFUSE_LOWER: single: K4c does not lower cons as a List field value (want cons over the old field, or nil)' "$(head -n 1 "$tmp/err")"

# `-o OUT` writes the bytes of stdout. A refused build keeps an existing OUT
# and makes no new OUT.
build/langc --kit build examples/storage.lang >"$tmp/ref.hex"
status=0
build/langc --kit build examples/storage.lang -o "$tmp/new.hex" >"$tmp/out" || status=$?
expect '-o exit' 0 "$status"
expect '-o bytes' same "$(cmp -s "$tmp/ref.hex" "$tmp/new.hex" && echo same || echo different)"
expect '-o stdout' 0 "$(wc -c <"$tmp/out" | tr -d ' ')"
cp "$tmp/ref.hex" "$tmp/existing.hex"
status=0
build/langc --kit build test/lower/option.lang -o "$tmp/existing.hex" 2>/dev/null || status=$?
expect 'refused -o exit' 1 "$status"
expect 'refused -o keeps file' same "$(cmp -s "$tmp/ref.hex" "$tmp/existing.hex" && echo same || echo different)"
rm -f "$tmp/absent.hex"
status=0
build/langc --kit build test/lower/option.lang -o "$tmp/absent.hex" 2>/dev/null || status=$?
expect 'refused new -o exit' 1 "$status"
expect 'refused new -o file' absent "$([ -e "$tmp/absent.hex" ] && echo present || echo absent)"

# S5 U2 (Q-S5-2): --evm OUT writes the bytes of -o OUT and of stdout, with
# and without --runtime, and build/evmscantool passes both. A refused --evm
# build keeps an existing OUT and makes no new OUT.
build/langc --kit build examples/contract.lang >"$tmp/c-bare.hex"
build/langc --kit build examples/contract.lang -o "$tmp/c-legacy.hex"
build/langc --kit build examples/contract.lang -o "$tmp/c-legacy.rt.hex" --runtime
status=0
build/langc --kit build examples/contract.lang --evm "$tmp/c.hex" >"$tmp/out" || status=$?
expect '--evm exit' 0 "$status"
expect '--evm bytes' same "$(cmp -s "$tmp/c-legacy.hex" "$tmp/c.hex" && echo same || echo different)"
expect '--evm bare bytes' same "$(cmp -s "$tmp/c-bare.hex" "$tmp/c.hex" && echo same || echo different)"
expect '--evm stdout' 0 "$(wc -c <"$tmp/out" | tr -d ' ')"
status=0
build/langc --kit build examples/contract.lang --evm "$tmp/c.rt.hex" --runtime || status=$?
expect '--evm --runtime exit' 0 "$status"
expect '--evm --runtime bytes' same "$(cmp -s "$tmp/c-legacy.rt.hex" "$tmp/c.rt.hex" && echo same || echo different)"
status=0
build/evmscantool "$tmp/c.rt.hex" "$tmp/c.hex" >"$tmp/scan.out" 2>&1 || status=$?
expect '--evm evmscan' 0 "$status"
cp "$tmp/ref.hex" "$tmp/existing.hex"
status=0
build/langc --kit build test/lower/option.lang --evm "$tmp/existing.hex" 2>/dev/null || status=$?
expect 'refused --evm exit' 1 "$status"
expect 'refused --evm keeps file' same "$(cmp -s "$tmp/ref.hex" "$tmp/existing.hex" && echo same || echo different)"
rm -f "$tmp/absent.hex"
status=0
build/langc --kit build test/lower/option.lang --evm "$tmp/absent.hex" 2>/dev/null || status=$?
expect 'refused new --evm exit' 1 "$status"
expect 'refused new --evm file' absent "$([ -e "$tmp/absent.hex" ] && echo present || echo absent)"

# S5 U4/U6: --wasm OUT and --esm OUT write validated modules; a refused build
# keeps an existing OUT and makes no new OUT.
rm -f "$tmp/c.wasm"
status=0
build/langc --kit build examples/contract.lang --wasm "$tmp/c.wasm" >"$tmp/out" 2>"$tmp/err" || status=$?
expect '--wasm exit' 0 "$status"
expect '--wasm stdout' 0 "$(wc -c <"$tmp/out" | tr -d ' ')"
status=0
wasm-validate "$tmp/c.wasm" >"$tmp/scan.out" 2>&1 || status=$?
expect '--wasm validate' 0 "$status"
status=0
build/notraptool "$tmp/c.wasm" >"$tmp/scan.out" 2>&1 || status=$?
expect '--wasm notrap' 0 "$status"
cp "$tmp/c.wasm" "$tmp/existing.wasm"
status=0
build/langc --kit build test/lower/option.lang --wasm "$tmp/existing.wasm" >/dev/null 2>"$tmp/err" || status=$?
expect '--wasm lowering exit' 1 "$status"
expect '--wasm lowering code' "$(awk '$1 == "option.lang" { print $2 }' test/lower/expect.txt)" "$(head -n 1 "$tmp/err" | awk -F': ' '{ print $2 }')"
expect '--wasm refused keeps file' same "$(cmp -s "$tmp/c.wasm" "$tmp/existing.wasm" && echo same || echo different)"
rm -f "$tmp/absent.wasm"
status=0
build/langc --kit build test/lower/option.lang --wasm "$tmp/absent.wasm" >/dev/null 2>"$tmp/err" || status=$?
expect '--wasm refused new file' absent "$([ -e "$tmp/absent.wasm" ] && echo present || echo absent)"

rm -f "$tmp/c.mjs"
status=0
build/langc --kit build examples/contract.lang --esm "$tmp/c.mjs" >"$tmp/out" 2>"$tmp/err" || status=$?
expect '--esm exit' 0 "$status"
expect '--esm stdout' 0 "$(wc -c <"$tmp/out" | tr -d ' ')"
status=0
build/esmtool "$tmp/c.mjs" >"$tmp/scan.out" 2>&1 || status=$?
expect '--esm esmtool' 0 "$status"
status=0
node --check "$tmp/c.mjs" >"$tmp/scan.out" 2>&1 || status=$?
expect '--esm node check' 0 "$status"
cp "$tmp/c.mjs" "$tmp/existing.mjs"
status=0
build/langc --kit build test/lower/option.lang --esm "$tmp/existing.mjs" >/dev/null 2>"$tmp/err" || status=$?
expect '--esm lowering exit' 1 "$status"
expect '--esm lowering code' "$(awk '$1 == "option.lang" { print $2 }' test/lower/expect.txt)" "$(head -n 1 "$tmp/err" | awk -F': ' '{ print $2 }')"
expect '--esm refused keeps file' same "$(cmp -s "$tmp/c.mjs" "$tmp/existing.mjs" && echo same || echo different)"
rm -f "$tmp/absent.mjs"
status=0
build/langc --kit build test/lower/option.lang --esm "$tmp/absent.mjs" >/dev/null 2>"$tmp/err" || status=$?
expect '--esm refused new file' absent "$([ -e "$tmp/absent.mjs" ] && echo present || echo absent)"

# usage_row NAME ARGS...: `langc build examples/contract.lang ARGS` is USAGE
# (exit 2) and makes no OUT (Q-S5-2).
usage_row() {
  name=$1
  shift
  rm -f "$tmp/u1.out" "$tmp/u2.out"
  status=0
  build/langc --kit build examples/contract.lang "$@" >"$tmp/out" 2>"$tmp/err" || status=$?
  expect "usage $name exit" 2 "$status"
  expect "usage $name code" USAGE "$(head -n 1 "$tmp/err" | awk -F': ' '{ print $2 }')"
  expect "usage $name files" absent "$([ -e "$tmp/u1.out" ] || [ -e "$tmp/u2.out" ] && echo present || echo absent)"
}
usage_row 'evm wasm' --evm "$tmp/u1.out" --wasm "$tmp/u2.out"
usage_row 'evm esm' --evm "$tmp/u1.out" --esm "$tmp/u2.out"
usage_row 'wasm esm' --wasm "$tmp/u1.out" --esm "$tmp/u2.out"
usage_row 'o evm' -o "$tmp/u1.out" --evm "$tmp/u2.out"
usage_row 'o wasm' -o "$tmp/u1.out" --wasm "$tmp/u2.out"
usage_row 'o esm' -o "$tmp/u1.out" --esm "$tmp/u2.out"
usage_row 'evm evm' --evm "$tmp/u1.out" --evm "$tmp/u2.out"
usage_row 'o o' -o "$tmp/u1.out" -o "$tmp/u2.out"
usage_row 'wasm runtime' --wasm "$tmp/u1.out" --runtime
usage_row 'runtime esm' --runtime --esm "$tmp/u1.out"
usage_row 'native' --native "$tmp/u1.out"
usage_row 'native bare' --native
usage_row 'c99' --c99 "$tmp/u1.out"
usage_row 'evm no out' --evm
usage_row 'wasm no out' --wasm
usage_row 'esm no out' --esm
usage_row 'o no out' -o
usage_row 'evm flag as out' --evm --runtime

# A failed write to stdout (a read-only descriptor) is IO_WRITE, exit 2.
status=0
build/langc --kit build examples/storage.lang 1<"$tmp/ref.hex" 2>"$tmp/err" || status=$?
expect 'stdout write exit' 2 "$status"
case $(head -n 1 "$tmp/err") in
  "langc: IO_WRITE: -: stdout: "*) expect 'stdout write code' IO_WRITE IO_WRITE ;;
  *) expect 'stdout write code' IO_WRITE "$(head -n 1 "$tmp/err")" ;;
esac

# S4 U12 (Q-S4-11): build/evmscantool walks the runtime code and the creation
# code of each built example (exit 0) and each seeded fixture of test/scan
# (exit 1). test/scan/ok-data.hex holds 0xfe, 0xfd and both selectors inside
# PUSH32 data only: the walk skips PUSH data, so it passes.
scans=0
for prog in examples/contract.lang examples/map.lang examples/storage.lang examples/refusal.lang examples/lists.lang examples/residuals.lang examples/events.lang examples/state-no-history.lang test/sum-call.lang test/list-full.lang test/fits-evm.lang test/time-evm.lang test/same-state.lang test/contract-nocall.lang; do
  scans=$((scans + 1))
  status=0
  build/langc --kit build "$prog" --runtime >"$tmp/scan-rt.hex" 2>"$tmp/err" || status=$?
  build/langc --kit build "$prog" >"$tmp/scan-cr.hex" 2>>"$tmp/err" || status=$?
  [ "$status" -ne 0 ] || build/evmscantool "$tmp/scan-rt.hex" "$tmp/scan-cr.hex" >"$tmp/scan.out" 2>&1 || status=$?
  expect "evmscan $prog" 0 "$status"
done
for fx in invalid trap panic revert undefined truncated cancun-tload push-revert push5-panic push32-trap-right push6-trap-pad; do
  scans=$((scans + 1))
  status=0
  build/evmscantool "test/scan/bad-$fx.hex" >"$tmp/scan.out" 2>&1 || status=$?
  expect "evmscan bad-$fx" 1 "$status"
done
scans=$((scans + 1))
status=0
build/evmscantool test/scan/ok-data.hex >"$tmp/scan.out" 2>&1 || status=$?
expect 'evmscan ok-data' 0 "$status"
scans=$((scans + 1))
status=0
build/evmscantool test/scan/ok-data.hex "$tmp/scan-cr.hex" >"$tmp/scan.out" 2>&1 || status=$?
expect 'evmscan creation suffix' 1 "$status"
scans=$((scans + 1))
status=0
build/evmscantool test/scan/ok-data.hex test/scan/ok-data.hex >"$tmp/scan.out" 2>&1 || status=$?
expect 'evmscan empty creation init' 1 "$status"
scans=$((scans + 1))
status=0
printf '5b63f9f116ec60e01b5f5260045260245ffd\n' >"$tmp/pin-rt.hex"
build/evmscantool "$tmp/pin-rt.hex" test/scan/bad-init-push-revert.hex >"$tmp/scan.out" 2>&1 || status=$?
expect 'evmscan creation push-swallowed revert' 1 "$status"
echo "evmscan: $scans checked"

rm -rf "$tmp"
echo "builds: $builds checked, lower refusals: $refused checked, checks: $checks"
echo "build gate: $fail failures"
[ "$fail" -eq 0 ]
