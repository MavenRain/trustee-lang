# Capability probe (slice K1)

Date: 2026-10-07. Machine: macOS, AArch64.

## Tools

- tcc 0.9.28rc 2026-09-04 mob@0fb54300
- geth `evm` 1.14.12-stable
- anvil 0.3.0 (5a8bd89)

## Results

1. `evm run --code HEX` runs the code and writes `0x<output>`. `test/asm.sh` uses it. The runtime of the test program returns the word 42. The creation code returns the runtime. Both pass.
2. `evm transition` (t8n) and `evm statetest` are in geth 1.14.12. K1 did not run a fixture through them.
3. anvil 0.3.0 is installed. It needs a local port and a process that runs for the full test. K1 did not start it.
4. The escrowc precedent (escrow-lang `settlement.py`) chains the state with `evm --verbosity 0 run --prestate FILE --gas GAS --input DATA --value VALUE --json --dump`. Each call reads the state that the previous call wrote.

## Recommendation for K4

- Use the escrowc path: chains of `evm run --prestate ... --dump`. It needs no port and no daemon, and escrowc uses it now.
- Use `evm statetest` only if K4 needs a transaction context that `run` does not give (a nonce, a deploy transaction, a gas price).
- Do not use anvil in the gate. It needs a port and a long-lived process.

## K4 result (slice K4d)

- K4 uses the escrowc path. `test/evm.sh` runs 10 chains of `evm run --prestate ... --dump` (131 steps since slice S4; 75 steps in 7 chains in slice S2; 43 steps in 6 chains at the K4d measurement). `test/diff.sh` runs the CALL failure table (21 rows: 12 on `examples/contract.lang` and 9 on `test/sum-call.lang`) and 8 call scripts (29 rows total; 10 failure rows and 5 call scripts at K4d) on the mock ERC-20 at the token address. The gate uses no t8n, no statetest and no anvil.
- Each pay and each pull is one CALL to the token (C-K4d-6). Pay is `transfer(payTo, payAmount)`. Pull is `transferFrom(pullFrom, pullTo, pullAmount)`. The contract is the sender.
- Each CALL forwards `TOKEN_GAS_CAP` (100000) gas and 0 wei (S4 U12, Q-S4-12, Q-S4-U12-2; supersedes K4d `GAS` forwarding). `LIST_MAX` is 64 (overflow refuses `LIST_FULL`, code 5). Each function item in the JSON ABI reports its static `"gas"` upper bound, and `test/dispatch.sh`, `test/evm.sh`, and `test/diff.sh` check `gasUsed <= bound`.
- The CALL must succeed. Its return data must either be 32 bytes equal to the word 1, or be empty with code at the token (`EXTCODESIZE`). If either check fails, the step reverts with `Refusal(4)` (`TOKEN_CALL`, Q-S4-9, Q-S4-10; supersedes K4d empty-data REVERT).

## Gas of each chain step (C-K4-19)

Measured on 2026-10-10 at LT 382e224 with geth `evm` 1.14.12: each step of `test/evm.sh` and `test/diff.sh` again with `evm run --statdump`. The value is the gas of the execution. `evm run` does not add the intrinsic gas of a transaction. The list does not include the deploy steps. At that K4d measurement, the gate did not check gas and there was no cap (superseded in slice S4 U12; see above).

| Chain of `test/evm.sh` | Program | Gas of each step |
| --- | --- | --- |
| `test/run/basic.script` | `test/contract-nocall.lang` | 22267, 2276, 2269, 27471, 2275, 27786 |
| `test/run/map.script` | `examples/map.lang` | 44473, 27373, 2334, 2334, 10273, 2334 |
| `test/run/residuals.script` | `examples/residuals.lang` | 6817, 2321, 149, 109, 44460, 26881, 5320, 9617, 315 |
| `test/run/events.script` | `examples/events.lang` | 24355, 7255 |
| `test/run/lists.script` | `examples/lists.lang` | 2399, 2342, 2378, 44415, 4638, 71653, 9158, 9435, 27315, 11418, 11778, 16381, 16466, 11418, 2409 |
| `test/same-state.script` | `test/same-state.lang` | 3542, 23597, 3542, 6497, 3542 |

Slice S2 (2026-12-08) changed the chains after this measurement. `test/run/residuals.script` has 8 steps (S2 removed one step with the `crash` entry). `test/fits-evm.script` on `test/fits-evm.lang` is chain 7 and has 33 steps. Slice S4 (2026-12-10) added chains 8 to 10 (`test/time-evm.script` 30 steps, `test/run/refusal.script` 3 steps, `test/list-full.script` 23 steps), expanded `test/diff.sh` to 21 failure rows and 8 scripts, and added static ABI `"gas"` bound checks (`gasUsed <= bound`) with `TOKEN_GAS_CAP` (100000) and `LIST_MAX` (64). The S2/S4 lowering changed the arithmetic and refusal code, and the gas table above is for the 2026-10-10 code only.

`test/diff.sh` runs `examples/contract.lang` with the mock:

- Part 2, `test/run/basic.script` (mode 0): 73471, 2276, 2318, 80738, 2275, 27786. Step 1 (deposit 5u) does one pull CALL. Step 4 (withdraw 2u) does one pay CALL. Steps 2 and 3 revert before the CALL.
- Part 1, deposit 30u (one pull) with mode 0, 1, 2, 3 and no code: 73471, 27441, 73459, 27249, 25184. Withdraw 30u (one pay), same order: 80738, 34708, 80726, 34516, 32461.
- The other 4 scripts of part 2 use the same gas as in `test/evm.sh`.

## S5 run targets (slice S5, 2026-12-10)

Tools for the 3 run targets of `langc build` (`--evm`, `--wasm`, `--esm`):

- geth `evm` 1.14.12-stable: the EVM column, as in K4 and S4.
- `wasm-validate` and `wat2wasm` 1.0.39 (WABT): `wasm-validate` checks each
  built module, and `wat2wasm` builds the `test/notrap/` fixtures.
- node v23.10.0: runs `test/run-wasm.mjs` and `test/run-esm.mjs`. These are
  the only Node files of the gate.
- `build/notraptool` (`test/notraptool.c`): the Wasm no-trap opcode scan.
- `build/esmtool` (`test/esmtool.c`): the ESM no-`throw` scan.

Results at S5 close:

- The Wasm scans (`build/notraptool` and `wasm-validate`) and the ESM scan
  (`build/esmtool`) pass on all 14 built EVM contracts and on
  `examples/retainer.lang` (15 of 15).
- `test/grid4.sh` compares `langc run`, EVM, Wasm and ESM on the 14 built
  EVM contracts (4-way), and `langc run`, Wasm and ESM on
  `examples/retainer.lang` (3-way). Result: `grid4: 56 checked` and
  `grid4 gate: 0 failures`.
- `langc build --evm` does not emit `examples/retainer.lang` (SPEC O19). Its
  EVM column stays open.

## S6 proof targets (2026-12-11)

The TinyCC build supports two circuit targets. Both use the constraint
IR in `src/cir.h` and the lowering in `src/circuit.c`. Each file pairs
the constraints with witness values for each closed `zkProve` entry.

| Command option | Field | JSON version 1 | Host checks |
|---|---|---|---|
| `--plonkish OUT` | BN254 Fr | `trustee-plonkish` | Gates, copies and lookups |
| `--air OUT` | Goldilocks | `trustee-air` | Trace boundaries and transitions |

`cir_check` tests the witness before the writer runs. The gate runs
`build/sattool` on the JSON and uses `build/cirtool` to check that the
compiler detects bad witnesses. A refused build leaves the output path
unchanged. The gate also builds a contract and a proof from one source
file. These checks do not require a prover. See `SPEC.md` section 7.2
for the commands and file hashes.

Set `ERRAND_LANGC` to the errand-lang compiler for the circuit gate.
Keep `errgrep` on `PATH` for the database gate. It reads the name of the
univalence example from the `uaAt9` row in `test/eval/expect.txt`.

The S6b host gate passed with 0 failures.

| S6b gate | Result |
|---|---|
| Front end | 50 examples, 0 failed. 20 parse, 250 check and 4 kit-only refusals. 296 evaluations. |
| Database | 68 checks. Guest 40 accepted, 26 round trips. Kit 50 accepted, 29 round trips. 0 excluded names. |
| Run and build | 8 runs, 10 run refusals, 8 of 8 assembler checks, 29 EVM scans, 4 builds, 21 lower refusals, 149 build checks. |
| Execution | 31 dispatch checks, 131 EVM steps, 15 mock rows, 29 differential rows, 43 emit regressions. |
| Arithmetic | 17,598 time checks, 3,990 U256 law checks, 55 field checks. Checker hash dependency tests passed. |
| Run targets | 17 no-trap checks, 41 Wasm checks, 20 ES module scans, 42 ES module checks, 56 cross-target checks. |
| Circuit tools | 8 synthetic rows, 8 unsatisfied rows, 2 JSON rows. 14 bad PLONKish files and 15 bad AIR files. |
| Circuit builds | 16 refusals, 1 smoke test, 2 lowerings. Each target produced 6 example circuits with 6 valid witnesses. |
| Circuit grid | 16 witnesses and 2 public-input witnesses per writer. 4 coexistence targets. 4 file hashes, 0 mismatches. 0 failures. |

## S7 RISC-V guest (2026-12-12)

TinyCC builds the compiler and two C tools. The gate uses
`ERRAND_LANGC` for both the circuit and RISC-V tests. Its default is
`../errand-lang/build/langc`. Keep `errgrep` on PATH. The guest needs
no external assembler or linker. The host checks conformance to the
SP1 v6.3.1 ABI locally. No SP1 executor or prover ran. A successful
check does not establish proof validity.

Run these commands from the repository root. Use a fresh output path.

    build/langc --kit build examples/entries.lang --riscv build/entries.elf
    build/rvtool build/entries.elf --check
    build/rvtool build/entries.elf --run

The check is silent on success. For `--run`, supply one name and its
unsigned decimal arguments per input line. Use a single space between
fields. End the batch with EOF. For example, these input lines give
`0`, `Refused` and `72623859790382856` on separate output lines.

    discount 3 5
    pick 2 4 9
    pick 1 72623859790382856 9

The host accepts up to 1024 ASCII bytes per line and 33 arguments
so it can test one excess argument. An unknown name, bad decimal or
empty batch gives `USAGE` and exit 2. Use `--raw-hint HEX` for up to
4096 bytes or `--no-hint` for no vector. A malformed binary call
prints `status 2` and exits 0. Host checks stop at 20000000 instructions
per call. See `SPEC.md` section 7.2 for the call format and errors.

| Source and mode | Exports in index order | Calls | ELF bytes |
|---|---|---|---|
| `examples/entries.lang`, kit | discount, cheap, pick | 67 | 8576 |
| `examples/fits.lang`, kit | addEdge, mulEdge, mulZero, addOr, mulOr, addSeen, mulSeen, addBind, mulBind | 159 | 8712 |
| `test/rvgrid/scalar.lang`, guest | divOr, remOr, sameNine, pick32 | 30 | 8632 |

The gate compared each ordered host batch with fresh evaluator calls,
including each final LF. All 256 rows matched, with 238 numbers and
18 refusals. The five public record tests and the reset sequence
A, C, E, A ran separately. The two zero answers in A and B have
different entry indices. The host checked the record and digest in
each case. Each pair of builds passed `--check` and matched byte for
byte at different paths.

| Module | SHA-256 of each complete ELF |
|---|---|
| entries | `ee6bc60b79643fe44795e1ccd00ef8afb119e6399f681012dbc00b80d3df6d97` |
| fits | `1632c64990ac321c8454f900e47ff0f75c4bdb0278e96a826f1545b86402bc6f` |
| scalar | `1868503f757c624b0e14d4576fc351c882c35ed4fa3744b2122e468749915e79` |

All 24 strict Clang commands and all S6b checks passed. The fixture
tool passed 49 scalar, 30 instruction and 21 image checks. The host
gate passed 148 static, 113 execution and 83 CLI checks. Open items
2, 3, 10, 13 and 14 remain in `SPEC.md` section 9.

## Open

- A t8n or statetest run with a fixture (two transactions on one pre-state): not done. K4 did not need it: the `run --prestate` path is sufficient for the chain test and the differential test.
