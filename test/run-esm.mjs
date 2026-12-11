// Thin BigInt ES module contract runner for trustee-lang (S5 U6, S5-DESIGN sec D).
// Usage:
//   node test/run-esm.mjs FILE [--mock-addr HEX] [--mock-mode MODE]
//     [--mock-bal SPEC] [--receiver HEX] [--views NAME,...] [--script PATH | -]
//
// Runs __init(host), then executes each call line `NOW CALLER NAME [ARGS...]`
// transactionally (snapshot/rollback on nonzero refusal code or thrown error).
// Emits normalized output matching test/run-wasm.mjs:
//   STEP K: ok | out <hex64> | refuse <dec> | throw
//   EVENT <name> [<hex64>...]
//   TRANSFER <from_hex64> <to_hex64> <amt_hex64>
//   SLOT <slot_hex64> <val_hex64>   (sorted, nonzero only)
//   MOCK <addr_hex64> <val_hex64>   (sorted, nonzero only)
import { readFileSync } from "node:fs";
import { resolve } from "node:path";
import { pathToFileURL } from "node:url";

const DEFAULT_RECEIVER = 0x0000000000000000000000007265636569766572n;

function usage(msg) {
  if (msg) process.stderr.write(`run-esm: ${msg}\n`);
  process.stderr.write(
    "usage: node test/run-esm.mjs FILE [--mock-addr HEX] [--mock-mode MODE] " +
      "[--mock-bal SPEC] [--receiver HEX] [--views NAME,...] [--script PATH | -]\n"
  );
  process.exit(2);
}

function parseHexWord(raw) {
  const s = raw.startsWith("0x") || raw.startsWith("0X") ? raw.slice(2) : raw;
  if (!/^[0-9a-fA-F]+$/.test(s)) usage(`bad hex word '${raw}'`);
  return BigInt.asUintN(256, BigInt("0x" + s));
}

function parseToken(tok) {
  if (tok === "flagYes") return 1n;
  if (tok === "flagNo") return 0n;
  const s = tok.endsWith("u") ? tok.slice(0, -1) : tok;
  return BigInt.asUintN(256, BigInt(s));
}

function hex64(v) {
  return BigInt.asUintN(256, v).toString(16).padStart(64, "0");
}

const argv = process.argv.slice(2);
if (argv.length < 1) usage("missing esm file");

const esmPath = argv[0];
let mockAddr = null;
let mockMode = "0";
let receiver = DEFAULT_RECEIVER;
let views = null;
let scriptPath = null;
const initBal = new Map();

for (let i = 1; i < argv.length; i++) {
  const a = argv[i];
  const next = () => {
    if (i + 1 >= argv.length) usage(`missing value for ${a}`);
    return argv[++i];
  };
  if (a === "--mock-addr") {
    mockAddr = parseHexWord(next());
  } else if (a === "--mock-mode") {
    mockMode = next();
  } else if (a === "--mock-bal") {
    const spec = next().trim();
    if (spec !== "") {
      for (const item of spec.split(/[\s,]+/)) {
        if (!item) continue;
        const sep = item.indexOf(":");
        if (sep < 0) usage(`bad --mock-bal item '${item}'`);
        const addr = hex64(parseHexWord(item.slice(0, sep)));
        const val = parseHexWord(item.slice(sep + 1));
        if (val === 0n) initBal.delete(addr);
        else initBal.set(addr, val);
      }
    }
  } else if (a === "--receiver") {
    receiver = parseHexWord(next());
  } else if (a === "--views") {
    const list = next().trim();
    views = new Set(list === "" ? [] : list.split(",").filter((s) => s !== ""));
  } else if (a === "--script") {
    scriptPath = next();
  } else if (!a.startsWith("-") && scriptPath === null) {
    scriptPath = a;
  } else if (a === "-" && scriptPath === null) {
    scriptPath = "-";
  } else {
    usage(`unknown argument '${a}'`);
  }
}

// --mock-mode takes one mode for each step, with `,` between them. The last
// mode stays for the later steps.
const mockModes = mockMode.split(",");
for (const m of mockModes) {
  if (!["0", "1", "2", "3", "4", "none"].includes(m)) usage(`bad --mock-mode '${m}'`);
}
mockMode = mockModes[0];

let storage = new Map();
let mockBal = new Map(initBal);
let stepLogs = [];
let curNow = 0n;
let curCaller = 0n;

const host = {
  now() {
    return curNow;
  },
  caller() {
    return curCaller;
  },
  sload(slot) {
    const k = hex64(slot);
    return storage.get(k) ?? 0n;
  },
  sstore(slot, val) {
    const k = hex64(slot);
    const v = BigInt.asUintN(256, val);
    if (v === 0n) storage.delete(k);
    else storage.set(k, v);
  },
  log(name, _types, args) {
    const fields = [];
    for (const v of args) fields.push(hex64(v));
    stepLogs.push(fields.length > 0 ? `EVENT ${name} ${fields.join(" ")}` : `EVENT ${name}`);
  },
  token_call(kind, token, a0, a1, a2) {
    const tok = BigInt.asUintN(256, token);
    if (mockAddr !== null && tok !== mockAddr) return 0n;
    if (mockMode === "none") return 0n;
    if (mockMode === "0" || mockMode === "2") {
      let from;
      let to;
      let amt;
      if (kind === 0n) {
        from = receiver;
        to = BigInt.asUintN(256, a0);
        amt = BigInt.asUintN(256, a1);
      } else {
        from = BigInt.asUintN(256, a0);
        to = BigInt.asUintN(256, a1);
        amt = BigInt.asUintN(256, a2);
      }
      const fk = hex64(from);
      const fNew = BigInt.asUintN(256, (mockBal.get(fk) ?? 0n) - amt);
      if (fNew === 0n) mockBal.delete(fk);
      else mockBal.set(fk, fNew);
      const tk = hex64(to);
      const tNew = BigInt.asUintN(256, (mockBal.get(tk) ?? 0n) + amt);
      if (tNew === 0n) mockBal.delete(tk);
      else mockBal.set(tk, tNew);
      stepLogs.push(`TRANSFER ${fk} ${tk} ${hex64(amt)}`);
      return 1n;
    }
    return 0n;
  },
};

// A static namespace wrapper prevents an export named "then" from being
// invoked as a thenable during dynamic import promise resolution.
const url = pathToFileURL(resolve(esmPath)).href;
const wrapper = `import * as mod from ${JSON.stringify(url)}; export { mod };`;
const { mod } = await import(`data:text/javascript,${encodeURIComponent(wrapper)}`);

if (typeof mod.__init !== "function") usage("module lacks exported __init");
const viewSet = views !== null ? views : new Set(Array.isArray(mod.__views) ? mod.__views : []);

const initRes = mod.__init(host);
if (!Array.isArray(initRes) || initRes.length < 1 || initRes[0] !== 0n) {
  process.stderr.write(`run-esm: __init failed with status ${String(initRes)}\n`);
  process.exit(1);
}

const scriptText =
  scriptPath === null || scriptPath === "-"
    ? readFileSync(0, "utf8")
    : readFileSync(scriptPath, "utf8");

const out = [];
let step = 0;
for (const rawLine of scriptText.split(/\r?\n/)) {
  const line = rawLine.trim();
  if (line === "" || line.startsWith("--")) continue;
  const parts = line.split(/\s+/);
  if (parts.length < 3) usage(`bad script line: ${line}`);
  const [nowTok, callerTok, fnName, ...argToks] = parts;
  const fn = mod[fnName];
  if (typeof fn !== "function") usage(`no exported function '${fnName}'`);

  step += 1;
  mockMode = mockModes[Math.min(step, mockModes.length) - 1];
  curNow = parseToken(nowTok);
  curCaller = parseToken(callerTok);
  const args = argToks.map(parseToken);

  const snapStorage = new Map(storage);
  const snapBal = new Map(mockBal);
  stepLogs = [];

  let res = null;
  let threw = false;
  try {
    res = fn(host, ...args);
  } catch {
    threw = true;
  }

  if (threw) {
    storage = snapStorage;
    mockBal = snapBal;
    out.push(`STEP ${step}: throw`);
  } else if (!Array.isArray(res) || res.length !== 2 || typeof res[0] !== "bigint" || typeof res[1] !== "bigint") {
    storage = snapStorage;
    mockBal = snapBal;
    out.push(`STEP ${step}: throw`);
  } else if (res[0] !== 0n) {
    storage = snapStorage;
    mockBal = snapBal;
    out.push(`STEP ${step}: refuse ${res[0].toString()}`);
  } else {
    if (viewSet.has(fnName)) {
      out.push(`STEP ${step}: out ${hex64(res[1])}`);
    } else {
      out.push(`STEP ${step}: ok`);
    }
    for (const ev of stepLogs) out.push(ev);
  }
}

for (const k of Array.from(storage.keys()).sort()) {
  const v = storage.get(k);
  if (v !== undefined && v !== 0n) out.push(`SLOT ${k} ${hex64(v)}`);
}
for (const k of Array.from(mockBal.keys()).sort()) {
  const v = mockBal.get(k);
  if (v !== undefined && v !== 0n) out.push(`MOCK ${k} ${hex64(v)}`);
}

if (out.length > 0) process.stdout.write(out.join("\n") + "\n");
