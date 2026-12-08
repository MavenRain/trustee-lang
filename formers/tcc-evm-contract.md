# Formers on the tcc-evm-contract host

Paths below are relative to the repository root. `formers/FORMERS.md` gives
the host-neutral laws. `probe/CAPABILITY.md` holds the measured S1 probe
facts that set the statuses below.

The front end (`langc check`, `langc eval`, `langc run`) comes from
`tcc-wasm` and adds `U256`, `Addr`, `Map`, `state` (with `history` and
`REFUSE_HISTORY_WRITE`), and `event`. `langc build` lowers a program with
`state State` and `def init : State` to EVM creation and runtime bytecode
(`test/build.sh`, `test/dispatch.sh`, `test/evm.sh`, `test/diff.sh`). A
program without `state` and `init` refuses in `langc build` with
`REFUSE_LOWER`.

| ID | Former | Front end (`check`/`eval`/`run`) | EVM build (`langc build`) | Evidence |
|---|---|---|---|---|
| F1 | Product | DONE | PARTIAL: `Prod State (List Out)` lowers as an entry return; a `Prod` state field refuses (`REFUSE_LOWER`) | `examples/formers.lang`, `examples/contract.lang`, `test/lower/prod.lang` |
| F2 | Coproduct | DONE | PARTIAL: normalizes at compile time; no run-time `Sum` ABI form yet (S4 adds ERC-20 `Sum` and typed refusal) | `examples/formers.lang`, `examples/laws.lang` |
| F3 | Option | DONE | PARTIAL: `Option (Prod State (List Out))` lowers as entry ok or revert; an `Option` state field refuses (`REFUSE_LOWER`) | `examples/formers.lang`, `examples/contract.lang`, `test/lower/option.lang` |
| F4 | List | DONE | PARTIAL: a `List T` state field of a word type lowers to length + `keccak256(slot)` slots; writes allow only a `cons` chain over the old field or `nil`; nested or non-word `List` refuses (`REFUSE_LOWER`) | `examples/lists.lang`, `examples/storage.lang`, `test/lower/list-write.lang`, `test/lower/nested.lang`, `test/lower/records.lang` |
| F5 | Monad (`pure`, `map`, `bind`) | DONE over `Option`, `Sum E`, `List` | PARTIAL: normalizes at compile time or lowers through first-order word and `Option` code | `examples/monad.lang`, `examples/laws.lang` |
| F6 | Algebra `fold` | DONE over `Nat`, `List`, domain families | PARTIAL: lowers right `fold` over a `List` state field when strict in a trapping accumulator; `fold` over `Nat` at a run-time word position refuses (`REFUSE_LOWER`) | `examples/algebra.lang`, `examples/lists.lang`, `test/lower/nat-fold.lang` |
| F7 | Algebra `unfold` | DONE into `List` with a `Nat` step limit | PARTIAL: compile-time normalization only | `examples/algebra.lang` |
| F8 | Filter (`filter`) | DONE over `Option` and `List` (`Sum` gives `TYPE_MISMATCH`) | PARTIAL: compile-time normalization only | `examples/monad.lang`, `test/check/filter-sum.lang` |
| F9 | Non-dependent Pi | DONE | PARTIAL: first-order entries and views only (`Nat`, `Flag`, `U256`, `Addr` arguments and view result); no run-time closures | `examples/functions.lang`, `examples/contract.lang` |
| F10 | Dependent Pi | DONE over `Type 0` and `Nat` | DONE: erases on EVM | `examples/functions.lang`, `examples/inventory.lang` |
| F11 | Sigma | DONE (`pack`, `witness`, `payload`, eta by `refl`; `.1` and `(n, p)` give `LEX_CHAR`) | DONE: proof erases; witness projects at compile time | `examples/sigma.lang`, `probe/CAPABILITY.md` section 8 |
| F12 | Equality (`refl`, `symm`, `trans`) | DONE (`Eq` only; `Path` is `NAME_UNKNOWN` until S2 Cubical TT port) | DONE: erases on EVM | `examples/equality.lang`, `probe/CAPABILITY.md` section 9 |
| F13 | Equality (`transport`, `cong`) | DONE | DONE: erases on EVM | `examples/equality.lang`, `probe/CAPABILITY.md` section 9 |
| F14 | Universes | DONE (`Type 0`, `Type 1`, no cumulativity) | DONE: erases on EVM | `examples/universes.lang`, `test/check/universe.lang`, `test/check/universe-range.lang` |
| F15 | Indexed family | PARTIAL: only `domain/domain.lang` declares a family (`family Lot (size : Nat)`, or a type-parameter family `family Wrap (A : Type 0)`); constructors take indices or type parameters first; a program `family` gives `REFUSE_DATA` | PARTIAL: index and type parameters erase; domain families do not lower as state fields (`REFUSE_LOWER`) | `domain/domain.lang`, `examples/inventory.lang`, `probe/CAPABILITY.md` section 7 |

## Host contract extensions and refusal rules

- Core word types: `Nat` (u64), `Flag`, `U256` (256-bit unsigned), `Addr`
  (160-bit address). `Map K V` stores word values at `keccak256(k . s)` for
  word keys `K` in `Nat`, `U256`, `Addr`.
- Program refusals (`test/check/expect.txt`, `test/parse/expect.txt`,
  `test/lower/expect.txt`): kit R1 `family` (`REFUSE_DATA`), R2 `axiom`
  (`REFUSE_AXIOM`), R3 `def rec` or self/later reference (`REFUSE_REC`),
  R4 core/domain/event/reserved/duplicate name (`REFUSE_NAME`), plus
  `REFUSE_STATE`, `REFUSE_HISTORY_WRITE`, `REFUSE_MAP`, `REFUSE_EVENT`,
  `REFUSE_LOWER`, `LEX_NAT_RANGE`, `LEX_U256_RANGE`, `LEX_HEX`, `LEX_CHAR`.
- Current trap deviation (removed in S2 and S4 per `docs/PLAN.md` section 2):
  `natAdd`, `natMul`, `u256Add`, `u256Mul` and `u256Div` trap on overflow or
  division by zero (`eval` prints `trap` and `EVAL_OVERFLOW`; EVM reverts
  with the 4-byte `Trap()` selector `0xae96083a`). `langc ir` stops with
  `langc: PLANNED`.
