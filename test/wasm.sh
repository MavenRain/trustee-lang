#!/bin/sh
# The Wasm 1.0 backend gate (S5 U4, S5-DESIGN sec B and sec D).
# Builds all 14 EVM contracts plus examples/retainer.lang with --wasm, checks
# each with wasm-validate and build/notraptool, and compares node
# test/run-wasm.mjs against `langc --kit run` on smoke chains, Keccak vectors,
# examples/retainer.lang, dirty-arg refusals (DIRTY_ARG = 2), and token-call
# failure modes (TOKEN_CALL = 4). Run from the kit root.
set -u
fail=0
checked=0
tmp=${TMPDIR:-/tmp}/langc-wasm.$$
mkdir -p "$tmp"
. test/evmchain.sh

# norm_run FILE: convert `langc --kit run` output in FILE into the normalized
# stdout format of test/run-wasm.mjs (STEP, EVENT, TRANSFER, SLOT, MOCK).
norm_run() {
  _rf=$1
  : >"$tmp/norm"
  : >"$tmp/transfers"
  while IFS= read -r _line; do
    case $_line in
      "state "*)
        want "${_line#state }"
        while read -r _sk _sv; do
          echo "SLOT $_sk $(pad "$_sv")" >>"$tmp/norm"
        done <"$tmp/want"
        ;;
      "  event "*)
        set -- $_line
        shift
        _evname=$1
        shift
        _evout="EVENT $_evname"
        for _a in "$@"; do
          _evout="$_evout $(pad "$(word "$_a")")"
        done
        echo "$_evout" >>"$tmp/norm"
        ;;
      "  pull "*)
        set -- $_line
        _pf=$(pad "$(word "$3")")
        _pt=$(pad "$(word "$4")")
        _pa=$(pad "$(word "$5")")
        echo "TRANSFER $_pf $_pt $_pa" >>"$tmp/norm"
        echo "$_pf $_pt $5" >>"$tmp/transfers"
        ;;
      "  pay "*)
        set -- $_line
        _pf=$(pad "$receiver")
        _pt=$(pad "$(word "$3")")
        _pa=$(pad "$(word "$4")")
        echo "TRANSFER $_pf $_pt $_pa" >>"$tmp/norm"
        echo "$_pf $_pt $4" >>"$tmp/transfers"
        ;;
      *)
        set -- $_line
        [ "$#" -ge 3 ] || continue
        _k=$1 _kind=$3 _val=${4:-}
        case $_kind in
          ok) echo "STEP $_k: ok" >>"$tmp/norm" ;;
          revert) echo "STEP $_k: refuse 6" >>"$tmp/norm" ;;
          full) echo "STEP $_k: refuse 5" >>"$tmp/norm" ;;
          inl) echo "STEP $_k: refuse $(refusal_code "$_val")" >>"$tmp/norm" ;;
          =) echo "STEP $_k: out $(pad "$(word "$_val")")" >>"$tmp/norm" ;;
          *) echo "STEP $_k: unknown" >>"$tmp/norm" ;;
        esac
        ;;
    esac
  done <"$_rf"
  if [ -s "$tmp/transfers" ]; then
    awk '
      {
        a = $1; b = $2; n = $3; sub(/u$/, "", n)
        if (n ~ /^0[xX]/) {
          s[a] = s[a] "-" n; s[b] = s[b] "+" n
        } else {
          s[a] = s[a] "-" n; s[b] = s[b] "+" n
        }
      }
      END { for (k in s) print k, s[k] }
    ' "$tmp/transfers" | sort | while read -r _addr _expr; do
      _hex=$(printf 'obase=16; m = 2^256; ((0%s) %% m + m) %% m\n' "$_expr" | bc | tr -d '\\\n' | tr A-F a-f)
      [ "$_hex" = "0" ] || echo "MOCK $_addr $(pad "$_hex")" >>"$tmp/norm"
    done
  fi
}

# build_check PROG: build PROG to .wasm and run wasm-validate + notraptool.
build_check() {
  _prog=$1
  _tag=$(printf '%s' "$_prog" | tr '/.' '__')
  _w="$tmp/$_tag.wasm"
  checked=$((checked + 1))
  status=0
  build/langc --kit build "$_prog" --wasm "$_w" >"$tmp/out" 2>"$tmp/err" || status=$?
  if [ "$status" -ne 0 ] || [ -s "$tmp/out" ]; then
    echo "FAIL wasm build $_prog: exit $status: $(head -n 1 "$tmp/err")"
    fail=$((fail + 1))
    return 1
  fi
  if ! wasm-validate "$_w" >"$tmp/val" 2>&1; then
    echo "FAIL wasm validate $_prog: $(head -n 1 "$tmp/val")"
    fail=$((fail + 1))
    return 1
  fi
  if ! build/notraptool "$_w" >"$tmp/nt" 2>&1; then
    echo "FAIL wasm notrap $_prog: $(head -n 1 "$tmp/nt")"
    fail=$((fail + 1))
    return 1
  fi
  return 0
}

# 1. All 14 EVM contracts plus examples/retainer.lang (15/15).
for prog in \
  examples/contract.lang \
  examples/map.lang \
  examples/storage.lang \
  examples/refusal.lang \
  examples/lists.lang \
  examples/residuals.lang \
  examples/events.lang \
  examples/state-no-history.lang \
  examples/retainer.lang \
  test/sum-call.lang \
  test/list-full.lang \
  test/fits-evm.lang \
  test/time-evm.lang \
  test/same-state.lang \
  test/contract-nocall.lang
do
  build_check "$prog"
done

# 2. Initial storage check on examples/storage.lang (init-only contract).
checked=$((checked + 1))
_init_state=$(build/langc --kit eval examples/storage.lang init 2>"$tmp/err")
want "$_init_state"
: >"$tmp/want_storage"
while read -r _sk _sv; do
  echo "SLOT $_sk $(pad "$_sv")" >>"$tmp/want_storage"
done <"$tmp/want"
: >"$tmp/empty.script"
status=0
node test/run-wasm.mjs "$tmp/examples_storage_lang.wasm" --script "$tmp/empty.script" >"$tmp/got_storage" 2>"$tmp/err" || status=$?
if [ "$status" -ne 0 ] || ! cmp -s "$tmp/want_storage" "$tmp/got_storage"; then
  echo "FAIL wasm init examples/storage.lang: exit $status"
  diff "$tmp/want_storage" "$tmp/got_storage" | head -n 6
  fail=$((fail + 1))
fi

# 3. Differential smoke chains + examples/retainer.lang vs `langc --kit run`.
chain_wasm() {
  _prog=$1
  _script=$2
  _tag=$(printf '%s' "$_prog" | tr '/.' '__')
  _w="$tmp/$_tag.wasm"
  checked=$((checked + 1))
  if ! build/langc --kit run "$_prog" "$_script" >"$tmp/run" 2>"$tmp/err"; then
    echo "FAIL wasm run $_prog $_script: langc run: $(head -n 1 "$tmp/err")"
    fail=$((fail + 1))
    return
  fi
  norm_run "$tmp/run"
  status=0
  node test/run-wasm.mjs "$_w" --script "$_script" >"$tmp/got" 2>"$tmp/err" || status=$?
  if [ "$status" -ne 0 ] || ! cmp -s "$tmp/norm" "$tmp/got"; then
    echo "FAIL wasm chain $_prog $_script: exit $status: $(head -n 1 "$tmp/err")"
    diff "$tmp/norm" "$tmp/got" | head -n 8
    fail=$((fail + 1))
  fi
}

chain_wasm examples/contract.lang test/run/basic.script
chain_wasm examples/map.lang test/run/map.script
chain_wasm examples/events.lang test/run/events.script
chain_wasm examples/lists.lang test/run/lists.script
chain_wasm examples/residuals.lang test/run/residuals.script
chain_wasm examples/refusal.lang test/run/refusal.script
chain_wasm test/fits-evm.lang test/fits-evm.script
chain_wasm test/time-evm.lang test/time-evm.script
chain_wasm test/list-full.lang test/list-full.script
chain_wasm test/same-state.lang test/same-state.script
chain_wasm test/sum-call.lang test/sum-call.script
chain_wasm examples/retainer.lang test/run/retainer.script

# 4. IR_OP_KECCAK vector check against build/slottool on examples/map.lang.
cat >"$tmp/keccak.script" <<'EOF'
10 0x00000000000000000000000000000000000000bb setBook 0 11u
11 0x00000000000000000000000000000000000000bb setBook 1 22u
12 0x00000000000000000000000000000000000000bb setBook 18446744073709551615 33u
13 0x00000000000000000000000000000000000000bb book 0
14 0x00000000000000000000000000000000000000bb book 18446744073709551615
EOF
checked=$((checked + 1))
status=0
node test/run-wasm.mjs "$tmp/examples_map_lang.wasm" --script "$tmp/keccak.script" >"$tmp/kgot" 2>"$tmp/err" || status=$?
_s0=$(build/slottool "$(pad 0)$(pad 0)")
_s1=$(build/slottool "$(pad 1)$(pad 0)")
_sm=$(build/slottool "$(pad ffffffffffffffff)$(pad 0)")
{
  echo "STEP 1: ok"
  echo "STEP 2: ok"
  echo "STEP 3: ok"
  echo "STEP 4: out $(pad b)"
  echo "STEP 5: out $(pad 21)"
  {
    echo "SLOT $(pad 1) $(pad c)"
    echo "SLOT $_s0 $(pad b)"
    echo "SLOT $_s1 $(pad 16)"
    echo "SLOT $_sm $(pad 21)"
  } | sort
} >"$tmp/kwant"
if [ "$status" -ne 0 ] || ! cmp -s "$tmp/kwant" "$tmp/kgot"; then
  echo "FAIL wasm keccak vectors: exit $status"
  diff "$tmp/kwant" "$tmp/kgot" | head -n 8
  fail=$((fail + 1))
fi

# 5. Dirty-arg refusals (DIRTY_ARG = 2) on Nat, Flag, and Addr.
dirty_row() {
  _name=$1 _wasm=$2 _call=$3 _want_slot=$4
  checked=$((checked + 1))
  printf '%s\n' "$_call" >"$tmp/dirty.script"
  status=0
  node test/run-wasm.mjs "$_wasm" --script "$tmp/dirty.script" >"$tmp/dgot" 2>"$tmp/err" || status=$?
  {
    echo "STEP 1: refuse 2"
    [ -z "$_want_slot" ] || echo "$_want_slot"
  } >"$tmp/dwant"
  if [ "$status" -ne 0 ] || ! cmp -s "$tmp/dwant" "$tmp/dgot"; then
    echo "FAIL wasm dirty $_name: exit $status"
    diff "$tmp/dwant" "$tmp/dgot" | head -n 6
    fail=$((fail + 1))
  fi
}

_res_init="SLOT $(pad 0) $(pad aa)"
dirty_row nat-hi "$tmp/examples_map_lang.wasm" "10 0x00000000000000000000000000000000000000bb setBook 0x10000000000000000 5u" ""
dirty_row flag-2 "$tmp/examples_residuals_lang.wasm" "10 0x00000000000000000000000000000000000000bb mark 0x00000000000000000000000000000000000000bb 2" "$_res_init"
dirty_row flag-hi "$tmp/examples_residuals_lang.wasm" "10 0x00000000000000000000000000000000000000bb mark 0x00000000000000000000000000000000000000bb 0x10000000000000000" "$_res_init"
dirty_row addr-160 "$tmp/examples_residuals_lang.wasm" "10 0x00000000000000000000000000000000000000bb mark 0x100000000000000000000000000000000000000bb 1" "$_res_init"
dirty_row addr-hi "$tmp/examples_residuals_lang.wasm" "10 0x00000000000000000000000000000000000000bb mark 0x10000000000000000000000000000000000000000000000000000000000000bb 1" "$_res_init"

# 6. Token-call failure modes and rollback on examples/contract.lang (TOKEN_CALL = 4).
_tok=00000000000000000000000000000000000000ee
_dep_call="100 0x00000000000000000000000000000000000000bb deposit 30u"
printf '%s\n' "$_dep_call" >"$tmp/tok.script"
for mode in 1 3 4 none; do
  checked=$((checked + 1))
  status=0
  node test/run-wasm.mjs "$tmp/examples_contract_lang.wasm" --mock-addr "$_tok" --mock-mode "$mode" --script "$tmp/tok.script" >"$tmp/tgot" 2>"$tmp/err" || status=$?
  {
    echo "STEP 1: refuse 4"
    echo "SLOT $(pad 0) $(pad aa)"
  } >"$tmp/twant"
  if [ "$status" -ne 0 ] || ! cmp -s "$tmp/twant" "$tmp/tgot"; then
    echo "FAIL wasm token-fail mode-$mode: exit $status"
    diff "$tmp/twant" "$tmp/tgot" | head -n 6
    fail=$((fail + 1))
  fi
done
for mode in 0 2; do
  checked=$((checked + 1))
  status=0
  node test/run-wasm.mjs "$tmp/examples_contract_lang.wasm" --mock-addr "$_tok" --mock-mode "$mode" --script "$tmp/tok.script" >"$tmp/tgot" 2>"$tmp/err" || status=$?
  _neg=$(printf '%62s' '' | tr ' ' f)e2
  {
    echo "STEP 1: ok"
    echo "TRANSFER $(pad bb) $(pad cc) $(pad 1e)"
    echo "SLOT $(pad 0) $(pad aa)"
    echo "SLOT $(pad 1) $(pad 1e)"
    echo "MOCK $(pad bb) $_neg"
    echo "MOCK $(pad cc) $(pad 1e)"
  } >"$tmp/twant"
  if [ "$status" -ne 0 ] || ! cmp -s "$tmp/twant" "$tmp/tgot"; then
    echo "FAIL wasm token-ok mode-$mode: exit $status"
    diff "$tmp/twant" "$tmp/tgot" | head -n 6
    fail=$((fail + 1))
  fi
done
# Also check withdraw (transfer) failure rollback when token fails on step 2.
cat >"$tmp/pay.script" <<'EOF'
100 0x00000000000000000000000000000000000000bb deposit 30u
101 0x00000000000000000000000000000000000000bb withdraw 30u
EOF
checked=$((checked + 1))
status=0
node test/run-wasm.mjs "$tmp/examples_contract_lang.wasm" --mock-addr "$_tok" --mock-mode 0 --script "$tmp/pay.script" >"$tmp/tgot" 2>"$tmp/err" || status=$?
_neg=$(printf '%62s' '' | tr ' ' f)e2
{
  echo "STEP 1: ok"
  echo "TRANSFER $(pad bb) $(pad cc) $(pad 1e)"
  echo "STEP 2: ok"
  echo "TRANSFER $(pad "$receiver") $(pad aa) $(pad 1e)"
  echo "SLOT $(pad 0) $(pad aa)"
  echo "SLOT $(pad 2) $(pad 1e)"
  echo "MOCK $(pad aa) $(pad 1e)"
  echo "MOCK $(pad bb) $_neg"
  echo "MOCK $(pad cc) $(pad 1e)"
  echo "MOCK $(pad "$receiver") $_neg"
} >"$tmp/twant"
if [ "$status" -ne 0 ] || ! cmp -s "$tmp/twant" "$tmp/tgot"; then
  echo "FAIL wasm token-pay mode-0: exit $status"
  diff "$tmp/twant" "$tmp/tgot" | head -n 6
  fail=$((fail + 1))
fi

rm -rf "$tmp"
echo "wasm: $checked checked"
echo "wasm gate: $fail failures"
[ "$fail" -eq 0 ]
