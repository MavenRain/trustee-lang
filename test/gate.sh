#!/bin/sh
# The kit gate. `make check` runs it from the kit directory after the build.
set -eu
fail=0
count=0
# kit LIST FILE prints --kit when FILE is a line of LIST. A row whose text uses a
# kit name or a Nat or word literal is a kit row (orbit-lang S3); the others run
# in guest mode.
kit() {
  if [ -f "$1" ] && rg -q -x -F "$2" "$1"; then echo --kit; fi
}
for prog in examples/*.lang; do
  out=$(build/langc $(kit examples/kit.txt "${prog#examples/}") check "$prog" 2>&1) || true
  count=$((count + 1))
  if [ "$out" != "ok" ]; then
    echo "FAIL $prog: $out"
    fail=$((fail + 1))
  fi
done
echo "examples: $count checked, $fail failed"

tmp=${TMPDIR:-/tmp}/langc-gate.$$
mkdir -p "$tmp"
awk 'BEGIN { printf "def deep : Nat := " } { } END {
  for (i = 0; i < 1100; i++) printf "("; printf "1"; for (i = 0; i < 1100; i++) printf ")"; print "" }' </dev/null >"$tmp/deep.lang"

# refusals DIR LABEL [PRELUDE]: each line of DIR/expect.txt is `FILE CODE`. `langc check`
# must exit 1 and print `langc: CODE: ...` on stderr.
refusals() {
  checked=0
  while read -r file code; do
    path="$1/$file"
    [ "$file" = "deep.lang" ] && path="$tmp/deep.lang"
    if [ "$#" -eq 3 ]; then
      cat "$3" "$path" >"$tmp/refusal.lang"
      path="$tmp/refusal.lang"
    fi
    status=0
    build/langc $(kit "$1/kit.txt" "$file") check "$path" >"$tmp/out" 2>"$tmp/err" || status=$?
    first=$(head -n 1 "$tmp/err")
    checked=$((checked + 1))
    if [ "$code" = "ok" ]; then
      got=$(cat "$tmp/out")
      if [ "$status:$got" != "0:ok" ]; then
        echo "FAIL $file: want exit 0 and ok, got exit $status: $got $first"
        fail=$((fail + 1))
      fi
    else
      case "$status:$first" in
        "1:langc: $code: "*) ;;
        *) echo "FAIL $file: want exit 1 and $code, got exit $status: $first"; fail=$((fail + 1)) ;;
      esac
    fi
  done <"$1/expect.txt"
  echo "$2 refusals: $checked checked"
}
refusals test/parse parse
refusals test/check check

# A REFUSE_KIT row refuses a kit item in guest mode only: `langc --kit check`
# must print ok.
kit_only=0
while read -r file code; do
  [ "$code" = "REFUSE_KIT" ] || continue
  status=0
  out=$(build/langc --kit check "test/check/$file" 2>&1) || status=$?
  kit_only=$((kit_only + 1))
  if [ "$status:$out" != "0:ok" ]; then
    echo "FAIL $file: want ok under --kit, got exit $status: $out"
    fail=$((fail + 1))
  fi
done <test/check/expect.txt
echo "kit-only refusals: $kit_only checked"
if [ "$kit_only" -eq 0 ]; then
  echo "FAIL kit-only refusals: expected at least 1 REFUSE_KIT row"
  fail=$((fail + 1))
fi

# A refl refusal shows both normal forms.
build/langc $(kit test/check/kit.txt bad-refl.lang) check test/check/bad-refl.lang 2>"$tmp/err" >/dev/null || true
if ! rg -q -F 'the path at i1 is some 1201, but the type needs some 1200' "$tmp/err"; then
  echo "FAIL bad-refl.lang: the message does not show both normal forms"
  fail=$((fail + 1))
fi

# Each line of test/eval/expect.txt is `FILE NAME [ARGS] => OUTPUT`. `langc eval`
# must exit 0 and print OUTPUT.
evals=0
while IFS= read -r line; do
  want=${line#* => }
  set -- ${line%% => *}
  file=$1
  name=$2
  shift 2
  status=0
  got=$(build/langc $(kit examples/kit.txt "$file.lang") eval "examples/$file.lang" "$name" "$@" 2>"$tmp/err") || status=$?
  first=$(head -n 1 "$tmp/err")
  evals=$((evals + 1))
  case "$status|$got|$first" in
    "0|$want|"*) ;;
    *) echo "FAIL eval $file $name: want $want, got exit $status: $got $first"; fail=$((fail + 1)) ;;
  esac
done <test/eval/expect.txt
echo "evals: $evals checked"

# eval_refused STATUS CODE NAME [ARGS]: `langc --kit eval examples/entries.lang
# NAME ARGS` must exit STATUS and print `langc: CODE: NAME: ...` on stderr.
eval_refused() {
  want_status=$1
  code=$2
  shift 2
  status=0
  build/langc --kit eval examples/entries.lang "$@" 2>"$tmp/err" >/dev/null || status=$?
  case "$status:$(head -n 1 "$tmp/err")" in
    "$want_status:langc: $code: $1: "*) ;;
    *) echo "FAIL eval $*: want exit $want_status and $code, got exit $status"; fail=$((fail + 1)) ;;
  esac
}
eval_refused 2 EVAL_ARGS addPrice 1
eval_refused 2 EVAL_ARGS addPrice x 1
eval_refused 2 EVAL_ARGS addPrice 18446744073709551616 1
eval_refused 2 EVAL_ARGS pick 2 x 9
eval_refused 1 EVAL_ENTRY nope

status=0
build/langc 2>/dev/null || status=$?
[ "$status" -eq 2 ] || { echo "FAIL usage: want exit 2, got $status"; fail=$((fail + 1)); }
status=0
build/langc --kit 2>/dev/null || status=$?
[ "$status" -eq 2 ] || { echo "FAIL usage --kit: want exit 2, got $status"; fail=$((fail + 1)); }
status=0
build/langc check "$tmp/missing.lang" 2>/dev/null || status=$?
[ "$status" -eq 2 ] || { echo "FAIL missing file: want exit 2, got $status"; fail=$((fail + 1)); }
# The SQLite probe: the engine builds with TinyCC, and the shared schema of
# src/db/schema.h (docs/PLAN.md section 3, 6 tables) keeps one defs row.
status=0
got=$(build/probe/sqlite-probe "$tmp/trustee.db" 2>&1) || status=$?
case "$status:$got" in
  "0:PROBE OK sqlite "*" tables 6 defs 1 foreign_keys 1") echo "sqlite: $got" ;;
  *) echo "FAIL sqlite-probe: exit $status, $got"; fail=$((fail + 1)) ;;
esac

# The codebase database of S3 U2 and U3: build/dbtool (test/dbtool.c, src/db/).
dbchecks=0
# Row 1: HorizenLabs Poseidon2 permutation KAT on (0, 1, 2).
dbchecks=$((dbchecks + 1))
got=$(build/dbtool kat 2>&1) || got="exit $?: $got"
[ "$got" = "0bb61d24daca55eebcb1929a82650f328134334da98ea4f847f760054f4a3033
303b6f7c86d043bfcbcc80214f26a30277a15d3f74ca654992defe7ff8d03570
1ed25194542b12eef8617361c3ba7c52e660b145994427cc86296242cf766ec8" ] ||
  { echo "FAIL dbtool kat: got $got"; fail=$((fail + 1)); }
# Rows 2 to 5: pinned p2_hash of byte strings of lengths 0, 31, 32 and 63.
db_pin() {
  dbchecks=$((dbchecks + 1))
  got=$(build/dbtool bytes "$2" 2>&1) || got="exit $?: $got"
  [ "$got" = "$3" ] || { echo "FAIL dbtool bytes len $1: want $3, got $got"; fail=$((fail + 1)); }
}
db_pin 0 "" \
  063c4e8cac9a858304f0035b069255b069288c2af698ececf362cd8ec8c96665
db_pin 31 "0102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f" \
  06b46114229848ea8f02450b9a82f9e5c122f2f4781f9f84bd53dd181f5f9c38
db_pin 32 "0102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f20" \
  178175ff5e6b31bd0e588251a47b1e1354f64586a2ce6ffa5ca8564a09ea7235
db_pin 63 "0102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f202122232425262728292a2b2c2d2e2f303132333435363738393a3b3c3d3e3f" \
  27a4cd7debdd8287d440d1a67d999115e8705a37398d2c9c0c33c138f98821b9
# Row 6: a new file gets 6 tables, index defs_type, user_version 1, foreign_keys 1.
dbchecks=$((dbchecks + 1))
got=$(build/dbtool open "$tmp/u2-open.db" 2>&1) || got="exit $?: $got"
[ "$got" = "open Ok tables 6 defs_type 1 user_version 1 foreign_keys 1" ] ||
  { echo "FAIL dbtool open: got $got"; fail=$((fail + 1)); }
# Row 7: foreign_keys 1, dangling ref refused, 31-byte defs hash refused, read-back check.
dbchecks=$((dbchecks + 1))
got=$(build/dbtool fk "$tmp/u2-fk.db" 2>&1) || got="exit $?: $got"
[ "$got" = "foreign_keys 1
fk refused
check31 refused
fk-readback Corrupt" ] ||
  { echo "FAIL dbtool fk: got $got"; fail=$((fail + 1)); }
# Row 8: user_version 2 and a garbage file give Corrupt.
dbchecks=$((dbchecks + 1))
got=$(build/dbtool corrupt "$tmp/u2-corrupt.db" 2>&1) || got="exit $?: $got"
[ "$got" = "version2-write refused Corrupt
version2-read refused Corrupt
garbage refused Corrupt" ] ||
  { echo "FAIL dbtool corrupt: got $got"; fail=$((fail + 1)); }
# Row 9: a small max_page_count gives Full.
dbchecks=$((dbchecks + 1))
got=$(build/dbtool full "$tmp/u2-full.db" 2>&1) || got="exit $?: $got"
[ "$got" = "full Full" ] ||
  { echo "FAIL dbtool full: got $got"; fail=$((fail + 1)); }
# Row 10: a held lock gives Busy (do not assert a time; wait is 1000 ms).
dbchecks=$((dbchecks + 1))
build/dbtool open "$tmp/u2-busy.db" >/dev/null 2>&1
build/dbtool hold "$tmp/u2-busy.db" 2500 >"$tmp/u2-hold.out" 2>&1 &
hpid=$!
hwait=0
while [ "$hwait" -lt 5 ] && ! rg -q -x -F held "$tmp/u2-hold.out"; do
  sleep 1
  hwait=$((hwait + 1))
done
bstatus=0
bgot=$(build/dbtool fk "$tmp/u2-busy.db" 2>&1) || bstatus=$?
hstatus=0
wait "$hpid" || hstatus=$?
hlog=$(tr '\n' ' ' <"$tmp/u2-hold.out")
[ "$bstatus" -eq 1 ] && [ "$bgot" = "fault Busy" ] && [ "$hstatus" -eq 0 ] && [ "$hlog" = "held released " ] ||
  { echo "FAIL dbtool busy: rc $bstatus '$bgot' / hold rc $hstatus '$hlog'"; fail=$((fail + 1)); }
# Row 11: no abort, exit( or assert in src/db/.
dbchecks=$((dbchecks + 1))
if rg -n '\b(abort|assert)\b|\bexit[[:space:]]*\(' src/db >/dev/null; then
  echo "FAIL src/db: forbidden abort, exit or assert"
  fail=$((fail + 1))
fi
# Compare the bytes with the S3 snapshot at commit 215253e when present.
snapdir=""
snapcount=0
for snapcand in ../trustee-lang-work/s3/*-215253e/src/db; do
  if [ -d "$snapcand" ]; then
    snapdir=$snapcand
    snapcount=$((snapcount + 1))
  fi
done
if [ "$snapcount" -gt 1 ]; then
  echo "FAIL db port cmp: expected one S3 snapshot directory, found $snapcount"
  fail=$((fail + 1))
elif [ "$snapcount" -eq 1 ]; then
  for pair in "fr.h:5" "fr.c:5" "poseidon2.h:6" "poseidon2.c:7"; do
    pf=${pair%:*}
    pl=${pair#*:}
    tail -n +"$pl" "src/db/$pf" >"$tmp/port-a"
    tail -n +"$pl" "$snapdir/$pf" >"$tmp/port-b"
    if ! cmp -s "$tmp/port-a" "$tmp/port-b"; then
      echo "FAIL db port cmp $pf: differs after header comment"
      fail=$((fail + 1))
    fi
  done
fi
# S3 U3 canonical tree encoding and definition hashes (test/db/*.lang).
dbline() {
  printf '%s\n' "$1" | awk -v want="$2" 'NR <= 2 && want == "head" { print }
    NR == 3 && want == "term" { print $1 } NR == 3 && want == "rest" { print $2, $3 }'
}
hbase=$(build/dbtool hash test/db/base.lang 2>&1) || hbase="exit $?: $hbase"
hrenamed=$(build/dbtool hash test/db/renamed.lang 2>&1) || hrenamed="exit $?: $hrenamed"
hchanged=$(build/dbtool hash test/db/changed.lang 2>&1) || hchanged="exit $?: $hchanged"
# Row 12: renamed binders and comments give the same 3 lines as base.lang.
dbchecks=$((dbchecks + 1))
[ "$(printf '%s\n' "$hbase" | rg -c '^[0-9a-f]{64} [0-9a-f]{64} [A-Za-z]+$')" = 3 ] && [ "$hbase" = "$hrenamed" ] ||
  { echo "FAIL dbtool hash renamed: want 3 equal lines, got $hbase / $hrenamed"; fail=$((fail + 1)); }
# Row 13: changed pick body changes only the term hash of line 3.
dbchecks=$((dbchecks + 1))
[ "$(dbline "$hbase" head)" = "$(dbline "$hchanged" head)" ] &&
  [ "$(dbline "$hbase" rest)" = "$(dbline "$hchanged" rest)" ] &&
  [ -n "$(dbline "$hchanged" term)" ] && [ "$(dbline "$hbase" term)" != "$(dbline "$hchanged" term)" ] ||
  { echo "FAIL dbtool hash changed: want only the term hash of line 3 changed, got $hchanged"; fail=$((fail + 1)); }
# Row 14: one body at two declared types gives two distinct def hashes.
dbchecks=$((dbchecks + 1))
htypes=$(build/dbtool hash test/db/types.lang 2>&1) || htypes="exit $?: $htypes"
t_n1=$(printf '%s\n' "$htypes" | awk '$3 == "n1" { print $1 }')
t_n2=$(printf '%s\n' "$htypes" | awk '$3 == "n2" { print $1 }')
t_k1=$(printf '%s\n' "$htypes" | awk '$3 == "k1" { print $1 }')
t_k2=$(printf '%s\n' "$htypes" | awk '$3 == "k2" { print $1 }')
[ "$(printf '%s\n' "$htypes" | rg -c '^[0-9a-f]{64} [0-9a-f]{64} [A-Za-z0-9]+$')" = 4 ] &&
  [ -n "$t_n1" ] && [ "$t_n1" != "$t_n2" ] && [ -n "$t_k1" ] && [ "$t_k1" != "$t_k2" ] ||
  { echo "FAIL dbtool hash types: want distinct n1/n2 and k1/k2 hashes, got $htypes"; fail=$((fail + 1)); }
# Row 15: renaming a callee keeps the caller line identical.
dbchecks=$((dbchecks + 1))
hca=$(build/dbtool hash test/db/callee-a.lang 2>&1) || hca="exit $?: $hca"
hcb=$(build/dbtool hash test/db/callee-b.lang 2>&1) || hcb="exit $?: $hcb"
ca_alpha=$(printf '%s\n' "$hca" | awk '$3 == "alpha" { print }')
cb_alpha=$(printf '%s\n' "$hcb" | awk '$3 == "alpha" { print }')
[ -n "$ca_alpha" ] && [ "$ca_alpha" = "$cb_alpha" ] ||
  { echo "FAIL dbtool hash callee: want equal alpha lines, got '$ca_alpha' / '$cb_alpha'"; fail=$((fail + 1)); }
# Row 16: reordering independent definitions gives the same sorted output set.
dbchecks=$((dbchecks + 1))
hoa=$(build/dbtool hash test/db/order-a.lang 2>&1) || hoa="exit $?: $hoa"
hob=$(build/dbtool hash test/db/order-b.lang 2>&1) || hob="exit $?: $hob"
soa=$(printf '%s\n' "$hoa" | sort)
sob=$(printf '%s\n' "$hob" | sort)
[ "$(printf '%s\n' "$hoa" | rg -c '^[0-9a-f]{64} [0-9a-f]{64} [A-Za-z0-9]+$')" = 2 ] &&
  [ "$hoa" != "$hob" ] && [ "$soa" = "$sob" ] ||
  { echo "FAIL dbtool hash order: want equal sorted sets, got $hoa / $hob"; fail=$((fail + 1)); }
# Row 17: two U256 words differing only above bit 64 give two distinct hashes.
dbchecks=$((dbchecks + 1))
hwords=$(build/dbtool hash-kit test/db/words.lang 2>&1) || hwords="exit $?: $hwords"
w_h1=$(printf '%s\n' "$hwords" | awk '$3 == "wHigh1" { print $1 }')
w_h2=$(printf '%s\n' "$hwords" | awk '$3 == "wHigh2" { print $1 }')
[ "$(printf '%s\n' "$hwords" | rg -c '^[0-9a-f]{64} [0-9a-f]{64} [A-Za-z0-9]+$')" = 2 ] &&
  [ -n "$w_h1" ] && [ -n "$w_h2" ] && [ "$w_h1" != "$w_h2" ] ||
  { echo "FAIL dbtool hash-kit words: want 2 distinct hashes, got $hwords"; fail=$((fail + 1)); }
# Row 18: pin of the full output of dbtool hash test/db/base.lang.
dbchecks=$((dbchecks + 1))
[ "$hbase" = "15fd6b386ca39170418280f0937e2180a2549f9572a6a23ef9c77b103861e741 18ee9e976c5edee79de5b4225007121bf1f8f13e64c0ad58d1e4ec2ae2686073 Bit
0b6d7d73b23018e6af960c849d25346685612ecfde335d5c757a2a39d62b7bad 2b517b76cf2b7f65323e88e49a8cf24f1d24e2a995df73edfb2bfa0d0e36d015 swap
0f327b5992235278489d26121640b03a19e7520c9f39efda5850f8b1db21e0bb 201ba382395799f3f7d668ebc5b138da02a506f6f062516f345e6185ef6d7f1c pick" ] ||
  { echo "FAIL dbtool hash base pin: got $hbase"; fail=$((fail + 1)); }
# Row 19: pin of the full output of dbtool hash test/db/cover.lang.
dbchecks=$((dbchecks + 1))
hcover=$(build/dbtool hash test/db/cover.lang 2>&1) || hcover="exit $?: $hcover"
[ "$hcover" = "08bde3d191d52bd901800b2e18a550f917c06fd02eebab1f3f9f5e84c9128839 258a7fb942fa546916009d1a0b98f976a38f3dc9273dc5987ec76ceaa4310116 p
23fdc1626887c4f7c3ae123e6204c00063409d566b9ed58eedeffd6a37b30ce3 27cf8aa8ce89334e418736513317a11a4e467ab17fa6cae86d5935d4435b90df e0
09df78e75facda1716444220c34014129a99493318fa376088bc656160d938a7 27cf8aa8ce89334e418736513317a11a4e467ab17fa6cae86d5935d4435b90df e1
12cae407037b9225cd170a29815219f594a980ccb31ddbe46c9434b6b60da139 2472f2a41188a281d169bf2af69411e8820c6e6ca6f4a67acb4777ce4d4cbb1d sq
1abe2573c394019acb5f7459ed3c2e6d9ba46bbc85be9f0c68ea3dae409c3a0a 1ce83593b1bb469f4eee47c43f155761aba1fe25af360dcf631f85d867ec5bea two
2d49bf1b928c5602fb26a998e9671324de9225fafa03353723a33f6ffbb1baf3 2ba51a5e60492263700dea919327fd578526ca8ace1fc8cca75edc7dd5e0021b pred
0d0fbf903e44b0eeae755dcd274e6818c350b0aa96e2423ec13e451b9264197b 275f65517e32b831cc9d1217c6913800fe397460ee9bf6840e34c19d7147683d eu
29eecd5f88007cfa57af6e611b1f10123e6eb314607ed5a258d0bdbaf0ec5279 2ba51a5e60492263700dea919327fd578526ca8ace1fc8cca75edc7dd5e0021b ev
2251c7228a2913ddb049c3c70530aa64d9f2e6a05f9fcd027283c059ef62ab2b 1f77da8f4a5b35bee3ebb1c74986a81f938ee2c82ff448c2fe49d0f2f5a66e7e pr
2681da2800a05b531b3ff827394172a3d363b8f9916dcedf8ea5f37cd3a490eb 23cb985df328eda2bd49a718d47cc0487aa64d6e89f435137f83ab6007c2b1a7 o1
08a9ee2d2b9c056179003f79248dbc670d95d61a27559c1f838850727bbbe212 23cb985df328eda2bd49a718d47cc0487aa64d6e89f435137f83ab6007c2b1a7 o2
24cb048c7dc382d771686b8886d334d58c4bb7985c78a24eccbbb5d66fa860cb 23cb985df328eda2bd49a718d47cc0487aa64d6e89f435137f83ab6007c2b1a7 o3
0082ec0c645c9921ae98e2cf2f0917fd1059ece86d54adcbd2a69ecfb828164a 0236547945ad8c395a289e27fe3bd64447583a0610957faff8e2d83dc6a5385b s1
05423b843367367c9f9c1a98a53ee36180ac9bf117d8f4a496508d8b71e49bc3 0236547945ad8c395a289e27fe3bd64447583a0610957faff8e2d83dc6a5385b s2
02663a6992b3df1f1ce3c2e7864a5f1846d638019538c222aed05dcad740be08 0236547945ad8c395a289e27fe3bd64447583a0610957faff8e2d83dc6a5385b s3
1e4d495b21971302abeeef1946a725414ac6a543e8723b6d2753a95c2d2407ec 1f2f28c4fd72e8e2a4bbf5aca8ebdde0562fc513ba546a7931688664355d0f79 l2
2ca7655ea4b23eb1da39e810a48165f7c5a3e11697d6d8f378d0c2288c1f9932 1f2f28c4fd72e8e2a4bbf5aca8ebdde0562fc513ba546a7931688664355d0f79 l3
0ae39afe3114ca774fab551bafd58e1bc9fbc9f7b77bf5541222aa427829ba02 275f65517e32b831cc9d1217c6913800fe397460ee9bf6840e34c19d7147683d idU
2f85605ece5b2b5844bb89b38557335fadf764160a3d0c8c7fd9a78e8e6a7bb3 27cf8aa8ce89334e418736513317a11a4e467ab17fa6cae86d5935d4435b90df ap
0e28d519a8cf4e2dc6b4087f2724bab61fab96a11b39762a769e21a202072c57 0e474b7de4e1a02819458b33a523e2c6746f95c86ef58c43162950f3f549d427 pp
03c0ebfcecec67625f5e4f0f9fa148e8e1a4c8063e3f4983c10922186a5bc75e 27cf8aa8ce89334e418736513317a11a4e467ab17fa6cae86d5935d4435b90df fs
249f5e3b0c21a45320053c0b38fdf7f3e2153224b1afdcf47257b053168aa777 27cf8aa8ce89334e418736513317a11a4e467ab17fa6cae86d5935d4435b90df sn
17799c2387d1449f45cd1f3a3f8bd3f41bf7b17b862ef7b93ceffdbd59c6aa99 2b1570039929fa24ad10432a350405a8e848a3bda146fe8579a8217076d46de3 sg
2807883d1ad902b3d6b4e9aa0bf149f41a901157b59c3196523e8aafcb7430d4 27cf8aa8ce89334e418736513317a11a4e467ab17fa6cae86d5935d4435b90df wt
2a2b71ab1a7490935a74b7d31591cba556c58c06464b1a3aeaf66d8637cdecb6 258a7fb942fa546916009d1a0b98f976a38f3dc9273dc5987ec76ceaa4310116 pl
274f7e337db25b3ab519be9a14c91b61deb6f1f23ef975260137a581693253d4 03f3b1b46d3b5f2723d6392f106407a868ab46e6f7ba74380dc1617673d44478 Small
19d134888e0f4cec589a25b1cc1704ae5b7100842a02961256ee3039bf33f987 275f65517e32b831cc9d1217c6913800fe397460ee9bf6840e34c19d7147683d twice
205ee6b04c8859689e331c8188a34a1609f5279f95911036079f9af493da3894 1ce83593b1bb469f4eee47c43f155761aba1fe25af360dcf631f85d867ec5bea back
19c937d5dabb1db24ed415b2fdb03a26ea5a04337ff82cceb8729a3be18b8a1c 27cf8aa8ce89334e418736513317a11a4e467ab17fa6cae86d5935d4435b90df tr" ] ||
  { echo "FAIL dbtool hash cover pin: got $hcover"; fail=$((fail + 1)); }
# Row 20: pin of the full output of dbtool hash-kit test/db/cover-kit.lang.
dbchecks=$((dbchecks + 1))
hcoverkit=$(build/dbtool hash-kit test/db/cover-kit.lang 2>&1) || hcoverkit="exit $?: $hcoverkit"
[ "$hcoverkit" = "28bdf83a85b896e88193b5f226a2d1da9b3a806a21639c0412afe53c480a5995 2a52716593c92b1fef073a84286a516cd10773e0794a5a18be8fccdbd6e700a9 w1
2230aeff44d33e126187c810e5b92f89e6f077e73fd6753248324391313f033f 2a52716593c92b1fef073a84286a516cd10773e0794a5a18be8fccdbd6e700a9 w2
19b66923d5ada35c8eac55bc660850f75fed48a16169965898cbfcd8cb9923cf 14dc4d5f762c68a0532fddec694147e466b2e96ddcd6023520f3d9056a194f01 a1
1f4e2200fa448c194e6e38b62c151b0a74e4b1611c97cea1c7d6d249d3977cec 169b75555de943fc13c3e6e0479473cc77a7f4f6c5da93e594ff0b43513420c3 n0
16d93fa57df0352beec3c12620bf80c9e7af552af3aa3e399e502959bcb2b1d0 169b75555de943fc13c3e6e0479473cc77a7f4f6c5da93e594ff0b43513420c3 n1
081d2b39795f1e4f41d6a9d5f851b96d275919bcd306d44481ebb1f3cdff3890 2dab48e135237a37675502bb9bc538db1665648ef25352965f41400ed9d6093e l1
2afe7ffba8bbeabcf75ab97598714f07eac7e24447c7c44381178daa942f31a4 2dab48e135237a37675502bb9bc538db1665648ef25352965f41400ed9d6093e m1
0dfc17fe74dc8ad58e08632dbc3c32e8eeafa5faa716b6c4ec3dbf12623b1ae3 2dab48e135237a37675502bb9bc538db1665648ef25352965f41400ed9d6093e b1
15d9dcdd53d88aa9647feb74e13cd3b4b31510c54977e8ae1f44948c7804639c 2dab48e135237a37675502bb9bc538db1665648ef25352965f41400ed9d6093e f1
02b86b2c3d27ec71e479db69d1cd2bd87c99a1e19bc66a00ead4f00fc266568f 23cb985df328eda2bd49a718d47cc0487aa64d6e89f435137f83ab6007c2b1a7 f2
13b1ccd4ede1a7ac3592b742c813889dff18ca870703ef679ea1b8852465ffae 20e00645576f97638190ffebec892bd10c9bb39e774ab95acde47ac5b426af17 fn
0bdf06a9cbc1456aae0e6d20aa8917fbd9478d9d29e7b5281836bbff523429c1 2af4c38881d89ce65b66f205ced14b0fff57ba40d33999b81e1896c6c1bdb0de fl" ] ||
  { echo "FAIL dbtool hash-kit cover-kit pin: got $hcoverkit"; fail=$((fail + 1)); }
# Row 21: two adds of one file give zero counts on the second add, same-dump and txlog 2.
dbchecks=$((dbchecks + 1))
sstatus=0
build/dbtool steps test/db/u4-idempotent.steps "$tmp/u4-idempotent.db" >"$tmp/u4-idempotent.got" 2>"$tmp/u4-idempotent.err" || sstatus=$?
[ "$sstatus" -eq 0 ] && [ ! -s "$tmp/u4-idempotent.err" ] && cmp -s "$tmp/u4-idempotent.got" test/db/u4-idempotent.out ||
  { echo "FAIL dbtool steps u4-idempotent: rc $sstatus"; fail=$((fail + 1)); }
# Row 22: dump after callee-a.lang has refs and names rows; standalone dbtool dump matches.
dbchecks=$((dbchecks + 1))
sstatus=0
build/dbtool steps test/db/u4-callee.steps "$tmp/u4-callee.db" >"$tmp/u4-callee.got" 2>"$tmp/u4-callee.err" || sstatus=$?
dstatus=0
build/dbtool dump "$tmp/u4-callee.db" >"$tmp/u4-callee-dump.got" 2>"$tmp/u4-callee-dump.err" || dstatus=$?
tail -n +2 test/db/u4-callee.out >"$tmp/u4-callee-dump.want"
[ "$sstatus" -eq 0 ] && [ ! -s "$tmp/u4-callee.err" ] && cmp -s "$tmp/u4-callee.got" test/db/u4-callee.out &&
  [ "$dstatus" -eq 0 ] && [ ! -s "$tmp/u4-callee-dump.err" ] && cmp -s "$tmp/u4-callee-dump.got" "$tmp/u4-callee-dump.want" ||
  { echo "FAIL dbtool steps/dump u4-callee: rc $sstatus / $dstatus"; fail=$((fail + 1)); }
# Row 23: a repoint with a dependent rehashes the dependent (S3 U8): one counts line, then same-dump gives diff (exit 1).
dbchecks=$((dbchecks + 1))
sstatus=0
build/dbtool steps test/db/u4-refuse.steps "$tmp/u4-refuse.db" >"$tmp/u4-refuse.got" 2>"$tmp/u4-refuse.err" || sstatus=$?
[ "$sstatus" -eq 1 ] && [ ! -s "$tmp/u4-refuse.err" ] && cmp -s "$tmp/u4-refuse.got" test/db/u4-refuse.out ||
  { echo "FAIL dbtool steps u4-refuse: rc $sstatus"; fail=$((fail + 1)); }
# Row 24: checker refusal through langc --db gives exit 1, one fault line and unchanged dump.
dbchecks=$((dbchecks + 1))
sstatus=0
build/langc --db "$tmp/u4-bad.db" add test/db/base.lang >"$tmp/u4-bad-seed.out" 2>&1 || sstatus=$?
build/dbtool dump "$tmp/u4-bad.db" >"$tmp/u4-bad-before.dump" 2>&1
bstatus=0
build/langc --db "$tmp/u4-bad.db" add test/db/bad-def.lang >"$tmp/u4-bad.out" 2>"$tmp/u4-bad.err" || bstatus=$?
build/dbtool dump "$tmp/u4-bad.db" >"$tmp/u4-bad-after.dump" 2>&1
badline=$(cat "$tmp/u4-bad.out")
baderr=$(head -n 1 "$tmp/u4-bad.err")
[ "$sstatus" -eq 0 ] && [ "$bstatus" -eq 1 ] &&
  [ "$badline" = '{"fault":"add","hash":"","name":"bad","constraint":"TYPE_MISMATCH","kind":"definition"}' ] &&
  case "$baderr" in "langc: TYPE_MISMATCH: bad: "*) true ;; *) false ;; esac &&
  cmp -s "$tmp/u4-bad-before.dump" "$tmp/u4-bad-after.dump" ||
  { echo "FAIL langc add bad-def: rc $sstatus/$bstatus out='$badline' err='$baderr'"; fail=$((fail + 1)); }
# Row 25: block-txlog rolls back the whole transaction.
dbchecks=$((dbchecks + 1))
sstatus=0
build/dbtool steps test/db/u4-block-txlog.steps "$tmp/u4-block-txlog.db" >"$tmp/u4-block-txlog.got" 2>"$tmp/u4-block-txlog.err" || sstatus=$?
[ "$sstatus" -eq 1 ] && [ ! -s "$tmp/u4-block-txlog.err" ] && cmp -s "$tmp/u4-block-txlog.got" test/db/u4-block-txlog.out ||
  { echo "FAIL dbtool steps u4-block-txlog: rc $sstatus"; fail=$((fail + 1)); }
# Row 26: held lock faults at BEGIN IMMEDIATE with empty hash and name.
dbchecks=$((dbchecks + 1))
sstatus=0
build/dbtool steps test/db/u4-busy.steps "$tmp/u4-busy.db" >"$tmp/u4-busy.got" 2>"$tmp/u4-busy.err" || sstatus=$?
[ "$sstatus" -eq 1 ] && [ ! -s "$tmp/u4-busy.err" ] && cmp -s "$tmp/u4-busy.got" test/db/u4-busy.out ||
  { echo "FAIL dbtool steps u4-busy: rc $sstatus"; fail=$((fail + 1)); }
# Row 27: langc --db normal add writes checks rows with the built-in checker hash.
dbchecks=$((dbchecks + 1))
chash=$(build/checkerhashtool hex .)
sstatus=0
got=$(build/langc --db "$tmp/u4-langc.db" add test/db/callee-a.lang 2>&1) || sstatus=$?
build/dbtool dump "$tmp/u4-langc.db" >"$tmp/u4-langc.dump" 2>&1
ccount=$(rg -c "^check [0-9a-f]{64} $chash typed ok$" "$tmp/u4-langc.dump" || echo 0)
ctotal=$(rg -c '^check ' "$tmp/u4-langc.dump" || echo 0)
[ "$sstatus" -eq 0 ] && [ "$got" = '{"defs":2,"types":1,"refs":1,"names":2,"repointed":0,"rehashed":0,"rechecked":0}' ] &&
  [ "$ccount" -eq 2 ] && [ "$ctotal" -eq 2 ] ||
  { echo "FAIL langc add checker_hash: rc $sstatus got='$got' checks=$ccount/$ctotal"; fail=$((fail + 1)); }
# Row 28: checkerhashtool list, header match, and 1-byte sensitivity on eval.c, tree.c, domain.lang and ir.h.
dbchecks=$((dbchecks + 1))
build/checkerhashtool list >"$tmp/chash.list"
{ ls src/front/*.[ch]; echo src/base/field.c; echo src/base/field.h; echo src/db/fr.c; echo src/db/fr.h; echo src/db/tree.c; echo domain/domain.lang; echo src/ir.h; } >"$tmp/chash.want"
hhash=$(rg -o '0x([0-9a-f]{2})' -r '$1' build/checker_hash.h | tr -d '\n')
mkdir -p "$tmp/chash-copy/src/front" "$tmp/chash-copy/src/db" "$tmp/chash-copy/domain"
cp -R src/front src/base "$tmp/chash-copy/src/"
cp src/db/tree.c src/db/fr.c src/db/fr.h "$tmp/chash-copy/src/db/"
cp domain/domain.lang "$tmp/chash-copy/domain/"
cp src/ir.h "$tmp/chash-copy/src/"
chcopy=$(build/checkerhashtool hex "$tmp/chash-copy")
printf ' ' >>"$tmp/chash-copy/src/front/eval.c"
cheval=$(build/checkerhashtool hex "$tmp/chash-copy")
cp src/front/eval.c "$tmp/chash-copy/src/front/eval.c"
printf ' ' >>"$tmp/chash-copy/src/db/tree.c"
chtree=$(build/checkerhashtool hex "$tmp/chash-copy")
cp src/db/tree.c "$tmp/chash-copy/src/db/tree.c"
printf ' ' >>"$tmp/chash-copy/domain/domain.lang"
chdom=$(build/checkerhashtool hex "$tmp/chash-copy")
cp domain/domain.lang "$tmp/chash-copy/domain/domain.lang"
printf ' ' >>"$tmp/chash-copy/src/ir.h"
chir=$(build/checkerhashtool hex "$tmp/chash-copy")
cmp -s "$tmp/chash.list" "$tmp/chash.want" && [ "$chash" = "$hhash" ] &&
  [ "$chcopy" = "$chash" ] && [ "$cheval" != "$chash" ] && [ "$chtree" != "$chash" ] &&
  [ "$chdom" != "$chash" ] && [ "$chir" != "$chash" ] ||
  { echo "FAIL checkerhashtool: hash=$chash hdr=$hhash copy=$chcopy eval=$cheval tree=$chtree dom=$chdom ir=$chir"; fail=$((fail + 1)); }
# S3 U5 canonical tree decoder and term printer (dbtool print).
u5_roundtrip() {
  u5mode=$1
  u5name=$2
  u5f="test/db/$u5name"
  u5db="$tmp/u5-$u5name.db"
  u5want="$tmp/u5-$u5name.want"
  u5out="$tmp/u5-$u5name.lang"
  u5got="$tmp/u5-$u5name.got"
  u5dump="$tmp/u5-$u5name.dump"
  rm -f "$u5db" "$u5want" "$u5out" "$u5got" "$u5dump"
  if [ "$u5mode" = "kit" ]; then
    build/dbtool hash-kit "$u5f" >"$u5want" 2>"$tmp/u5-$u5name.err" || return 1
    build/langc --kit --db "$u5db" add "$u5f" >/dev/null 2>"$tmp/u5-$u5name.err" || return 1
  else
    build/dbtool hash "$u5f" >"$u5want" 2>"$tmp/u5-$u5name.err" || return 1
    build/langc --db "$u5db" add "$u5f" >/dev/null 2>"$tmp/u5-$u5name.err" || return 1
  fi
  : >"$u5out"
  while read -r u5h u5th u5def; do
    build/dbtool print "$u5db" "$u5def" >>"$u5out" 2>"$tmp/u5-$u5name.perr" || return 1
  done <"$u5want"
  if [ "$u5mode" = "kit" ]; then
    build/dbtool hash-kit "$u5out" >"$u5got" 2>"$tmp/u5-$u5name.herr" || return 1
  else
    build/dbtool hash "$u5out" >"$u5got" 2>"$tmp/u5-$u5name.herr" || return 1
  fi
  cmp -s "$u5want" "$u5got" || return 1
  build/dbtool dump "$u5db" >"$u5dump" 2>&1 || return 1
  while read -r u5h u5th u5def; do
    rg -q "^def $u5h term [0-9]+ $u5th$" "$u5dump" || return 1
  done <"$u5want"
  return 0
}
# Row 29: guest print round-trip for base.lang, callee-a.lang and types.lang.
dbchecks=$((dbchecks + 1))
u5_roundtrip guest base.lang && u5_roundtrip guest callee-a.lang && u5_roundtrip guest types.lang ||
  { echo "FAIL dbtool print round-trip base/callee-a/types"; fail=$((fail + 1)); }
# Row 30: guest print round-trip for cover.lang (all 29 definitions).
dbchecks=$((dbchecks + 1))
u5_roundtrip guest cover.lang ||
  { echo "FAIL dbtool print round-trip cover.lang"; fail=$((fail + 1)); }
# Row 31: kit print round-trip for words.lang and cover-kit.lang.
dbchecks=$((dbchecks + 1))
u5_roundtrip kit words.lang && u5_roundtrip kit cover-kit.lang ||
  { echo "FAIL dbtool print round-trip words/cover-kit"; fail=$((fail + 1)); }
# Row 32: u5-shadow.lang fresh binder names skip taken definition names and keep hashes.
dbchecks=$((dbchecks + 1))
u5_roundtrip guest u5-shadow.lang && cmp -s "$tmp/u5-u5-shadow.lang.lang" test/db/u5-shadow.out ||
  { echo "FAIL dbtool print u5-shadow"; fail=$((fail + 1)); }
# Row 33: u5-forms.lang nested app, PLAM head and left/right arrow grouping round-trip.
dbchecks=$((dbchecks + 1))
u5_roundtrip guest u5-forms.lang ||
  { echo "FAIL dbtool print u5-forms"; fail=$((fail + 1)); }
# Row 34: u5-words.lang full-width U256 and Addr words round-trip.
dbchecks=$((dbchecks + 1))
u5_roundtrip kit u5-words.lang ||
  { echo "FAIL dbtool print u5-words"; fail=$((fail + 1)); }
# Row 35: dbtool print refuses an unknown name on stderr with exit 1.
dbchecks=$((dbchecks + 1))
pstatus=0
build/dbtool print "$tmp/u5-base.lang.db" missingDef >"$tmp/u5-miss.out" 2>"$tmp/u5-miss.err" || pstatus=$?
pmiss=$(cat "$tmp/u5-miss.err")
[ "$pstatus" -eq 1 ] && [ ! -s "$tmp/u5-miss.out" ] && [ "$pmiss" = "dbtool: print missingDef: unknown name" ] ||
  { echo "FAIL dbtool print unknown: rc $pstatus err='$pmiss'"; fail=$((fail + 1)); }
# Row 36: src/db/export.c has no default arm in any switch.
dbchecks=$((dbchecks + 1))
if rg -n 'default:' src/db/export.c >/dev/null; then
  echo "FAIL src/db/export.c: forbidden default arm"
  fail=$((fail + 1))
fi
# S3 U6 program export and round trip (gate fact 1).
u6_roundtrip() {
  u6kit=$1
  u6f=$2
  u6tag=$3
  u6d="$tmp/u6-$u6tag"
  rm -rf "$u6d"
  mkdir -p "$u6d/d1" "$u6d/d2"
  build/langc $u6kit --db "$u6d/a.db" add "$u6f" >"$u6d/add1.out" 2>"$u6d/add1.err" || return 1
  build/langc $u6kit --db "$u6d/a.db" export "$u6d/d1" >"$u6d/exp1.out" 2>"$u6d/exp1.err" || return 1
  [ ! -s "$u6d/exp1.err" ] || return 1
  build/langc $u6kit --db "$u6d/b.db" add "$u6d/d1/program.lang" >"$u6d/add2.out" 2>"$u6d/add2.err" || return 1
  build/dbtool dump "$u6d/a.db" >"$u6d/a.dump" 2>"$u6d/a.derr" || return 1
  build/dbtool dump "$u6d/b.db" >"$u6d/b.dump" 2>"$u6d/b.derr" || return 1
  cmp -s "$u6d/a.dump" "$u6d/b.dump" || return 1
  build/langc $u6kit --db "$u6d/b.db" export "$u6d/d2" >"$u6d/exp2.out" 2>"$u6d/exp2.err" || return 1
  [ ! -s "$u6d/exp2.err" ] || return 1
  cmp -s "$u6d/d1/program.lang" "$u6d/d2/program.lang" || return 1
  return 0
}
u6_refuse_shape() {
  u6kit=$1
  u6f=$2
  u6tag=$3
  u6pat=$4
  u6d="$tmp/u6-$u6tag"
  rm -rf "$u6d"
  mkdir -p "$u6d/d1"
  build/langc $u6kit --db "$u6d/a.db" add "$u6f" >"$u6d/add1.out" 2>"$u6d/add1.err" || return 1
  u6rc=0
  build/langc $u6kit --db "$u6d/a.db" export "$u6d/d1" >"$u6d/exp1.out" 2>"$u6d/exp1.err" || u6rc=$?
  [ "$u6rc" -eq 1 ] && [ ! -s "$u6d/exp1.err" ] && [ ! -e "$u6d/d1/program.lang" ] &&
    rg -q "$u6pat" "$u6d/exp1.out"
}
u6_bare_type_infer() {
  u6kit=$1
  u6f=$2
  u6tag=$3
  u6d="$tmp/u6-$u6tag"
  rm -rf "$u6d"
  mkdir -p "$u6d/d1"
  build/langc $u6kit --db "$u6d/a.db" add "$u6f" >"$u6d/add1.out" 2>"$u6d/add1.err" || return 1
  build/langc $u6kit --db "$u6d/a.db" export "$u6d/d1" >"$u6d/exp1.out" 2>"$u6d/exp1.err" || return 1
  [ ! -s "$u6d/exp1.err" ] || return 1
  u6rc=0
  build/langc $u6kit --db "$u6d/b.db" add "$u6d/d1/program.lang" >"$u6d/add2.out" 2>"$u6d/add2.err" || u6rc=$?
  [ "$u6rc" -eq 1 ] && rg -q '"constraint":"TYPE_INFER"' "$u6d/add2.out"
}
# Row 37: gate fact 1 on callee-a.lang (dependency order: zeta before alpha, counts 2/2).
dbchecks=$((dbchecks + 1))
u6_roundtrip "" test/db/callee-a.lang callee &&
  [ "$(cat "$tmp/u6-callee/exp1.out")" = '{"names":2,"defs":2}' ] &&
  case "$(head -n 1 "$tmp/u6-callee/d1/program.lang")" in "def zeta "*) true ;; *) false ;; esac ||
  { echo "FAIL langc export callee-a"; fail=$((fail + 1)); }
# Row 38: 2 names for 1 hash (u6-alias.lang: counts 3/2, both names emitted, round trip).
dbchecks=$((dbchecks + 1))
u6_roundtrip "" test/db/u6-alias.lang alias &&
  [ "$(cat "$tmp/u6-alias/exp1.out")" = '{"names":3,"defs":2}' ] &&
  rg -q '^def dupA ' "$tmp/u6-alias/d1/program.lang" &&
  rg -q '^def dupB ' "$tmp/u6-alias/d1/program.lang" &&
  rg -q '^def callDup ' "$tmp/u6-alias/d1/program.lang" ||
  { echo "FAIL langc export u6-alias"; fail=$((fail + 1)); }
# Row 39 checks 26 of 40 guest examples by round trip.
# The other rows cover 8 state cases, 1 internal op and 5 bare lambdas.
dbchecks=$((dbchecks + 1))
u6g_acc=0
u6g_ok=0
u6g_ref=0
u6g_bare=0
u6g_bad=0
for u6ex in examples/*.lang; do
  u6b=$(basename "$u6ex")
  rm -f "$tmp/u6-gchk.db"
  if build/langc --db "$tmp/u6-gchk.db" add "$u6ex" >/dev/null 2>&1; then
    u6g_acc=$((u6g_acc + 1))
    case "$u6b" in
      contract.lang|events.lang|lists.lang|map.lang|refusal.lang|residuals.lang|state-no-history.lang|storage.lang)
        if u6_refuse_shape "" "$u6ex" "g-$u6b" '"fault":"export".*"constraint":"no surface form: unknown (family|constructor|projection constructor)","kind":"definition"'; then
          u6g_ref=$((u6g_ref + 1))
        else
          echo "FAIL langc export guest state $u6b"
          u6g_bad=$((u6g_bad + 1))
        fi
        ;;
      cocell.lang)
        if u6_refuse_shape "" "$u6ex" "g-$u6b" '"fault":"export".*"constraint":"no surface form: internal op","kind":"definition"'; then
          u6g_ref=$((u6g_ref + 1))
        else
          echo "FAIL langc export guest $u6b"
          u6g_bad=$((u6g_bad + 1))
        fi
        ;;
      dao.lang|dao3.lang|oneuse.lang|orbit.lang|trace.lang)
        if u6_bare_type_infer "" "$u6ex" "g-$u6b"; then
          u6g_bare=$((u6g_bare + 1))
        else
          echo "FAIL langc export guest $u6b"
          u6g_bad=$((u6g_bad + 1))
        fi
        ;;
      *)
        if u6_roundtrip "" "$u6ex" "g-$u6b"; then
          u6g_ok=$((u6g_ok + 1))
        else
          echo "FAIL langc export guest round trip $u6b"
          u6g_bad=$((u6g_bad + 1))
        fi
        ;;
    esac
  fi
done
echo "db: examples guest $u6g_acc round trip $u6g_ok"
[ "$u6g_acc" -eq 40 ] && [ "$u6g_ok" -eq 26 ] && [ "$u6g_ref" -eq 9 ] && [ "$u6g_bare" -eq 5 ] && [ "$u6g_bad" -eq 0 ] ||
  { echo "FAIL langc export examples guest: acc=$u6g_acc ok=$u6g_ok ref=$u6g_ref bare=$u6g_bare bad=$u6g_bad"; fail=$((fail + 1)); }
# Row 40 checks 29 of 50 kit examples by round trip.
# The other rows cover 11 state cases, 4 finCase cases, 1 internal op and 5 bare lambdas.
# Use the same univalence fixture as the uaAt9 evaluation.
ua_example=""
if ! command -v errgrep >/dev/null 2>&1; then
  echo "FAIL langc export examples kit: errgrep not found on PATH"
  fail=$((fail + 1))
else
  ua_rc=0
  ua_stem=$(errgrep ' uaAt9 =>' test/eval/expect.txt --fields 1 2>/dev/null) || ua_rc=$?
  if [ "$ua_rc" -ne 0 ] || [ -z "$ua_stem" ] || [ ! -f "examples/$ua_stem.lang" ]; then
    echo "FAIL langc export examples kit: univalence fixture lookup failed (rc=$ua_rc, got='$ua_stem')"
    fail=$((fail + 1))
  else
    ua_example="$ua_stem.lang"
  fi
fi
dbchecks=$((dbchecks + 1))
u6k_acc=0
u6k_ok=0
u6k_ref=0
u6k_bare=0
u6k_bad=0
for u6ex in examples/*.lang; do
  u6b=$(basename "$u6ex")
  rm -f "$tmp/u6-kchk.db"
  if build/langc --kit --db "$tmp/u6-kchk.db" add "$u6ex" >/dev/null 2>&1; then
    u6k_acc=$((u6k_acc + 1))
    case "$u6b" in
      contract.lang|events.lang|fits.lang|lists.lang|map.lang|refusal.lang|residuals.lang|retainer.lang|state-aliases.lang|state-no-history.lang|storage.lang)
        if u6_refuse_shape "--kit" "$u6ex" "k-$u6b" '"fault":"export".*"constraint":"no surface form: unknown (family|constructor|projection constructor)","kind":"definition"'; then
          u6k_ref=$((u6k_ref + 1))
        else
          echo "FAIL langc export kit state $u6b"
          u6k_bad=$((u6k_bad + 1))
        fi
        ;;
      circle.lang|"$ua_example"|trunc.lang|univ.lang)
        if u6_refuse_shape "--kit" "$u6ex" "k-$u6b" '"fault":"export".*"constraint":"no surface form: finCase","kind":"definition"'; then
          u6k_ref=$((u6k_ref + 1))
        else
          echo "FAIL langc export kit finCase $u6b"
          u6k_bad=$((u6k_bad + 1))
        fi
        ;;
      cocell.lang)
        if u6_refuse_shape "--kit" "$u6ex" "k-$u6b" '"fault":"export".*"constraint":"no surface form: internal op","kind":"definition"'; then
          u6k_ref=$((u6k_ref + 1))
        else
          echo "FAIL langc export kit internal $u6b"
          u6k_bad=$((u6k_bad + 1))
        fi
        ;;
      dao.lang|dao3.lang|oneuse.lang|orbit.lang|trace.lang)
        if u6_bare_type_infer "--kit" "$u6ex" "k-$u6b"; then
          u6k_bare=$((u6k_bare + 1))
        else
          echo "FAIL langc export kit bare $u6b"
          u6k_bad=$((u6k_bad + 1))
        fi
        ;;
      *)
        if u6_roundtrip "--kit" "$u6ex" "k-$u6b"; then
          u6k_ok=$((u6k_ok + 1))
        else
          echo "FAIL langc export kit round trip $u6b"
          u6k_bad=$((u6k_bad + 1))
        fi
        ;;
    esac
  fi
done
echo "db: examples kit $u6k_acc round trip $u6k_ok"
[ "$u6k_acc" -eq 50 ] && [ "$u6k_ok" -eq 29 ] && [ "$u6k_ref" -eq 16 ] && [ "$u6k_bare" -eq 5 ] && [ "$u6k_bad" -eq 0 ] ||
  { echo "FAIL langc export examples kit: acc=$u6k_acc ok=$u6k_ok ref=$u6k_ref bare=$u6k_bare bad=$u6k_bad"; fail=$((fail + 1)); }
# Row 41: output is the database (rc 1, exact fault line, no stderr, database bytes unchanged).
dbchecks=$((dbchecks + 1))
mkdir -p "$tmp/u6-col"
cp "$tmp/u6-callee/a.db" "$tmp/u6-col/program.lang"
u6colrc=0
build/langc --db "$tmp/u6-col/program.lang" export "$tmp/u6-col" >"$tmp/u6-col.out" 2>"$tmp/u6-col.err" || u6colrc=$?
[ "$u6colrc" -eq 1 ] && [ ! -s "$tmp/u6-col.err" ] &&
  [ "$(cat "$tmp/u6-col.out")" = '{"fault":"export","hash":"","name":"","constraint":"output is the database","kind":"db"}' ] &&
  cmp -s "$tmp/u6-callee/a.db" "$tmp/u6-col/program.lang" ||
  { echo "FAIL langc export output collision: rc=$u6colrc out=$(cat "$tmp/u6-col.out")"; fail=$((fail + 1)); }
# Row 42: missing DIR and DIR/program.lang as a directory (rc 1, cannot open output, no file made).
dbchecks=$((dbchecks + 1))
u6ndrc=0
build/langc --db "$tmp/u6-callee/a.db" export "$tmp/u6-nodir" >"$tmp/u6-nodir.out" 2>"$tmp/u6-nodir.err" || u6ndrc=$?
mkdir -p "$tmp/u6-isdir/program.lang"
u6idrc=0
build/langc --db "$tmp/u6-callee/a.db" export "$tmp/u6-isdir" >"$tmp/u6-isdir.out" 2>"$tmp/u6-isdir.err" || u6idrc=$?
u6openwant='{"fault":"export","hash":"","name":"","constraint":"cannot open output","kind":"db"}'
[ "$u6ndrc" -eq 1 ] && [ ! -s "$tmp/u6-nodir.err" ] && [ ! -e "$tmp/u6-nodir" ] &&
  [ "$(cat "$tmp/u6-nodir.out")" = "$u6openwant" ] &&
  [ "$u6idrc" -eq 1 ] && [ ! -s "$tmp/u6-isdir.err" ] && [ -d "$tmp/u6-isdir/program.lang" ] &&
  [ "$(cat "$tmp/u6-isdir.out")" = "$u6openwant" ] ||
  { echo "FAIL langc export bad output dir: rc=$u6ndrc/$u6idrc"; fail=$((fail + 1)); }
# Row 43: refused shapes give rc 1, D-5 fault line, no stderr, and NO program.lang.
dbchecks=$((dbchecks + 1))
u6_refuse_shape "--kit" examples/circle.lang r43-fin '^\{"fault":"export","hash":"[0-9a-f]{64}","name":"code2","constraint":"no surface form: finCase","kind":"definition"\}$' &&
  u6_refuse_shape "" examples/cocell.lang r43-int '^\{"fault":"export","hash":"[0-9a-f]{64}","name":"lawAssoc","constraint":"no surface form: internal op","kind":"definition"\}$' &&
  u6_refuse_shape "--kit" examples/storage.lang r43-fam '^\{"fault":"export","hash":"[0-9a-f]{64}","name":"init","constraint":"no surface form: unknown family","kind":"definition"\}$' ||
  { echo "FAIL langc export refused shapes"; fail=$((fail + 1)); }
# S3 U7 rename and the 8 query forms (gate fact 2).
u7_rename_check() {
  u7f=$1; u7old=$2; u7new=$3; u7tag=$4
  u7d="$tmp/u7-$u7tag"
  rm -rf "$u7d"
  mkdir -p "$u7d"
  build/langc --db "$u7d/a.db" add "$u7f" >"$u7d/add.out" 2>"$u7d/add.err" || return 1
  build/dbtool dump "$u7d/a.db" >"$u7d/before.dump" 2>"$u7d/before.err" || return 1
  build/dbtool rename "$u7d/a.db" "$u7old" "$u7new" >"$u7d/ren.out" 2>"$u7d/ren.err" || return 1
  [ ! -s "$u7d/ren.err" ] || return 1
  printf '%s\n%s\n' '{"defs":0,"types":0,"refs":0,"names":1,"repointed":0,"rehashed":0,"rechecked":0}' 'changes 2' >"$u7d/ren.want"
  cmp -s "$u7d/ren.want" "$u7d/ren.out" || return 1
  build/dbtool dump "$u7d/a.db" >"$u7d/after.dump" 2>"$u7d/after.err" || return 1
  rg '^(def|ref|check) ' "$u7d/before.dump" >"$u7d/before.drc"
  rg '^(def|ref|check) ' "$u7d/after.dump" >"$u7d/after.drc"
  cmp -s "$u7d/before.drc" "$u7d/after.drc" || return 1
  rg '^name ' "$u7d/before.dump" >"$u7d/before.names"
  rg '^name ' "$u7d/after.dump" >"$u7d/after.names"
  ! cmp -s "$u7d/before.names" "$u7d/after.names" || return 1
  awk -v o="$u7old" -v n="$u7new" '$2 == "program" && $3 == o { $3 = n } { print }' "$u7d/before.names" | LC_ALL=C sort >"$u7d/want.names"
  LC_ALL=C sort "$u7d/after.names" >"$u7d/got.names"
  cmp -s "$u7d/want.names" "$u7d/got.names" || return 1
  [ "$(tail -n 1 "$u7d/before.dump")" = "txlog 1" ] &&
    [ "$(tail -n 1 "$u7d/after.dump")" = "txlog 2" ]
}
u7_q() {
  u7k=$1; u7db=$2; u7wrc=$3; u7wfile=$4; u7form=$5; u7arg=$6
  u7rc=0
  build/langc $u7k --db "$u7db" query "$u7form" "$u7arg" >"$tmp/u7-q.out" 2>"$tmp/u7-q.err" || u7rc=$?
  [ "$u7rc" -eq "$u7wrc" ] || return 1
  if [ "$u7wrc" -ne 2 ]; then
    [ ! -s "$tmp/u7-q.err" ] || return 1
  fi
  cmp -s "$u7wfile" "$tmp/u7-q.out"
}
: >"$tmp/u7-empty"
# Row 44: gate fact 2 rename (dump diff + changes 2 on 3-def and 30-def databases).
dbchecks=$((dbchecks + 1))
u7_rename_check test/db/u7-chain.lang a a2 r44-3 &&
  u7_rename_check test/db/u7-thirty.lang d01 d01r r44-30 ||
  { echo "FAIL rename gate fact 2 (3-def/30-def)"; fail=$((fail + 1)); }
# Row 45: langc rename CLI, refusals (no name, name taken, same name, unchanged dump), and history order.
dbchecks=$((dbchecks + 1))
u7r45="$tmp/u7-r45"
mkdir -p "$u7r45"
u7calh=$(build/dbtool hash test/db/callee-a.lang)
u7halpha=$(printf '%s\n' "$u7calh" | awk '$3 == "alpha" { print $1 }')
build/langc --db "$u7r45/a.db" add test/db/callee-a.lang >"$u7r45/add.out" 2>"$u7r45/add.err"
u7r0=0; build/langc --db "$u7r45/a.db" rename alpha beta >"$u7r45/r0.out" 2>"$u7r45/r0.err" || u7r0=$?
build/dbtool dump "$u7r45/a.db" >"$u7r45/after.dump"
u7r1=0; build/langc --db "$u7r45/a.db" rename alpha gamma >"$u7r45/r1.out" 2>"$u7r45/r1.err" || u7r1=$?
build/dbtool dump "$u7r45/a.db" >"$u7r45/d1.dump"
u7r2=0; build/langc --db "$u7r45/a.db" rename beta zeta >"$u7r45/r2.out" 2>"$u7r45/r2.err" || u7r2=$?
build/dbtool dump "$u7r45/a.db" >"$u7r45/d2.dump"
u7r3=0; build/langc --db "$u7r45/a.db" rename beta beta >"$u7r45/r3.out" 2>"$u7r45/r3.err" || u7r3=$?
build/dbtool dump "$u7r45/a.db" >"$u7r45/d3.dump"
printf '%s\n%s\n' \
  '{"id":1,"verb":"add","names":["zeta","alpha"],"counts":{"defs":2,"types":1,"refs":1,"names":2,"repointed":0,"rehashed":0,"rechecked":0}}' \
  '{"id":2,"verb":"rename","names":["alpha","beta"],"counts":{"defs":0,"types":0,"refs":0,"names":1,"repointed":0,"rehashed":0,"rechecked":0}}' >"$u7r45/ha.want"
printf '%s\n' \
  '{"id":2,"verb":"rename","names":["alpha","beta"],"counts":{"defs":0,"types":0,"refs":0,"names":1,"repointed":0,"rehashed":0,"rechecked":0}}' >"$u7r45/hb.want"
[ "$u7r0" -eq 0 ] && [ ! -s "$u7r45/r0.err" ] &&
  [ "$(cat "$u7r45/r0.out")" = '{"defs":0,"types":0,"refs":0,"names":1,"repointed":0,"rehashed":0,"rechecked":0}' ] &&
  [ "$u7r1" -eq 1 ] && [ ! -s "$u7r45/r1.err" ] &&
  [ "$(cat "$u7r45/r1.out")" = '{"fault":"rename","hash":"","name":"alpha","constraint":"no name","kind":"definition"}' ] &&
  cmp -s "$u7r45/after.dump" "$u7r45/d1.dump" &&
  [ "$u7r2" -eq 1 ] && [ ! -s "$u7r45/r2.err" ] &&
  [ "$(cat "$u7r45/r2.out")" = "{\"fault\":\"rename\",\"hash\":\"$u7halpha\",\"name\":\"zeta\",\"constraint\":\"name taken\",\"kind\":\"definition\"}" ] &&
  cmp -s "$u7r45/after.dump" "$u7r45/d2.dump" &&
  [ "$u7r3" -eq 1 ] && [ ! -s "$u7r45/r3.err" ] &&
  [ "$(cat "$u7r45/r3.out")" = "{\"fault\":\"rename\",\"hash\":\"$u7halpha\",\"name\":\"beta\",\"constraint\":\"same name\",\"kind\":\"definition\"}" ] &&
  cmp -s "$u7r45/after.dump" "$u7r45/d3.dump" &&
  u7_q "" "$u7r45/a.db" 0 "$u7r45/ha.want" history alpha &&
  u7_q "" "$u7r45/a.db" 0 "$u7r45/hb.want" history beta &&
  u7_q "" "$u7r45/a.db" 0 "$tmp/u7-empty" history nosuch ||
  { echo "FAIL langc rename refusals and history"; fail=$((fail + 1)); }
# Row 46: query name, hash, refs, callers (1 hop), dependents (transitive) on u7-chain.lang and u6-alias.lang.
build/dbtool rename-names "$u7r45/a.db" beta ||
  { echo "FAIL rename invalid surface names"; fail=$((fail + 1)); }
dbchecks=$((dbchecks + 1))
u7c="$tmp/u7-chain"
mkdir -p "$u7c"
build/langc --db "$u7c/a.db" add test/db/u7-chain.lang >"$u7c/add.out" 2>"$u7c/add.err"
u7ch=$(build/dbtool hash test/db/u7-chain.lang)
u7ha=$(printf '%s\n' "$u7ch" | awk '$3 == "a" { print $1 }')
u7hb=$(printf '%s\n' "$u7ch" | awk '$3 == "b" { print $1 }')
u7hc=$(printf '%s\n' "$u7ch" | awk '$3 == "c" { print $1 }')
u7th=$(printf '%s\n' "$u7ch" | awk '$3 == "a" { print $2 }')
u7ha_up=$(printf '%s' "$u7ha" | tr 'a-f' 'A-F')
u7th_up=$(printf '%s' "$u7th" | tr 'a-f' 'A-F')
u7al="$tmp/u7-alias"
mkdir -p "$u7al"
build/langc --db "$u7al/a.db" add test/db/u6-alias.lang >"$u7al/add.out" 2>"$u7al/add.err"
u7alh=$(build/dbtool hash test/db/u6-alias.lang)
u7hdup=$(printf '%s\n' "$u7alh" | awk '$3 == "dupA" { print $1 }')
u7tdup=$(printf '%s\n' "$u7alh" | awk '$3 == "dupA" { print $2 }')
printf '{"name":"a","hash":"%s","kind":"term"}\n' "$u7ha" >"$u7c/name-a.want"
printf '{"fault":"query","hash":"","name":"nosuch","constraint":"no name","kind":"definition"}\n' >"$u7c/no-name.want"
printf '{"hash":"%s","kind":"term","type":"%s","names":["a"]}\n' "$u7ha" "$u7th" >"$u7c/hash-a.want"
printf '{"hash":"%s","kind":"type","type":"","names":[]}\n' "$u7th" >"$u7c/hash-th.want"
printf '{"hash":"%s","kind":"term","type":"%s","names":["dupA","dupB"]}\n' "$u7hdup" "$u7tdup" >"$u7c/hash-dup.want"
printf '{"fault":"query","hash":"","name":"","constraint":"bad hash","kind":"definition"}\n' >"$u7c/bad-hash.want"
u7zero="0000000000000000000000000000000000000000000000000000000000000000"
printf '{"fault":"query","hash":"%s","name":"","constraint":"no def","kind":"definition"}\n' "$u7zero" >"$u7c/no-def.want"
printf '{"name":"a","hash":"%s"}\n' "$u7ha" >"$u7c/row-a.want"
printf '{"name":"b","hash":"%s"}\n' "$u7hb" >"$u7c/row-b.want"
printf '{"name":"c","hash":"%s"}\n' "$u7hc" >"$u7c/row-c.want"
printf '{"name":"b","hash":"%s"}\n{"name":"c","hash":"%s"}\n' "$u7hb" "$u7hc" >"$u7c/dep-a.want"
u7_q "" "$u7c/a.db" 0 "$u7c/name-a.want" name a &&
  u7_q "" "$u7c/a.db" 1 "$u7c/no-name.want" name nosuch &&
  u7_q "" "$u7c/a.db" 0 "$u7c/hash-a.want" hash "$u7ha" &&
  u7_q "" "$u7c/a.db" 0 "$u7c/hash-a.want" hash "$u7ha_up" &&
  u7_q "" "$u7c/a.db" 0 "$u7c/hash-th.want" hash "$u7th" &&
  u7_q "" "$u7al/a.db" 0 "$u7c/hash-dup.want" hash "$u7hdup" &&
  u7_q "" "$u7c/a.db" 1 "$u7c/bad-hash.want" hash 00 &&
  u7_q "" "$u7c/a.db" 1 "$u7c/no-def.want" hash "$u7zero" &&
  u7_q "" "$u7c/a.db" 0 "$u7c/row-b.want" refs "$u7hc" &&
  u7_q "" "$u7c/a.db" 0 "$u7c/row-a.want" refs "$u7hb" &&
  u7_q "" "$u7c/a.db" 0 "$tmp/u7-empty" refs "$u7ha" &&
  u7_q "" "$u7c/a.db" 0 "$tmp/u7-empty" refs "$u7th" &&
  u7_q "" "$u7c/a.db" 0 "$u7c/row-b.want" callers "$u7ha" &&
  u7_q "" "$u7c/a.db" 0 "$u7c/row-c.want" callers "$u7hb" &&
  u7_q "" "$u7c/a.db" 0 "$tmp/u7-empty" callers "$u7hc" &&
  u7_q "" "$u7c/a.db" 0 "$u7c/dep-a.want" dependents "$u7ha" &&
  u7_q "" "$u7c/a.db" 0 "$u7c/row-c.want" dependents "$u7hb" &&
  u7_q "" "$u7c/a.db" 0 "$tmp/u7-empty" dependents "$u7hc" ||
  { echo "FAIL query name/hash/refs/callers/dependents"; fail=$((fail + 1)); }
# Row 47: query type on a term row (export_type_text) and on a type row (no type).
dbchecks=$((dbchecks + 1))
printf '{"hash":"%s","type":"%s","type_text":"((x0 : Unit) -> (x1 : Unit) -> PathP (fun (x2 : I) => Unit) x0 x1) -> Unit"}\n' "$u7ha" "$u7th" >"$u7c/type-a.want"
printf '{"fault":"query","hash":"%s","name":"","constraint":"no type","kind":"definition"}\n' "$u7th" >"$u7c/no-type.want"
u7_q "" "$u7c/a.db" 0 "$u7c/type-a.want" type "$u7ha" &&
  u7_q "" "$u7c/a.db" 1 "$u7c/no-type.want" type "$u7th" ||
  { echo "FAIL query type"; fail=$((fail + 1)); }
# Row 48: query find-by-signature (hex, alias isProp Unit -> Unit, normalised text, kit mode, faults) and defs_type plan.
dbchecks=$((dbchecks + 1))
printf '{"name":"a","hash":"%s"}\n{"name":"b","hash":"%s"}\n{"name":"c","hash":"%s"}\n' "$u7ha" "$u7hb" "$u7hc" >"$u7c/sig-abc.want"
printf '{"fault":"query","hash":"","name":"","constraint":"bad signature","kind":"definition"}\n' >"$u7c/bad-sig.want"
u7kit="$tmp/u7-kit"
mkdir -p "$u7kit"
build/langc --kit --db "$u7kit/a.db" add test/db/cover-kit.lang >"$u7kit/add.out" 2>"$u7kit/add.err"
u7kh=$(build/dbtool hash-kit test/db/cover-kit.lang)
u7hn0=$(printf '%s\n' "$u7kh" | awk '$3 == "n0" { print $1 }')
u7hn1=$(printf '%s\n' "$u7kh" | awk '$3 == "n1" { print $1 }')
printf '{"name":"n0","hash":"%s"}\n{"name":"n1","hash":"%s"}\n' "$u7hn0" "$u7hn1" >"$u7kit/sig-nat.want"
u7planrc=0
build/dbtool plan "$u7c/a.db" >"$u7c/plan.out" 2>"$u7c/plan.err" || u7planrc=$?
u7_q "" "$u7c/a.db" 0 "$u7c/sig-abc.want" find-by-signature "$u7th" &&
  u7_q "" "$u7c/a.db" 0 "$u7c/sig-abc.want" find-by-signature "$u7th_up" &&
  u7_q "" "$u7c/a.db" 0 "$u7c/sig-abc.want" find-by-signature "isProp Unit -> Unit" &&
  u7_q "" "$u7c/a.db" 0 "$u7c/sig-abc.want" find-by-signature "((x0 : Unit) -> (x1 : Unit) -> PathP (fun (x2 : I) => Unit) x0 x1) -> Unit" &&
  u7_q "" "$u7c/a.db" 0 "$tmp/u7-empty" find-by-signature "Unit" &&
  u7_q "" "$u7c/a.db" 1 "$u7c/bad-sig.want" find-by-signature "((" &&
  u7_q "" "$u7c/a.db" 1 "$u7c/bad-sig.want" find-by-signature "NotAType" &&
  u7_q "" "$u7c/a.db" 1 "$u7c/bad-sig.want" find-by-signature "Unit := unit" &&
  u7_q "--kit" "$u7kit/a.db" 0 "$u7kit/sig-nat.want" find-by-signature "Nat" &&
  u7_q "" "$u7kit/a.db" 0 "$u7kit/sig-nat.want" find-by-signature "Nat" &&
  u7_q "" "$u7kit/a.db" 1 "$u7c/bad-sig.want" find-by-signature "Fin 2" &&
  [ "$u7planrc" -eq 0 ] && [ ! -s "$u7c/plan.err" ] && rg -q 'defs_type' "$u7c/plan.out" ||
  { echo "FAIL query find-by-signature and defs_type plan"; fail=$((fail + 1)); }
# Row 49: unknown query form and bad arg count give exit 2 and empty stdout.
dbchecks=$((dbchecks + 1))
u7badarg=0
build/langc --db "$u7c/a.db" query name >"$u7c/badarg.out" 2>"$u7c/badarg.err" || u7badarg=$?
u7_q "" "$u7c/a.db" 2 "$tmp/u7-empty" bogus x &&
  [ "$u7badarg" -eq 2 ] && [ ! -s "$u7c/badarg.out" ] ||
  { echo "FAIL query unknown form / bad arg count"; fail=$((fail + 1)); }
# Row 50: export_text with a keep list (subset and all) via dbtool keep.
dbchecks=$((dbchecks + 1))
u7k1rc=0
build/dbtool keep "$u7c/a.db" "$u7hb" >"$u7c/keep-b.out" 2>"$u7c/keep-b.err" || u7k1rc=$?
u7k2rc=0
build/dbtool keep "$u7c/a.db" >"$u7c/keep-all.lang" 2>"$u7c/keep-all.err" || u7k2rc=$?
build/langc --db "$u7c/keep-rt.db" add "$u7c/keep-all.lang" >"$u7c/keep-add.out" 2>"$u7c/keep-add.err"
build/dbtool dump "$u7c/a.db" >"$u7c/orig.dump"
build/dbtool dump "$u7c/keep-rt.db" >"$u7c/keep-rt.dump"
[ "$u7k1rc" -eq 0 ] && [ ! -s "$u7c/keep-b.err" ] &&
  [ "$(wc -l <"$u7c/keep-b.out" | tr -d ' ')" -eq 1 ] &&
  rg -q '^def b : ' "$u7c/keep-b.out" &&
  rg -q '=> a ' "$u7c/keep-b.out" &&
  ! rg -q '^def (a|c) ' "$u7c/keep-b.out" &&
  [ "$u7k2rc" -eq 0 ] && [ ! -s "$u7c/keep-all.err" ] &&
  [ "$(wc -l <"$u7c/keep-all.lang" | tr -d ' ')" -eq 3 ] &&
  cmp -s "$u7c/orig.dump" "$u7c/keep-rt.dump" ||
  { echo "FAIL dbtool keep (export_text)"; fail=$((fail + 1)); }
# Row 51: U8 gate fact 3 (rehash level 1 and 2, recheck 1, live rows match fresh DB).
dbchecks=$((dbchecks + 1))
sstatus=0
build/dbtool steps test/db/u8-fact3.steps "$tmp/u8-fact3.db" >"$tmp/u8-fact3.got" 2>"$tmp/u8-fact3.err" || sstatus=$?
printf 'checker 1111111111111111111111111111111111111111111111111111111111111111\nadd test/db/u8-full2.lang\n' >"$tmp/u8-fresh2.steps"
fstatus=0
build/dbtool steps "$tmp/u8-fresh2.steps" "$tmp/u8-fresh2.db" >"$tmp/u8-fresh2.got" 2>"$tmp/u8-fresh2.err" || fstatus=$?
l1status=0
build/dbtool live "$tmp/u8-fact3.db" >"$tmp/u8-fact3.live" 2>"$tmp/u8-fact3-live.err" || l1status=$?
l2status=0
build/dbtool live "$tmp/u8-fresh2.db" >"$tmp/u8-fresh2.live" 2>"$tmp/u8-fresh2-live.err" || l2status=$?
[ "$sstatus" -eq 0 ] && [ ! -s "$tmp/u8-fact3.err" ] && cmp -s "$tmp/u8-fact3.got" test/db/u8-fact3.out &&
  [ "$fstatus" -eq 0 ] && [ ! -s "$tmp/u8-fresh2.err" ] &&
  [ "$l1status" -eq 0 ] && [ ! -s "$tmp/u8-fact3-live.err" ] &&
  [ "$l2status" -eq 0 ] && [ ! -s "$tmp/u8-fresh2-live.err" ] &&
  [ -s "$tmp/u8-fact3.live" ] && ! rg -q '^(unfold|unfolds) ' "$tmp/u8-fact3.live" &&
  cmp -s "$tmp/u8-fact3.live" "$tmp/u8-fresh2.live" ||
  { echo "FAIL U8 Row 51 fact3: rc $sstatus/$fstatus/$l1status/$l2status"; fail=$((fail + 1)); }
# Row 52: U8 re-check refusal on term-forcing dependent q (exit 1, one fault line, same-dump).
dbchecks=$((dbchecks + 1))
sstatus=0
build/dbtool steps test/db/u8-recheck-refuse.steps "$tmp/u8-recheck-refuse.db" >"$tmp/u8-recheck-refuse.got" 2>"$tmp/u8-recheck-refuse.err" || sstatus=$?
[ "$sstatus" -eq 1 ] && [ ! -s "$tmp/u8-recheck-refuse.err" ] &&
  cmp -s "$tmp/u8-recheck-refuse.got" test/db/u8-recheck-refuse.out ||
  { echo "FAIL U8 Row 52 recheck-refuse: rc $sstatus"; fail=$((fail + 1)); }
# Row 53: U8 normal-form rule (base then f3 accepted: rehashed 2, rechecked 1, calls 1).
dbchecks=$((dbchecks + 1))
sstatus=0
build/dbtool steps test/db/u8-nf.steps "$tmp/u8-nf.db" >"$tmp/u8-nf.got" 2>"$tmp/u8-nf.err" || sstatus=$?
[ "$sstatus" -eq 0 ] && [ ! -s "$tmp/u8-nf.err" ] && cmp -s "$tmp/u8-nf.got" test/db/u8-nf.out ||
  { echo "FAIL U8 Row 53 normal-form: rc $sstatus"; fail=$((fail + 1)); }
# Row 54: U8 gate fact 4 (type change alone, with 1 of 2 direct dependents, and with all).
dbchecks=$((dbchecks + 1))
sstatus=0
build/dbtool steps test/db/u8-fact4.steps "$tmp/u8-fact4.db" >"$tmp/u8-fact4.got" 2>"$tmp/u8-fact4.err" || sstatus=$?
[ "$sstatus" -eq 1 ] && [ ! -s "$tmp/u8-fact4.err" ] && cmp -s "$tmp/u8-fact4.got" test/db/u8-fact4.out ||
  { echo "FAIL U8 Row 54 fact4: rc $sstatus"; fail=$((fail + 1)); }
# Row 55: U8 multi-ref rehash (m := pair f f rewrites both refs, 0 calls, live rows match fresh DB).
dbchecks=$((dbchecks + 1))
sstatus=0
build/dbtool steps test/db/u8-multi.steps "$tmp/u8-multi.db" >"$tmp/u8-multi.got" 2>"$tmp/u8-multi.err" || sstatus=$?
printf 'checker 1111111111111111111111111111111111111111111111111111111111111111\nadd test/db/u8-multi2.lang\n' >"$tmp/u8-multi-fresh.steps"
fstatus=0
build/dbtool steps "$tmp/u8-multi-fresh.steps" "$tmp/u8-multi-fresh.db" >"$tmp/u8-multi-fresh.got" 2>"$tmp/u8-multi-fresh.err" || fstatus=$?
l1status=0
build/dbtool live "$tmp/u8-multi.db" >"$tmp/u8-multi.live" 2>"$tmp/u8-multi-live.err" || l1status=$?
l2status=0
build/dbtool live "$tmp/u8-multi-fresh.db" >"$tmp/u8-multi-fresh.live" 2>"$tmp/u8-multi-fresh-live.err" || l2status=$?
[ "$sstatus" -eq 0 ] && [ ! -s "$tmp/u8-multi.err" ] && cmp -s "$tmp/u8-multi.got" test/db/u8-multi.out &&
  [ "$fstatus" -eq 0 ] && [ ! -s "$tmp/u8-multi-fresh.err" ] &&
  [ "$l1status" -eq 0 ] && [ ! -s "$tmp/u8-multi-live.err" ] &&
  [ "$l2status" -eq 0 ] && [ ! -s "$tmp/u8-multi-fresh-live.err" ] &&
  [ -s "$tmp/u8-multi.live" ] && cmp -s "$tmp/u8-multi.live" "$tmp/u8-multi-fresh.live" ||
  { echo "FAIL U8 Row 55 multi: rc $sstatus/$fstatus/$l1status/$l2status"; fail=$((fail + 1)); }
# Row 56: U8 law-only channel (0 -> 1 flip puts outside dependent b in R and refuses).
dbchecks=$((dbchecks + 1))
sstatus=0
build/dbtool steps test/db/u8-law.steps "$tmp/u8-law.db" >"$tmp/u8-law.got" 2>"$tmp/u8-law.err" || sstatus=$?
ustatus=0
build/dbtool unfolds "$tmp/u8-law.db" >"$tmp/u8-law.unfolds" 2>"$tmp/u8-law-unfolds.err" || ustatus=$?
[ "$sstatus" -eq 1 ] && [ ! -s "$tmp/u8-law.err" ] && cmp -s "$tmp/u8-law.got" test/db/u8-law.out &&
  [ "$ustatus" -eq 0 ] && [ ! -s "$tmp/u8-law-unfolds.err" ] && [ ! -s "$tmp/u8-law.unfolds" ] ||
  { echo "FAIL U8 Row 56 law-only: rc $sstatus/$ustatus"; fail=$((fail + 1)); }
# Row 57: U8 unfolds rows copied to new hash on rehash (f2 rehashes u; then a3 re-checks u and refuses).
dbchecks=$((dbchecks + 1))
sstatus=0
build/dbtool steps test/db/u8-unfold-copy.steps "$tmp/u8-unfold-copy.db" >"$tmp/u8-unfold-copy.got" 2>"$tmp/u8-unfold-copy.err" || sstatus=$?
ustatus=0
build/dbtool unfolds "$tmp/u8-unfold-copy.db" >"$tmp/u8-unfold-copy.unfolds" 2>"$tmp/u8-unfold-copy-unfolds.err" || ustatus=$?
[ "$sstatus" -eq 1 ] && [ ! -s "$tmp/u8-unfold-copy.err" ] &&
  cmp -s "$tmp/u8-unfold-copy.got" test/db/u8-unfold-copy.out &&
  [ "$ustatus" -eq 0 ] && [ ! -s "$tmp/u8-unfold-copy-unfolds.err" ] &&
  rg -q '^u a$' "$tmp/u8-unfold-copy.unfolds" ||
  { echo "FAIL U8 Row 57 unfold-copy: rc $sstatus/$ustatus"; fail=$((fail + 1)); }
# Row 58: U8 langc add hook (passing update matches fresh DB live rows; refusing update leaves dump unchanged).
dbchecks=$((dbchecks + 1))
u8lc1=0
build/langc --db "$tmp/u8-lc.db" add test/db/u8-base.lang >"$tmp/u8-lc1.out" 2>"$tmp/u8-lc1.err" || u8lc1=$?
u8lc2=0
build/langc --db "$tmp/u8-lc.db" add test/db/u8-f2.lang >"$tmp/u8-lc2.out" 2>"$tmp/u8-lc2.err" || u8lc2=$?
u8lcf=0
build/langc --db "$tmp/u8-lcf.db" add test/db/u8-full2.lang >"$tmp/u8-lcf.out" 2>"$tmp/u8-lcf.err" || u8lcf=$?
build/dbtool live "$tmp/u8-lc.db" >"$tmp/u8-lc.live" 2>"$tmp/u8-lc-live.err"
build/dbtool live "$tmp/u8-lcf.db" >"$tmp/u8-lcf.live" 2>"$tmp/u8-lcf-live.err"
u8lcq1=0
build/langc --db "$tmp/u8-lcq.db" add test/db/u8-baseq.lang >"$tmp/u8-lcq1.out" 2>"$tmp/u8-lcq1.err" || u8lcq1=$?
build/dbtool dump "$tmp/u8-lcq.db" >"$tmp/u8-lcq-before.dump" 2>"$tmp/u8-lcq-before.err"
u8lcq2=0
build/langc --db "$tmp/u8-lcq.db" add test/db/u8-f3.lang >"$tmp/u8-lcq2.out" 2>"$tmp/u8-lcq2.err" || u8lcq2=$?
build/dbtool dump "$tmp/u8-lcq.db" >"$tmp/u8-lcq-after.dump" 2>"$tmp/u8-lcq-after.err"
u8lc2line=$(cat "$tmp/u8-lc2.out")
u8lcq2line=$(cat "$tmp/u8-lcq2.out")
[ "$u8lc1" -eq 0 ] && [ ! -s "$tmp/u8-lc1.err" ] &&
  [ "$u8lc2" -eq 0 ] && [ ! -s "$tmp/u8-lc2.err" ] &&
  [ "$u8lc2line" = '{"defs":3,"types":0,"refs":2,"names":0,"repointed":1,"rehashed":2,"rechecked":1}' ] &&
  [ "$u8lcf" -eq 0 ] && [ ! -s "$tmp/u8-lcf.err" ] &&
  [ ! -s "$tmp/u8-lc-live.err" ] && [ ! -s "$tmp/u8-lcf-live.err" ] &&
  [ -s "$tmp/u8-lc.live" ] && cmp -s "$tmp/u8-lc.live" "$tmp/u8-lcf.live" &&
  [ "$u8lcq1" -eq 0 ] && [ ! -s "$tmp/u8-lcq1.err" ] &&
  [ "$u8lcq2" -eq 1 ] && [ ! -s "$tmp/u8-lcq2.err" ] &&
  [ "$u8lcq2line" = '{"fault":"add","hash":"","name":"q","constraint":"re-check failed","kind":"definition"}' ] &&
  [ ! -s "$tmp/u8-lcq-before.err" ] && [ ! -s "$tmp/u8-lcq-after.err" ] &&
  cmp -s "$tmp/u8-lcq-before.dump" "$tmp/u8-lcq-after.dump" ||
  { echo "FAIL U8 Row 58 langc add hook: rc $u8lc1/$u8lc2/$u8lcf/$u8lcq1/$u8lcq2"; fail=$((fail + 1)); }
# Row 59: U9 gate fact 5 part 1 (checker A base and dep1: rechecked 0, calls 0; checker B dep2 updates its closure to B and leaves u and d1 at A).
dbchecks=$((dbchecks + 1))
sstatus=0
build/dbtool steps test/db/u9-fact5.steps "$tmp/u9-fact5.db" >"$tmp/u9-fact5.got" 2>"$tmp/u9-fact5.err" || sstatus=$?
[ "$sstatus" -eq 0 ] && [ ! -s "$tmp/u9-fact5.err" ] && cmp -s "$tmp/u9-fact5.got" test/db/u9-fact5.out ||
  { echo "FAIL U9 Row 59 fact5: rc $sstatus"; fail=$((fail + 1)); }
# Row 60: U9 gate fact 5 part 2 (repoint f under checker B re-checks stale dependents g and h via 1 hook call; new closure at B, outside and old hashes keep A).
dbchecks=$((dbchecks + 1))
sstatus=0
build/dbtool steps test/db/u9-recheck.steps "$tmp/u9-recheck.db" >"$tmp/u9-recheck.got" 2>"$tmp/u9-recheck.err" || sstatus=$?
[ "$sstatus" -eq 0 ] && [ ! -s "$tmp/u9-recheck.err" ] && cmp -s "$tmp/u9-recheck.got" test/db/u9-recheck.out ||
  { echo "FAIL U9 Row 60 recheck: rc $sstatus"; fail=$((fail + 1)); }
# Row 61: U9 gate fact 5 part 3 (checker B hook rejects transitive closure def k; commit refused with 1 fault line, same-dump, calls 1).
dbchecks=$((dbchecks + 1))
sstatus=0
build/dbtool steps test/db/u9-reject.steps "$tmp/u9-reject.db" >"$tmp/u9-reject.got" 2>"$tmp/u9-reject.err" || sstatus=$?
[ "$sstatus" -eq 1 ] && [ ! -s "$tmp/u9-reject.err" ] && cmp -s "$tmp/u9-reject.got" test/db/u9-reject.out ||
  { echo "FAIL U9 Row 61 reject: rc $sstatus"; fail=$((fail + 1)); }
# Row 62: S4 U2 guest entry file commits to a fresh db with langc add (no --kit).
dbchecks=$((dbchecks + 1))
sstatus=0
build/langc --db "$tmp/s4-u2-guest.db" add test/db/s4-u2-guest-entry.lang >"$tmp/s4-u2-guest.out" 2>"$tmp/s4-u2-guest.err" || sstatus=$?
s4u2line=$(cat "$tmp/s4-u2-guest.out")
build/dbtool dump "$tmp/s4-u2-guest.db" >"$tmp/s4-u2-guest.dump" 2>&1
s4u2checks=$(rg -c "^check [0-9a-f]{64} $chash typed ok$" "$tmp/s4-u2-guest.dump" || echo 0)
[ "$sstatus" -eq 0 ] && [ ! -s "$tmp/s4-u2-guest.err" ] &&
  [ "$s4u2line" = '{"defs":2,"types":2,"refs":0,"names":2,"repointed":0,"rehashed":0,"rechecked":0}' ] &&
  [ "$s4u2checks" -eq 2 ] ||
  { echo "FAIL S4 U2 Row 62 guest add: rc $sstatus got='$s4u2line' checks=$s4u2checks"; fail=$((fail + 1)); }
# Row 63: S4 U5 guest Time file with universal Path proof commits via langc add (no --kit).
dbchecks=$((dbchecks + 1))
sstatus=0
build/langc --db "$tmp/s4-u5-time.db" add test/db/s4-u5-guest-time.lang >"$tmp/s4-u5-time.out" 2>"$tmp/s4-u5-time.err" || sstatus=$?
s4u5line=$(cat "$tmp/s4-u5-time.out")
build/dbtool dump "$tmp/s4-u5-time.db" >"$tmp/s4-u5-time.dump" 2>&1
s4u5checks=$(rg -c "^check [0-9a-f]{64} $chash typed ok$" "$tmp/s4-u5-time.dump" || echo 0)
[ "$sstatus" -eq 0 ] && [ ! -s "$tmp/s4-u5-time.err" ] &&
  [ "$s4u5line" = '{"defs":3,"types":3,"refs":0,"names":3,"repointed":0,"rehashed":0,"rechecked":0}' ] &&
  [ "$s4u5checks" -eq 3 ] ||
  { echo "FAIL S4 U5 Row 63 guest time add: rc $sstatus got='$s4u5line' checks=$s4u5checks"; fail=$((fail + 1)); }
# Row 64: S4 U6 guest U256 path laws commit via langc add with distinct hashes (no --kit).
dbchecks=$((dbchecks + 1))
sstatus=0
build/langc --db "$tmp/s4-u6-laws.db" add test/db/s4-u6-guest-laws.lang >"$tmp/s4-u6-laws.out" 2>"$tmp/s4-u6-laws.err" || sstatus=$?
s4u6line=$(cat "$tmp/s4-u6-laws.out")
build/dbtool dump "$tmp/s4-u6-laws.db" >"$tmp/s4-u6-laws.dump" 2>&1
s4u6checks=$(rg -c "^check [0-9a-f]{64} $chash typed ok$" "$tmp/s4-u6-laws.dump" || echo 0)
[ "$sstatus" -eq 0 ] && [ ! -s "$tmp/s4-u6-laws.err" ] &&
  [ "$s4u6line" = '{"defs":3,"types":3,"refs":0,"names":3,"repointed":0,"rehashed":0,"rechecked":0}' ] &&
  [ "$s4u6checks" -eq 3 ] ||
  { echo "FAIL S4 U6 Row 64 guest laws add: rc $sstatus got='$s4u6line' checks=$s4u6checks"; fail=$((fail + 1)); }
# Row 65: S4 U7 guest list-free retainer records commit via langc add (no --kit).
dbchecks=$((dbchecks + 1))
sstatus=0
build/langc --db "$tmp/s4-u7-records.db" add test/db/s4-u7-guest-records.lang >"$tmp/s4-u7-records.out" 2>"$tmp/s4-u7-records.err" || sstatus=$?
s4u7line=$(cat "$tmp/s4-u7-records.out")
build/dbtool dump "$tmp/s4-u7-records.db" >"$tmp/s4-u7-records.dump" 2>&1
s4u7checks=$(rg -c "^check [0-9a-f]{64} $chash typed ok$" "$tmp/s4-u7-records.dump" || echo 0)
[ "$sstatus" -eq 0 ] && [ ! -s "$tmp/s4-u7-records.err" ] &&
  [ "$s4u7line" = '{"defs":6,"types":6,"refs":0,"names":6,"repointed":0,"rehashed":0,"rechecked":0}' ] &&
  [ "$s4u7checks" -eq 6 ] ||
  { echo "FAIL S4 U7 Row 65 guest records add: rc $sstatus got='$s4u7line' checks=$s4u7checks"; fail=$((fail + 1)); }
# Row 66: S4 U8 guest accrual and custody universal Path laws commit via langc add (no --kit).
dbchecks=$((dbchecks + 1))
sstatus=0
build/langc --db "$tmp/s4-u8-accrual.db" add test/db/s4-u8-guest-accrual.lang >"$tmp/s4-u8-accrual.out" 2>"$tmp/s4-u8-accrual.err" || sstatus=$?
s4u8line=$(cat "$tmp/s4-u8-accrual.out")
build/dbtool dump "$tmp/s4-u8-accrual.db" >"$tmp/s4-u8-accrual.dump" 2>&1
s4u8checks=$(rg -c "^check [0-9a-f]{64} $chash typed ok$" "$tmp/s4-u8-accrual.dump" || echo 0)
[ "$sstatus" -eq 0 ] && [ ! -s "$tmp/s4-u8-accrual.err" ] &&
  [ "$s4u8line" = '{"defs":13,"types":13,"refs":7,"names":15,"repointed":0,"rehashed":0,"rechecked":0}' ] &&
  [ "$s4u8checks" -eq 13 ] ||
  { echo "FAIL S4 U8 Row 66 guest accrual laws add: rc $sstatus got='$s4u8line' checks=$s4u8checks"; fail=$((fail + 1)); }
# Row 67: S4 U9 guest contract with history Map and parallel history Lists (with Env.now append) commits via langc add (no --kit).
dbchecks=$((dbchecks + 1))
sstatus=0
build/langc --db "$tmp/s4-u9-history.db" add test/db/s4-u9-guest-history.lang >"$tmp/s4-u9-history.out" 2>"$tmp/s4-u9-history.err" || sstatus=$?
s4u9line=$(cat "$tmp/s4-u9-history.out")
build/dbtool dump "$tmp/s4-u9-history.db" >"$tmp/s4-u9-history.dump" 2>&1
s4u9checks=$(rg -c "^check [0-9a-f]{64} $chash typed ok$" "$tmp/s4-u9-history.dump" || echo 0)
[ "$sstatus" -eq 0 ] && [ ! -s "$tmp/s4-u9-history.err" ] &&
  [ "$s4u9line" = '{"defs":3,"types":3,"refs":0,"names":3,"repointed":0,"rehashed":0,"rechecked":0}' ] &&
  [ "$s4u9checks" -eq 3 ] ||
  { echo "FAIL S4 U9 Row 67 guest history add: rc $sstatus got='$s4u9line' checks=$s4u9checks"; fail=$((fail + 1)); }
# Row 68: quote_time DB export -> add hash round-trip on quoted nonzero Time value (refl) and Map Nat Time.
dbchecks=$((dbchecks + 1))
cat >"$tmp/s4-time-rt.lang" <<'EOF'
def eq5 : Path Time (timeOf 5) (timeOf 5) := refl
def mt : Map Nat Time := mapEmpty
def g0 : Time := mapGet mt 0
EOF
mkdir -p "$tmp/s4-time-exp"
sstatus=0
build/langc --db "$tmp/s4-time-a.db" add "$tmp/s4-time-rt.lang" >/dev/null 2>"$tmp/s4-time-rt.err" || sstatus=$?
[ "$sstatus" -ne 0 ] || build/langc --db "$tmp/s4-time-a.db" export "$tmp/s4-time-exp" >/dev/null 2>>"$tmp/s4-time-rt.err" || sstatus=$?
[ "$sstatus" -ne 0 ] || build/langc --db "$tmp/s4-time-b.db" add "$tmp/s4-time-exp/program.lang" >/dev/null 2>>"$tmp/s4-time-rt.err" || sstatus=$?
build/dbtool dump "$tmp/s4-time-a.db" >"$tmp/s4-time-a.dump" 2>&1
build/dbtool dump "$tmp/s4-time-b.db" >"$tmp/s4-time-b.dump" 2>&1
[ "$sstatus" -eq 0 ] && [ ! -s "$tmp/s4-time-rt.err" ] && cmp -s "$tmp/s4-time-a.dump" "$tmp/s4-time-b.dump" ||
  { echo "FAIL S4 Row 68 quote_time/Map-Time round-trip: rc $sstatus"; diff -u "$tmp/s4-time-a.dump" "$tmp/s4-time-b.dump" | head -n 20; fail=$((fail + 1)); }
echo "db: $dbchecks checks"

# S4 U7 (I3, USER ruling Q-S4-U7-2): excluded governance identifiers in
# domain/, src/, examples/ (code only, skipping --, //, and /* ... */
# comments). The 5 inherited orbit-lang DAO prelude files are exempt for
# Tally and Aggregation only; the other 9 names must be 0 everywhere, and
# all 11 names must be 0 outside those 5 files.
i3_strip_code() {
  awk '
    BEGIN { sq = sprintf("%c", 39) }
    FNR == 1 { in_c = 0; is_lang = (FILENAME ~ /\.lang$/) }
    {
      s = $0
      if (is_lang) {
        sub(/--.*/, "", s)
        printf "%s:%d:%s\n", FILENAME, FNR, s
        next
      }
      out = ""
      in_sq = 0
      in_dq = 0
      n = length(s)
      i = 1
      while (i <= n) {
        ch = substr(s, i, 1)
        c2 = substr(s, i, 2)
        if (in_c) {
          if (c2 == "*/") { in_c = 0; i += 2 } else { i++ }
        } else if (in_sq) {
          if (ch == "\\") { out = out c2; i += 2 }
          else { out = out ch; if (ch == sq) in_sq = 0; i++ }
        } else if (in_dq) {
          if (ch == "\\") { out = out c2; i += 2 }
          else { out = out ch; if (ch == "\"") in_dq = 0; i++ }
        } else if (c2 == "/*") {
          in_c = 1; i += 2
        } else if (c2 == "//") {
          break
        } else if (ch == sq) {
          in_sq = 1; out = out ch; i++
        } else if (ch == "\"") {
          in_dq = 1; out = out ch; i++
        } else {
          out = out ch; i++
        }
      }
      printf "%s:%d:%s\n", FILENAME, FNR, out
    }
  ' "$@"
}
i3_other='members|decisions|Ballot|Ballots|ChoiceRule|policyOf|GovPi|IsSelfConstitutingPolicy|REFUSE_BIFURCATION'
i3_all="$i3_other|Tally|Aggregation"
i3_files_all=$(rg --files domain src examples)
i3_files_nondao=$(rg --files domain src examples -g '!src/front/front.c' -g '!src/front/check.c' -g '!src/db/export.c' -g '!examples/dao.lang' -g '!examples/regimes.lang')
i3_hits=0
i3_strip_code $i3_files_all >"$tmp/i3-all.txt"
if rg -n -w "$i3_other" "$tmp/i3-all.txt" >"$tmp/i3-hit1.txt"; then
  echo "FAIL I3 excluded name (all files): $(head -n 3 "$tmp/i3-hit1.txt")"
  i3_hits=$((i3_hits + $(wc -l < "$tmp/i3-hit1.txt")))
fi
i3_strip_code $i3_files_nondao >"$tmp/i3-nondao.txt"
if rg -n -w "$i3_all" "$tmp/i3-nondao.txt" >"$tmp/i3-hit2.txt"; then
  echo "FAIL I3 excluded name (non-exempt files): $(head -n 3 "$tmp/i3-hit2.txt")"
  i3_hits=$((i3_hits + $(wc -l < "$tmp/i3-hit2.txt")))
fi
echo "i3 excluded names: $i3_hits hits"
if [ "$i3_hits" -ne 0 ]; then
  fail=$((fail + 1))
fi
rm -rf "$tmp"

# design/DESIGN.md keeps the USER request byte-exact, so the scan skips it.
if rg -n -g '!design/DESIGN.md' '\x{2013}|\x{2014}' . >/dev/null; then
  echo "FAIL: an em-dash or en-dash is in the kit"
  fail=$((fail + 1))
fi
echo "gate: $fail failures"
[ "$fail" -eq 0 ]
