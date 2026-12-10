#!/bin/sh
# Dispatcher and decode rows (slice K4b, C-K4b-1, C-K4-6, C-K4-11): one
# `evm run` call on the runtime of examples/residuals.lang for each row. The
# selectors and the map slots come from SHA3 in evm, not from langc. It needs
# evm (go-ethereum), od and build/langc. Run it from the kit root.
set -u
fail=0
checks=0

rt=$(build/langc --kit build examples/residuals.lang --runtime) || { echo 'FAIL dispatch: langc build'; exit 1; }

# keccak256 of the bytes HEX: CALLDATACOPY, SHA3, then RETURN of 32 bytes.
keccak() { evm run --code 365f5f37365f205f5260205ff3 --input "$1" 2>&1 | cut -c3-; }
# The selector of the signature TEXT.
sel() { keccak "$(printf '%s' "$1" | od -v -An -tx1 | tr -d ' \n')" | cut -c1-8; }
# A 32-byte word from hex digits.
w() { printf '%064s' "$1" | tr ' ' 0; }

rsel=$(sel 'Refusal(uint256)')
# Expected `evm run` output for Refusal(CODE), CODE in hex (Q-S4-9, Q-S4-10).
ref() { printf '0x%s%s error: execution reverted' "$rsel" "$(w "$1")"; }

refuse=$(sel 'refuse()')
earn=$(sel 'earn(uint256)')
file=$(sel 'file(uint64,uint256,uint64)')
own=$(sel 'own()')
mark=$(sel 'mark(address,bool)')

# abi_gas PROG FUNC: "gas" bound of FUNC from `langc --kit abi PROG` JSON, or
# the maximum function bound when FUNC is `-` (exact decimal comparison).
abi_gas() {
  build/langc --kit abi "$1" | awk -v fn="$2" '
    /"type":"function",/ && match($0, /"gas":[0-9]+/) {
      g = substr($0, RSTART + 6, RLENGTH - 6)
      sub(/^0+/, "", g)
      if (g == "") next
      if (fn == "-") {
        if (max == "" || length(g) > length(max) || (length(g) == length(max) && ("_" g) > ("_" max))) max = g
      } else if (index($0, "\"name\":\"" fn "\",")) {
        print g
        exit
      }
    }
    END { if (fn == "-" && max != "") print max }'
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

# call NAME FUNC INPUT WANT [FLAGS...]: the output and the error of `evm run`
# on one line, plus gasUsed <= ABI bound (S4 U12, Q-S4-12).
call() {
  name=$1 fn=$2 input=$3 want=$4
  shift 4
  checks=$((checks + 1))
  raw=$(evm run --statdump "$@" --code "$rt" --input "$input" 2>&1)
  gas=$(printf '%s\n' "$raw" | awk '/^EVM gas used:/ { print $4 }')
  got=$(printf '%s\n' "$raw" | awk '!/^INFO / && !/^EVM gas used:/ && !/^execution time:/ && !/^allocations:/ && !/^allocated bytes:/' | tr '\n' ' ' | awk '{ $1 = $1; print }')
  bound=$(abi_gas examples/residuals.lang "$fn")
  if [ "$got" != "$want" ]; then
    echo "FAIL dispatch $name: want '$want', got '$got'"
    fail=$((fail + 1))
  elif ! gas_within_bound "${gas:-}" "${bound:-}"; then
    echo "FAIL dispatch $name: gasUsed ${gas:-?} > bound ${bound:-?}"
    fail=$((fail + 1))
  fi
}

# store NAME INPUT WANT: the storage after the call, as sorted `SLOT VALUE` rows on one line.
store() {
  checks=$((checks + 1))
  got=$(evm run --dump --code "$rt" --input "$2" 2>/dev/null \
    | awk -F'"' 'NF >= 5 && length($2) == 66 && substr($2, 1, 2) == "0x" { print substr($2, 3), $4 }' \
    | sort | tr '\n' ' ' | awk '{ $1 = $1; print }')
  if [ "$got" != "$3" ]; then
    echo "FAIL dispatch $1: want '$3', got '$got'"
    fail=$((fail + 1))
  fi
}

# The head: no selector, a short selector, an unknown selector, a call value.
call empty - '' "$(ref 0)"
call short-selector - "$(printf '%s' "$refuse" | cut -c1-6)" "$(ref 0)"
call unknown - 12345678 "$(ref 3)"
# The evm sender ("sender") gets a balance, so the call value reaches the code.
# evm needs gasLimit, difficulty and a config with each fork at block 0 and
# shanghaiTime 0 (PUSH0). The same call with no value is the control row.
forks='"homesteadBlock":0,"eip150Block":0,"eip155Block":0,"eip158Block":0,"byzantiumBlock":0,"constantinopleBlock":0,"petersburgBlock":0,"istanbulBlock":0,"berlinBlock":0,"londonBlock":0,"mergeNetsplitBlock":0'
printf '{"gasLimit":"0x1c9c380","difficulty":"0x0","config":{"chainId":1,%s,"shanghaiTime":0,"terminalTotalDifficulty":0,"terminalTotalDifficultyPassed":true},"alloc":{"0x000000000000000000000000000073656e646572":{"balance":"0x10"}}}\n' \
  "$forks" >build/dispatch-genesis.json
call call-value earn "$earn$(w 5)" "$(ref 1)" --prestate build/dispatch-genesis.json --value 1
call call-value-zero earn "$earn$(w 5)" '' --prestate build/dispatch-genesis.json --value 0

# The entries: none, short arguments, dirty Nat words, a clean Nat word at 2^64 - 1.
call refuse refuse "$refuse" "$(ref 6)"
call own-not-owner own "$own" "$(ref 6)"
call earn-short earn "$earn" "$(ref 0)"
call earn earn "$earn$(w 5)" ''
store earn-storage "$earn$(w 5)" "$(w 2) 05 $(w 3) 01"
call file-short file "$file$(w 3)$(w 9)" "$(ref 0)"
call file-dirty-k file "$file$(w 10000000000000000)$(w 9)$(w 4)" "$(ref 2)"
call file-dirty-j file "$file$(w 3)$(w 9)$(w 10000000000000000)" "$(ref 2)"
call file file "$file$(w ffffffffffffffff)$(w 9)$(w 4)" ''
store file-storage "$file$(w ffffffffffffffff)$(w 9)$(w 4)" "$(keccak "$(w ffffffffffffffff)$(w 4)") 09"
# Dirty Addr and Flag words: bit 160 of the address, the flag value 2. Then the control call.
call mark-dirty-addr mark "$mark$(w "1$(w bb | cut -c25-)")$(w 1)" "$(ref 2)"
call mark-dirty-flag mark "$mark$(w bb)$(w 2)" "$(ref 2)"
call mark mark "$mark$(w bb)$(w 1)" ''
store mark-storage "$mark$(w bb)$(w 1)" "$(w 0) bb"

# S4 U5: Time entry args as ABI uint64 with dirty-bit refusal code 2 and eval match.
rt_time=$(build/langc --kit build test/time-evm.lang --runtime) || { echo 'FAIL dispatch: langc build time-evm'; exit 1; }
vsucc=$(sel 'vSucc(uint64)')
vclamp=$(sel 'vClamp(uint64,uint64,uint64)')
call_code() {
  code=$1 prog=$2 name=$3 fn=$4 input=$5 want=$6
  shift 6
  checks=$((checks + 1))
  if [ -n "$code" ]; then
    raw=$(evm run --statdump "$@" --code "$code" --input "$input" 2>&1)
  else
    raw=$(evm run --statdump "$@" --input "$input" 2>&1)
  fi
  gas=$(printf '%s\n' "$raw" | awk '/^EVM gas used:/ { print $4 }')
  got=$(printf '%s\n' "$raw" | awk '!/^INFO / && !/^EVM gas used:/ && !/^execution time:/ && !/^allocations:/ && !/^allocated bytes:/' | tr '\n' ' ' | awk '{ $1 = $1; print }')
  bound=$(abi_gas "$prog" "$fn")
  if [ "$got" != "$want" ]; then
    echo "FAIL dispatch $name: want '$want', got '$got'"
    fail=$((fail + 1))
  elif ! gas_within_bound "${gas:-}" "${bound:-}"; then
    echo "FAIL dispatch $name: gasUsed ${gas:-?} > bound ${bound:-?}"
    fail=$((fail + 1))
  fi
}
ev_sat=$(build/langc eval examples/time.lang tsSuccSat)
ev_clamp=$(build/langc eval examples/time.lang tsClampMid)
ev_sat_hex=$(printf 'obase=16;%s\n' "$ev_sat" | bc | tr 'A-F' 'a-f')
ev_clamp_hex=$(printf 'obase=16;%s\n' "$ev_clamp" | bc | tr 'A-F' 'a-f')
call_code "$rt_time" test/time-evm.lang time-dirty-succ vSucc "$vsucc$(w 10000000000000000)" "$(ref 2)"
call_code "$rt_time" test/time-evm.lang time-dirty-clamp vClamp "$vclamp$(w 6553f100)$(w 6553ff10)$(w 10000000000000000)" "$(ref 2)"
call_code "$rt_time" test/time-evm.lang time-succ-sat vSucc "$vsucc$(w ffffffffffffffff)" "0x$(w "$ev_sat_hex")"
call_code "$rt_time" test/time-evm.lang time-clamp-mid vClamp "$vclamp$(w 6553f100)$(w 6553ff10)$(w 6553f808)" "0x$(w "$ev_clamp_hex")"

# S4 U10: Sum Refusal guest entry runtime (refuseWindow = 16 + 2 = 18 = 0x12).
rt_ref=$(build/langc build examples/refusal.lang --runtime) || { echo 'FAIL dispatch: langc build refusal'; exit 1; }
setscope=$(sel 'setScope(bytes32)')
getscope=$(sel 'getScope()')
call_code "$rt_ref" examples/refusal.lang refusal-window setScope "$setscope$(w 0)" "$(ref 12)"
call_code "$rt_ref" examples/refusal.lang refusal-ok setScope "$setscope$(w 1)" ''
call_code "$rt_ref" examples/refusal.lang refusal-short setScope "$setscope" "$(ref 0)"
call_code "$rt_ref" examples/refusal.lang refusal-get getScope "$getscope" "0x$(w 0)"

# S4 U12: LIST_MAX = 64 boundary and LIST_FULL (refuse 5) with Refusal(5) revert data and gas bound.
rt_lf=$(build/langc --kit build test/list-full.lang --runtime) || { echo 'FAIL dispatch: langc build list-full'; exit 1; }
pushone=$(sel 'pushOne(uint256)')
pusheight=$(sel 'pushEight(uint256)')
lf_recv=0x00000000000000000000000000000000000000aa
printf '{"gasLimit":"0x1c9c380","difficulty":"0x0","config":{"chainId":1,%s,"shanghaiTime":0,"terminalTotalDifficulty":0,"terminalTotalDifficultyPassed":true},"alloc":{"%s":{"balance":"0x0","code":"0x%s","storage":{"0x%s":"0x38"}}}}\n' \
  "$forks" "$lf_recv" "$rt_lf" "$(w 0)" >build/dispatch-list56.json
printf '{"gasLimit":"0x1c9c380","difficulty":"0x0","config":{"chainId":1,%s,"shanghaiTime":0,"terminalTotalDifficulty":0,"terminalTotalDifficultyPassed":true},"alloc":{"%s":{"balance":"0x0","code":"0x%s","storage":{"0x%s":"0x39"}}}}\n' \
  "$forks" "$lf_recv" "$rt_lf" "$(w 0)" >build/dispatch-list57.json
printf '{"gasLimit":"0x1c9c380","difficulty":"0x0","config":{"chainId":1,%s,"shanghaiTime":0,"terminalTotalDifficulty":0,"terminalTotalDifficultyPassed":true},"alloc":{"%s":{"balance":"0x0","code":"0x%s","storage":{"0x%s":"0x3f"}}}}\n' \
  "$forks" "$lf_recv" "$rt_lf" "$(w 0)" >build/dispatch-list63.json
printf '{"gasLimit":"0x1c9c380","difficulty":"0x0","config":{"chainId":1,%s,"shanghaiTime":0,"terminalTotalDifficulty":0,"terminalTotalDifficultyPassed":true},"alloc":{"%s":{"balance":"0x0","code":"0x%s","storage":{"0x%s":"0x40"}}}}\n' \
  "$forks" "$lf_recv" "$rt_lf" "$(w 0)" >build/dispatch-list64.json
call_code '' test/list-full.lang list-cap-56-eight-ok pushEight "$pusheight$(w 1)" '' --prestate build/dispatch-list56.json --receiver "$lf_recv"
call_code '' test/list-full.lang list-cap-57-eight-full pushEight "$pusheight$(w 1)" "$(ref 5)" --prestate build/dispatch-list57.json --receiver "$lf_recv"
call_code '' test/list-full.lang list-cap-63-ok pushOne "$pushone$(w 1)" '' --prestate build/dispatch-list63.json --receiver "$lf_recv"
call_code '' test/list-full.lang list-cap-64-full pushOne "$pushone$(w 1)" "$(ref 5)" --prestate build/dispatch-list64.json --receiver "$lf_recv"

if [ "$fail" -ne 0 ]; then
  echo "dispatch: $fail of $checks checks failed"
  exit 1
fi
echo "dispatch: $checks checks passed"
