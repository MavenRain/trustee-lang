#!/bin/sh
# The 4-way differential grid (S5 U7, S5-DESIGN sec D, Q-S5-5, Q-S5-6, Q-S5-7).
# Each row runs one call script on the columns of its kind. All columns must
# give the same normalized text (STEP, EVENT, TRANSFER, SLOT, MOCK):
#   run   `langc --kit run` (norm_run)
#   evm   `geth evm` through test/evmchain.sh (evm_norm)
#   wasm  node test/run-wasm.mjs on the --wasm module
#   esm   node test/run-esm.mjs on the --esm module
# Row kinds:
#   4   run, evm, wasm, esm.
#   3m  evm, wasm, esm. `langc run` has no model of a mock token that fails
#       (modes 1, 3, 4, none) and it has no dirty argument words, thus these
#       rows have no run column. The row gives the result that the last step
#       must have (`refuse 4` TOKEN_CALL, `refuse 2` DIRTY_ARG).
#   3r  run, wasm, esm. examples/retainer.lang has no EVM column (SPEC O19).
# MODES is `-` (no mock token) or one mock mode for each step, with `,`
# between them: 0 true and move, 1 false, 2 empty return data and move,
# 3 revert, 4 64-byte return, none no code. The last mode stays for the
# later steps. The mock token is at 0x..ee.
# The grid also scans each built target: build/evmscantool (in deploy),
# wasm-validate and build/notraptool, build/esmtool and `node --check`.
# It needs evm (go-ethereum), node, wasm-validate, bc, od, build/langc,
# build/asmtool and build/slottool. Run it from the kit root.
set -u
fail=0
checked=0
tmp=${TMPDIR:-/tmp}/langc-grid4.$$
mkdir -p "$tmp"
. test/evmchain.sh

token=00000000000000000000000000000000000000ee
user=00000000000000000000000000000000000000bb
topic=$(keccak "$(printf '%s' 'Transfer(address,address,uint256)' | od -An -tx1 | tr -d ' \n')")
build/asmtool mock >"$tmp/mock" || { echo "FAIL grid4: asmtool mock"; exit 1; }

# norm_run FILE: tmp/norm gets the normalized text of the `langc --kit run`
# output in FILE (the function of test/wasm.sh and test/esm.sh).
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

# acct ADDR: the storage rows `SLOT VALUE` of the account ADDR in tmp/dump.
acct() {
  awk -F'"' -v a="0x$1" 'NF == 3 && length($2) == 42 { p = (tolower($2) == a); next }
    p && NF >= 5 && length($2) == 66 && substr($2, 1, 2) == "0x" { print substr($2, 3), $4 }' "$tmp/dump"
}

# rows FILE TAG: the rows `SLOT VALUE` of FILE as lines `TAG SLOT VALUE` with
# 64 hex digits for each word, sorted. A zero value gives no line.
rows() {
  awk -v t="$2" '{
    v = tolower($2); sub(/^0x/, "", v); sub(/^0+/, "", v)
    if (v == "") next
    while (length(v) < 64) v = "0" v
    print t, tolower($1), v
  }' "$1" | sort
}

# mode_at MODES K: the mock mode of step K.
mode_at() { printf '%s\n' "$1" | awk -F, -v k="$2" '{ print (k <= NF ? $k : $NF) }'; }

# evm_events: the lines of tmp/gotlogs as EVENT and TRANSFER lines. The name
# of an event comes from its topic in the `langc abi --text` lines (tmp/gabi).
# A Transfer LOG3 of the mock gives a TRANSFER line.
evm_events() {
  awk -v tt="$topic" -v abi="$tmp/gabi" '
    BEGIN {
      while ((getline l < abi) > 0) {
        split(l, f, " ")
        if (f[3] == "event") { n = f[2]; sub(/\(.*/, "", n); name[substr(f[1], 3)] = n }
      }
    }
    {
      split($1, t, ",")
      if (t[1] == tt) { print "TRANSFER", t[2], t[3], $2; next }
      line = "EVENT " ((t[1] in name) ? name[t[1]] : "topic-" t[1])
      if ($2 != "-") for (i = 1; i <= length($2); i += 64) line = line " " substr($2, i, 64)
      print line
    }' "$tmp/gotlogs"
}

# mock_rows MODE: the storage of the mock as JSON members: the mode in slot 0
# (mode 0 has no row) and the balances of tmp/m.
mock_rows() {
  {
    [ "$1" = 0 ] || echo "$(pad 0) $(pad "$1")"
    cat "$tmp/m"
  } | awk '{ printf "%s\"0x%s\":\"0x%s\"", (NR > 1 ? "," : ""), $1, $2 }'
}

# evm_norm PROG CALLS MODES: tmp/col.evm gets the normalized text of the call
# lines CALLS on the EVM code of PROG. Each step puts the mock (its mode in
# slot 0, the balances of tmp/m) at the token, unless the mode is `-` or none.
evm_norm() {
  _eprog=$1 _ecalls=$2 _emodes=$3
  if ! deploy "$_eprog"; then
    echo "deploy: $(head -n 1 "$tmp/dump")" >"$tmp/col.evm"
    return 1
  fi
  : >"$tmp/col.evm"
  : >"$tmp/m"
  build/langc --kit abi "$_eprog" --text >"$tmp/gabi" 2>/dev/null || : >"$tmp/gabi"
  _en=$(awk 'END { print NR }' "$_ecalls")
  _ek=0
  while [ "$_ek" -lt "$_en" ]; do
    _ek=$((_ek + 1))
    set -- $(awk -v k="$_ek" 'NR == k' "$_ecalls")
    _enow=$1 _ecaller=$2 _ename=$3
    shift 3
    _emode=$(mode_at "$_emodes" "$_ek")
    alloc=
    case $_emode in
      -|none) ;;
      *)
        alloc=",\"0x$token\":{\"balance\":\"0x0\",\"code\":\"0x$(cat "$tmp/mock")\",\"storage\":{$(mock_rows "$_emode")}}"
        ;;
    esac
    _einput=$(input "$_eprog" "$_ename" "$@")
    if ! step "$_enow" "$_ecaller" "$_einput"; then
      echo "STEP $_ek: evm: $(head -n 1 "$tmp/dump")" >>"$tmp/col.evm"
      alloc=
      return 1
    fi
    echo "STEP $_ek: $result" >>"$tmp/col.evm"
    if logs "$_ecaller" "$_einput"; then
      evm_events >>"$tmp/col.evm"
    else
      echo "LOGS $_ek: evm --debug" >>"$tmp/col.evm"
    fi
    acct "$receiver" >"$tmp/raw"
    case $_emode in
      -|none) ;;
      *) acct "$token" | awk -v z="$(pad 0)" '$1 != z' >"$tmp/m" ;;
    esac
  done
  alloc=
  rows "$tmp/raw" SLOT >>"$tmp/col.evm"
  rows "$tmp/m" MOCK >>"$tmp/col.evm"
}

# scan PROG: tmp/TAG.wasm and tmp/TAG.mjs get the Wasm module and the ES
# module of PROG. Each must pass its scans.
scan() {
  _sprog=$1
  _stag=$(printf '%s' "$_sprog" | tr '/.' '__')
  checked=$((checked + 1))
  if ! build/langc --kit build "$_sprog" --wasm "$tmp/$_stag.wasm" >"$tmp/out" 2>"$tmp/err" ||
    ! build/langc --kit build "$_sprog" --esm "$tmp/$_stag.mjs" >>"$tmp/out" 2>>"$tmp/err" ||
    [ -s "$tmp/out" ]; then
    echo "FAIL grid4 scan $_sprog: build: $(head -n 1 "$tmp/err")"
    fail=$((fail + 1))
    return
  fi
  if ! wasm-validate "$tmp/$_stag.wasm" >"$tmp/sc" 2>&1 ||
    ! build/notraptool "$tmp/$_stag.wasm" >"$tmp/sc" 2>&1; then
    echo "FAIL grid4 scan $_sprog: wasm: $(head -n 1 "$tmp/sc")"
    fail=$((fail + 1))
    return
  fi
  if ! build/esmtool "$tmp/$_stag.mjs" >"$tmp/sc" 2>&1 || [ -s "$tmp/sc" ] ||
    ! node --check "$tmp/$_stag.mjs" >"$tmp/sc" 2>&1; then
    echo "FAIL grid4 scan $_sprog: esm: $(head -n 1 "$tmp/sc")"
    fail=$((fail + 1))
  fi
}

# agree NAME COLS...: each column file tmp/col.C of COLS must equal
# tmp/col.esm, and tmp/col.esm must have text.
agree() {
  _aname=$1
  shift
  _abad=
  [ -s "$tmp/col.esm" ] || _abad=" empty"
  for _ac in "$@"; do
    cmp -s "$tmp/col.$_ac" "$tmp/col.esm" || _abad="$_abad $_ac"
  done
  [ -z "$_abad" ] && return 0
  echo "FAIL grid4 $_aname: not equal to esm:$_abad"
  for _ac in "$@"; do
    cmp -s "$tmp/col.$_ac" "$tmp/col.esm" || {
      diff "$tmp/col.$_ac" "$tmp/col.esm" | head -n 6
      break
    }
  done
  fail=$((fail + 1))
  return 1
}

# drivers TAG CALLS MODES: tmp/col.wasm and tmp/col.esm get the output of the
# two drivers for the call lines CALLS on the modules of TAG.
drivers() {
  _dtag=$1 _dcalls=$2
  if [ "$3" = - ]; then set --; else set -- --mock-addr "$token" --mock-mode "$3"; fi
  node test/run-wasm.mjs "$tmp/$_dtag.wasm" "$@" --script "$_dcalls" >"$tmp/col.wasm" 2>"$tmp/err" ||
    echo "exit $?: $(head -n 1 "$tmp/err")" >>"$tmp/col.wasm"
  node test/run-esm.mjs "$tmp/$_dtag.mjs" "$@" --script "$_dcalls" >"$tmp/col.esm" 2>"$tmp/err" ||
    echo "exit $?: $(head -n 1 "$tmp/err")" >>"$tmp/col.esm"
}

# grid NAME PROG SCRIPT KIND MODES [LAST]: one row of the grid. LAST is the
# result that the last step must have (e.g. `refuse 4`); empty: no check.
grid() {
  _gname=$1 _gprog=$2 _gscript=$3 _gkind=$4 _gmodes=$5 _glast=${6:-}
  _gtag=$(printf '%s' "$_gprog" | tr '/.' '__')
  checked=$((checked + 1))
  awk 'NF && $1 != "--"' "$_gscript" >"$tmp/gcalls"
  _gcols=
  case $_gkind in
    4|3r)
      if ! build/langc --kit run "$_gprog" "$tmp/gcalls" >"$tmp/run" 2>"$tmp/err"; then
        echo "FAIL grid4 $_gname: langc run: $(head -n 1 "$tmp/err")"
        fail=$((fail + 1))
        return
      fi
      norm_run "$tmp/run"
      cp "$tmp/norm" "$tmp/col.run"
      _gcols=run
      ;;
  esac
  case $_gkind in
    4|3m)
      evm_norm "$_gprog" "$tmp/gcalls" "$_gmodes"
      _gcols="$_gcols evm"
      ;;
  esac
  drivers "$_gtag" "$tmp/gcalls" "$_gmodes"
  agree "$_gname" $_gcols wasm || return
  [ -n "$_glast" ] || return 0
  _ggot=$(awk '$1 == "STEP" { sub(/^STEP [0-9]+: /, ""); l = $0 } END { print l }' "$tmp/col.esm")
  [ "$_ggot" = "$_glast" ] || {
    echo "FAIL grid4 $_gname: last step: want $_glast, got $_ggot"
    fail=$((fail + 1))
  }
}

# mrow NAME PROG KIND MODES LAST CALL...: a grid row for the call lines CALL.
mrow() {
  _mname=$1 _mprog=$2 _mkind=$3 _mmodes=$4 _mlast=$5
  shift 5
  printf '%s\n' "$@" >"$tmp/mrow.script"
  grid "$_mname" "$_mprog" "$tmp/mrow.script" "$_mkind" "$_mmodes" "$_mlast"
}

# 1. The scans of the 14 EVM contracts and examples/retainer.lang (15/15).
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
  scan "$prog"
done

# 2. The 10 chains of test/evm.sh, 4-way, with no mock token.
grid nocall test/contract-nocall.lang test/run/basic.script 4 -
grid map examples/map.lang test/run/map.script 4 -
grid residuals examples/residuals.lang test/run/residuals.script 4 -
grid events examples/events.lang test/run/events.script 4 -
grid lists examples/lists.lang test/run/lists.script 4 -
grid same-state test/same-state.lang test/same-state.script 4 -
grid fits-evm test/fits-evm.lang test/fits-evm.script 4 -
grid time-evm test/time-evm.lang test/time-evm.script 4 -
grid refusal examples/refusal.lang test/run/refusal.script 4 -
grid list-full test/list-full.lang test/list-full.script 4 -

# 3. The two programs with token calls, 4-way, with the mock in mode 0, and
# examples/state-no-history.lang.
grid contract examples/contract.lang test/run/basic.script 4 0
grid sum-call test/sum-call.lang test/sum-call.script 4 0
grid state-no-history examples/state-no-history.lang test/state-no-history.script 4 -

# 4. The 21 mock rows of test/diff.sh. A pay row does the deposit with mode 0
# first, then the withdraw with the mode of the row. Modes 0 and 2 are 4-way.
# Modes 1, 3, 4 and none are 3m rows: the step must refuse with TOKEN_CALL
# (4), and the storage, the mock balances and the logs must be those from
# before the step in each column.
c=examples/contract.lang
dep="100 0x$user deposit 30u"
wd="101 0x$user withdraw 30u"
mrow pull-ok "$c" 4 0 ok "$dep"
mrow pull-false "$c" 3m 1 "refuse 4" "$dep"
mrow pull-empty "$c" 4 2 ok "$dep"
mrow pull-revert "$c" 3m 3 "refuse 4" "$dep"
mrow pull-no-code "$c" 3m none "refuse 4" "$dep"
mrow pull-wide "$c" 3m 4 "refuse 4" "$dep"
mrow pay-ok "$c" 4 0 ok "$dep" "$wd"
mrow pay-false "$c" 3m 0,1 "refuse 4" "$dep" "$wd"
mrow pay-empty "$c" 4 0,2 ok "$dep" "$wd"
mrow pay-revert "$c" 3m 0,3 "refuse 4" "$dep" "$wd"
mrow pay-no-code "$c" 3m 0,none "refuse 4" "$dep" "$wd"
mrow pay-wide "$c" 3m 0,4 "refuse 4" "$dep" "$wd"
c=test/sum-call.lang
wd="101 0x$user withdraw 5 10 30u"
mrow sum-pull-ok "$c" 4 0 ok "$dep"
mrow sum-pull-false "$c" 3m 1 "refuse 4" "$dep"
mrow sum-pull-empty "$c" 4 2 ok "$dep"
mrow sum-pull-revert "$c" 3m 3 "refuse 4" "$dep"
mrow sum-pull-no-code "$c" 3m none "refuse 4" "$dep"
mrow sum-pull-wide "$c" 3m 4 "refuse 4" "$dep"
mrow sum-pay-ok "$c" 4 0 ok "$dep" "$wd"
mrow sum-pay-revert "$c" 3m 0,3 "refuse 4" "$dep" "$wd"
mrow sum-pay-wide "$c" 3m 0,4 "refuse 4" "$dep" "$wd"

# 5. The initial storage of examples/storage.lang, 4-way: `langc eval init`,
# the storage after the EVM deploy, and __init of the two modules.
checked=$((checked + 1))
want "$(build/langc --kit eval examples/storage.lang init 2>"$tmp/err")"
rows "$tmp/want" SLOT >"$tmp/col.run"
if deploy examples/storage.lang; then
  rows "$tmp/got" SLOT >"$tmp/col.evm"
else
  echo "deploy: $(head -n 1 "$tmp/dump")" >"$tmp/col.evm"
fi
: >"$tmp/gcalls"
drivers examples_storage_lang "$tmp/gcalls" -
agree init-storage run evm wasm

# 6. Dirty argument words (DIRTY_ARG = 2) on Nat, Flag and Addr, 3m rows.
c=examples/residuals.lang
mrow dirty-nat-hi examples/map.lang 3m - "refuse 2" "10 0x$user setBook 0x10000000000000000 5u"
mrow dirty-flag-2 "$c" 3m - "refuse 2" "10 0x$user mark 0x$user 2"
mrow dirty-flag-hi "$c" 3m - "refuse 2" "10 0x$user mark 0x$user 0x10000000000000000"
mrow dirty-addr-160 "$c" 3m - "refuse 2" "10 0x$user mark 0x1$user 1"
mrow dirty-addr-hi "$c" 3m - "refuse 2" "10 0x$user mark 0x10000000000000000000000000000000000000000000000000000000000000bb 1"

# 7. examples/retainer.lang, 3r row (Q-S5-6).
grid retainer examples/retainer.lang test/run/retainer.script 3r -

rm -rf "$tmp"
echo "grid4: $checked checked"
echo "grid4 gate: $fail failures"
[ "$fail" -eq 0 ]
