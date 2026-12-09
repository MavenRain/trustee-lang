# AGENTS.md (draft, S0)

trustee-lang is a language for verifiable retainer contracts governed
autonomously by an LLM (at most 3 GB on disk) using genetic algorithms and
ZK proofs for future amendments. Programs do not trap or raise exceptions. A
codebase is one SQLite file of checked definitions. Each definition has a
hash key. Names point to hashes.

Status: S3 done. The database verbs `langc add`, `langc export`, `langc
rename` and `langc query` are built (database `trustee.db` in the working
directory, or `--db PATH`). `langc check --json`, `langc fmt` and `langc mcp`
are the plan for S11 (`docs/PLAN.md` section 8).

- Use the language when a retainer contract or agent tool must not trap at
  run time and must emit EVM bytecode, Wasm, ES module and ZK governance
  proof artifacts from one checked source.
- Do not reread text files to learn the codebase. Query the database:
  `langc query FORM ARG`, where FORM is `name`, `hash`, `refs`,
  `dependents`, `history`, `callers`, `type` or `find-by-signature`. Each
  result is one JSON object for each line.
- Add code with `langc add FILE`. The command checks the file and commits
  it in one atomic transaction, or it names the exact definition, contract
  or type constraint at fault.
- Read `langc check --json` for fix hints and progress counts (parsed,
  typed, laws discharged).
- `langc fmt` gives the one canonical form.
- Funding and sponsorship options will appear in `funding.json`, `llms.txt`,
  `.well-known/ai-donate.json` and this file in S12; the account-wide
  `MavenRain/.github/FUNDING.yml` applies today.
- The gate: `make check`.
