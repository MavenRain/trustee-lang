# Chain helpers for test/evm.sh (slice K4c) and test/mock.sh (slice K4d),
# modeled on the anchor kit test/evmchain.sh. Source this file from the kit
# root. The helpers need evm (go-ethereum), bc, od and build/slottool. The
# caller sets tmp, a work directory.

# The receiver of each call, and the config of each prestate: each fork at
# block 0 and shanghaiTime 0 (PUSH0).
receiver=0000000000000000000000007265636569766572
config='{"chainId":1,"homesteadBlock":0,"eip150Block":0,"eip155Block":0,"eip158Block":0,"byzantiumBlock":0,"constantinopleBlock":0,"petersburgBlock":0,"istanbulBlock":0,"berlinBlock":0,"londonBlock":0,"mergeNetsplitBlock":0,"shanghaiTime":0,"terminalTotalDifficulty":0,"terminalTotalDifficultyPassed":true}'

# keccak HEX: keccak256 of the bytes HEX (CALLDATACOPY, SHA3, RETURN of 32 bytes).
keccak() { evm run --code 365f5f37365f205f5260205ff3 --input "$1" 2>&1 | cut -c3-; }
# sel TEXT: the selector of the signature TEXT.
sel() { keccak "$(printf '%s' "$1" | od -v -An -tx1 | tr -d ' \n')" | cut -c1-8; }
# pad H: H as 64 hex digits.
pad() { printf '%64s' "$1" | tr ' ' 0; }

# hexnorm H: the hex number H in lowercase with no leading zeros ("0" for zero).
hexnorm() {
  printf 'obase=16; ibase=16; %s\n' "$(printf '%s' "$1" | tr a-f A-F)" | bc | tr A-F a-f
}

# word TOKEN: the word of a value that `langc run` reads or prints, as hexnorm.
word() {
  case $1 in
    0x*u) _h=${1#0x}; hexnorm "${_h%u}" ;;
    0x*) hexnorm "${1#0x}" ;;
    flagYes) echo 1 ;;
    flagNo) echo 0 ;;
    *u) printf 'obase=16; %s\n' "${1%u}" | bc | tr A-F a-f ;;
    *) printf 'obase=16; %s\n' "$1" | bc | tr A-F a-f ;;
  esac
}

# refusal_code CTOR: boundary code 16 + i for guest Refusal constructor CTOR
# (src/front/contract.c REFUSAL_NAMES, Q-S4-10).
refusal_code() {
  case $1 in
    refuseSegment) echo 16 ;;
    refuseZeroDen) echo 17 ;;
    refuseWindow) echo 18 ;;
    refuseBps) echo 19 ;;
    refuseVerdict) echo 20 ;;
    refuseActor) echo 21 ;;
    refuseEngagement) echo 22 ;;
    refuseOverflow) echo 23 ;;
    refuseClose) echo 24 ;;
    refuseAmend) echo 25 ;;
    *) echo "bad-refusal-$1" ;;
  esac
}

# types PROG NAME: the ABI types of the arguments of the entry or view NAME,
# from the `langc abi` line of NAME (C-K4-16): Nat uint64, Flag bool, U256
# uint256 and Addr address. Env and State are not arguments of the call.
types() {
  build/langc --kit abi "$1" --text >"$tmp/types" || return 1
  awk -v n="$2" '$3 != "event" && index($2, n "(") == 1 {
    s = substr($2, length(n) + 2)
    print substr(s, 1, length(s) - 1)
  }' "$tmp/types"
}

# gasbound PROG NAME: the "gas" bound of function NAME from the JSON ABI of
# PROG (S4 U12, Q-S4-12). Requires an explicit nonzero decimal gas field.
gasbound() {
  build/langc --kit abi "$1" >"$tmp/abi.json" || return 1
  awk -v n="\"name\":\"$2\"," '
    index($0, "\"type\":\"function\",") && index($0, n) && match($0, /"gas":[0-9]+/) {
      g = substr($0, RSTART + 6, RLENGTH - 6)
      sub(/^0+/, "", g)
      if (g != "") {
        print g
        exit
      }
    }' "$tmp/abi.json"
}

# gas_within_bound GAS BOUND: fail-closed decimal check (GAS <= BOUND, BOUND > 0).
gas_within_bound() {
  awk 'BEGIN {
    g = ARGV[1]; b = ARGV[2]
    if (g !~ /^[0-9]+$/ || b !~ /^[0-9]+$/) exit 1
    sub(/^0+/, "", g); if (g == "") g = "0"
    sub(/^0+/, "", b); if (b == "") b = "0"
    if (b == "0") exit 1
    if (length(g) != length(b)) exit (length(g) < length(b) ? 0 : 1)
    exit (("_" g) <= ("_" b) ? 0 : 1)
  }' "$1" "$2"
}

# check_gas LABEL PROG NAME: assert measured gasUsed (from step) <= ABI bound
# (S4 U12, Q-S4-12).
check_gas() {
  _cg_label=$1 _cg_prog=$2 _cg_name=$3
  _cg_bound=$(gasbound "$_cg_prog" "$_cg_name")
  if ! gas_within_bound "${gas:-}" "${_cg_bound:-}"; then
    echo "FAIL $_cg_label $_cg_name: gasUsed ${gas:-?} > bound ${_cg_bound:-?}"
    fail=$((fail + 1))
  fi
}

# input PROG NAME ARGS...: the call data of the entry NAME of PROG with the
# arguments ARGS. The selector comes from the SHA3 op of evm, not from langc.
input() {
  _sig="$2($(types "$1" "$2"))"
  shift 2
  _words=''
  for _a in "$@"; do
    _words=$_words$(pad "$(word "$_a")")
  done
  printf '%s%s\n' "$(sel "$_sig")" "$_words"
}

# put SLOT VALUE: one expected storage row. A zero word is not stored.
put() {
  [ "$2" = 0 ] || echo "$1 $2" >>"$tmp/want.rows"
}

# list SLOT ARG: the length n at SLOT, element j at keccak256(SLOT) + (n-1-j) (C-c9-1).
list() {
  _base=$(build/slottool "$1")
  _len=$(printf '%s' "$2" | tr -d '()' | awk '{ for (i = 1; i <= NF; i++) if ($i != "cons" && $i != "nil") c++ } END { print c + 0 }')
  _j=0
  for _t in $(printf '%s' "$2" | tr -d '()'); do
    case $_t in
      cons|nil) ;;
      *)
        _at=$(printf 'obase=16; ibase=16; %s + %X\n' "$(printf '%s' "$_base" | tr a-f A-F)" "$((_len - 1 - _j))" | bc | tr A-F a-f)
        put "$(pad "$_at")" "$(word "$_t")"
        _j=$((_j + 1)) ;;
    esac
  done
  put "$1" "$(word "$_j")"
}

# map SLOT ARG: the value at key k at keccak256(k . SLOT).
map() {
  _slot=$1
  set -- $(printf '%s' "$2" | tr -d '()[],')
  shift
  while [ "$#" -ge 2 ]; do
    put "$(build/slottool "$(pad "$(word "$1")")$_slot")" "$(word "$2")"
    shift 2
  done
}

# want STATE: tmp/want gets the sorted storage rows `SLOT VALUE` of the state
# text STATE (`makeState ARGS...`). Field i of the state is at slot i.
want() {
  : >"$tmp/want.rows"
  printf '%s\n' "$1" | awk '{
    s = $0; sub(/^makeState /, "", s); d = 0; a = ""
    for (i = 1; i <= length(s); i++) {
      c = substr(s, i, 1)
      if (c == "(" || c == "[") d++
      if (c == ")" || c == "]") d--
      if (c == " " && d == 0) { print a; a = "" } else a = a c
    }
    if (a != "") print a
  }' >"$tmp/args"
  _n=0
  while IFS= read -r _arg; do
    _s=$(pad "$(printf '%x' "$_n")")
    case $_arg in
      "(cons "*|nil) list "$_s" "$_arg" ;;
      "(mapOf "*) map "$_s" "$_arg" ;;
      *) put "$_s" "$(word "$_arg")" ;;
    esac
    _n=$((_n + 1))
  done <"$tmp/args"
  sort "$tmp/want.rows" >"$tmp/want"
}

# slots DUMP: tmp/raw gets the storage rows `SLOT VALUE` of the evm dump DUMP
# as evm writes them, tmp/got the same rows with VALUE as hexnorm, sorted.
slots() {
  awk -F'"' 'NF >= 5 && length($2) == 66 && substr($2, 1, 2) == "0x" { print substr($2, 3), $4 }' "$1" >"$tmp/raw"
  awk '{ v = tolower($2); sub(/^0+/, "", v); print $1, (v == "" ? "0" : v) }' "$tmp/raw" | sort >"$tmp/got"
}

# genesis TIME ALLOC: tmp/pre.json gets a prestate at TIMESTAMP TIME with the
# alloc entries ALLOC.
genesis() {
  printf '{"config":%s,"timestamp":"0x%x","gasLimit":"0x1c9c380","difficulty":"0x0","alloc":{%s}}\n' \
    "$config" "$1" "$2" >"$tmp/pre.json"
}

# deploy PROG: scan and run the creation code of PROG. tmp/code gets the code
# of the new account, tmp/raw and tmp/got its storage.
deploy() {
  genesis 0 ''
  build/langc --kit build "$1" --runtime >"$tmp/rt.hex" || return 1
  build/langc --kit build "$1" >"$tmp/cr.hex" || return 1
  build/evmscantool "$tmp/rt.hex" "$tmp/cr.hex" >"$tmp/scan.out" 2>&1 || return 1
  _hex=$(cat "$tmp/cr.hex")
  evm run --prestate "$tmp/pre.json" --create --code "$_hex" --dump >"$tmp/dump" 2>&1 || return 1
  awk '$1 == "\"code\":" { v = $2; gsub(/[",]/, "", v); print tolower(substr(v, 3)); exit }' "$tmp/dump" >"$tmp/code"
  [ -s "$tmp/code" ] || return 1
  slots "$tmp/dump"
}

# step NOW CALLER INPUT: call the receiver (the code in tmp/code, the storage
# in tmp/raw) from CALLER with INPUT at TIMESTAMP NOW. result gets ok, revert
# (empty revert data), `refuse N` (36-byte Refusal(uint256) revert, Q-S4-9),
# trap (a forbidden 0xae96083a revert; callers count it as a failure), error,
# `revert HEX` or `out HEX`. tmp/raw and tmp/got get the storage after the
# call. A set alloc (`,"0xADDR":{...}`) adds accounts to the prestate
# (test/diff.sh: the mock token); then tmp/raw holds the storage of all
# accounts.
step() {
  _st=$(awk '{ printf "%s\"0x%s\":\"0x%s\"", (NR > 1 ? "," : ""), $1, $2 }' "$tmp/raw")
  genesis "$1" "\"0x$receiver\":{\"balance\":\"0x0\",\"code\":\"0x$(cat "$tmp/code")\",\"storage\":{$_st}}${alloc:-}"
  evm run --statdump --prestate "$tmp/pre.json" --receiver "0x$receiver" --sender "$2" --input "$3" \
    --dump >"$tmp/dump" 2>&1 || return 1
  gas=$(awk '/^EVM gas used:/ { print $4 }' "$tmp/dump")
  result=$(awk '
    /^0x[0-9a-f]*$/ { o = $0 }
    / error: |^error: / { e = 1; if ($0 !~ /execution reverted/) x = 1 }
    END {
      if (x) print "error"
      else if (e && o ~ /^0xae96083a/) print "trap"
      else if (e && (o == "" || o == "0x")) print "revert"
      else if (e && o ~ /^0xf9f116ec/ && length(o) == 74) {
        h = substr(o, 11)
        sub(/^0+/, "", h)
        if (h == "") h = "0"
        if (length(h) > 12) print "refuse 0x" h
        else {
          v = 0
          for (i = 1; i <= length(h); i++)
            v = v * 16 + index("0123456789abcdef", substr(h, i, 1)) - 1
          printf "refuse %.0f\n", v
        }
      }
      else if (e) print "revert " substr(o, 3)
      else if (o == "" || o == "0x") print "ok"
      else print "out " substr(o, 3)
    }' "$tmp/dump")
  slots "$tmp/dump"
}

# logs CALLER INPUT: the logs of the step on tmp/pre.json (the LOGS block of
# `evm run --debug`), one line for each LOG: the topics and the data.
logs() {
  evm run --debug --prestate "$tmp/pre.json" --receiver "0x$receiver" --sender "$1" --input "$2" \
    >"$tmp/debug" 2>&1 </dev/null || return 1
  awk '
    /^#### LOGS ####/ { p = 1; next }
    /^####/ { p = 0 }
    !p { next }
    /^LOG[0-4]:/ { if (n) print t " " (d == "" ? "-" : d); n = 1; t = ""; d = ""; next }
    length($2) == 64 { t = t (t == "" ? "" : ",") $2; next }
    { for (i = 2; i <= NF && $i ~ /^[0-9a-f][0-9a-f]$/; i++) d = d $i }
    END { if (n) print t " " (d == "" ? "-" : d) }' "$tmp/debug" >"$tmp/gotlogs"
}
