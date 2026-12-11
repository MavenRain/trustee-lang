// Thin Wasm 1.0 contract runner for trustee-lang (S5 U4, S5-DESIGN sec D).
// Usage:
//   node test/run-wasm.mjs FILE [--mock-addr HEX] [--mock-mode MODE]
//     [--mock-bal SPEC] [--receiver HEX] [--views NAME,...] [--script PATH | -]
//
// Runs __init(), then executes each call line `NOW CALLER NAME [ARGS...]`
// transactionally (snapshot/rollback on nonzero refusal code or trap).
// Emits normalized output:
//   STEP K: ok | out <hex64> | refuse <dec> | trap
//   EVENT <name> [<hex64>...]
//   TRANSFER <from_hex64> <to_hex64> <amt_hex64>
//   SLOT <slot_hex64> <val_hex64>   (sorted, nonzero only)
//   MOCK <addr_hex64> <val_hex64>   (sorted, nonzero only)
import { readFileSync } from "node:fs";

const MASK64 = (1n << 64n) - 1n;
const DEFAULT_RECEIVER = 0x0000000000000000000000007265636569766572n;
const RET_SENTINEL = [
  0x9e3779b97f4a7c15n,
  0xbf58476d1ce4e5b9n,
  0x94d049bb133111ebn,
  0x2545f4914f6cdd1dn,
];

function usage(msg) {
  if (msg) process.stderr.write(`run-wasm: ${msg}\n`);
  process.stderr.write(
    "usage: node test/run-wasm.mjs FILE [--mock-addr HEX] [--mock-mode MODE] " +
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
  if (s.startsWith("0x") || s.startsWith("0X")) {
    return BigInt.asUintN(256, BigInt(s));
  }
  return BigInt.asUintN(256, BigInt(s));
}

function hex64(v) {
  return BigInt.asUintN(256, v).toString(16).padStart(64, "0");
}

function readWord(dv, ptr) {
  const l0 = dv.getBigUint64(ptr, true);
  const l1 = dv.getBigUint64(ptr + 8, true);
  const l2 = dv.getBigUint64(ptr + 16, true);
  const l3 = dv.getBigUint64(ptr + 24, true);
  return l0 | (l1 << 64n) | (l2 << 128n) | (l3 << 192n);
}

function writeWord(dv, ptr, val) {
  const v = BigInt.asUintN(256, val);
  dv.setBigUint64(ptr, v & MASK64, true);
  dv.setBigUint64(ptr + 8, (v >> 64n) & MASK64, true);
  dv.setBigUint64(ptr + 16, (v >> 128n) & MASK64, true);
  dv.setBigUint64(ptr + 24, (v >> 192n) & MASK64, true);
}

function writeSentinel(dv, ptr) {
  for (let i = 0; i < 4; i++) dv.setBigUint64(ptr + 8 * i, RET_SENTINEL[i], true);
}

function isSentinel(dv, ptr) {
  for (let i = 0; i < 4; i++) {
    if (dv.getBigUint64(ptr + 8 * i, true) !== RET_SENTINEL[i]) return false;
  }
  return true;
}

const argv = process.argv.slice(2);
if (argv.length < 1) usage("missing wasm file");

const wasmPath = argv[0];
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
let memBytes = null;
let memView = null;
const decoder = new TextDecoder("utf-8");

const env = {
  now(outPtr) {
    writeWord(memView, outPtr, curNow);
  },
  caller(outPtr) {
    writeWord(memView, outPtr, curCaller);
  },
  sload(keyPtr, outPtr) {
    const k = hex64(readWord(memView, keyPtr));
    writeWord(memView, outPtr, storage.get(k) ?? 0n);
  },
  sstore(keyPtr, valPtr) {
    const k = hex64(readWord(memView, keyPtr));
    const v = readWord(memView, valPtr);
    if (v === 0n) storage.delete(k);
    else storage.set(k, v);
  },
  log(namePtr, nameLen, _typesPtr, argsPtr, count) {
    const evName = decoder.decode(memBytes.subarray(namePtr, namePtr + nameLen));
    const fields = [];
    for (let i = 0; i < count; i++) {
      fields.push(hex64(readWord(memView, argsPtr + 32 * i)));
    }
    stepLogs.push(fields.length > 0 ? `EVENT ${evName} ${fields.join(" ")}` : `EVENT ${evName}`);
  },
  token_call(kind, tokenPtr, a0Ptr, a1Ptr, a2Ptr) {
    const token = readWord(memView, tokenPtr);
    if (mockAddr !== null && token !== mockAddr) return 0;
    if (mockMode === "none") return 0;
    if (mockMode === "0" || mockMode === "2") {
      let from;
      let to;
      let amt;
      if (kind === 0) {
        from = receiver;
        to = readWord(memView, a0Ptr);
        amt = readWord(memView, a1Ptr);
      } else {
        from = readWord(memView, a0Ptr);
        to = readWord(memView, a1Ptr);
        amt = readWord(memView, a2Ptr);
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
      return 1;
    }
    return 0;
  },
};

const wasmBytes = readFileSync(wasmPath);
const instance = new WebAssembly.Instance(new WebAssembly.Module(wasmBytes), { env });
const { memory, __args_ptr, __ret_ptr, __init } = instance.exports;
if (!(memory instanceof WebAssembly.Memory)) usage("module lacks exported memory");
if (typeof __init !== "function") usage("module lacks exported __init");
const argsPtr = typeof __args_ptr === "object" ? __args_ptr.value : Number(__args_ptr ?? 0);
const retPtr = typeof __ret_ptr === "object" ? __ret_ptr.value : Number(__ret_ptr ?? 1024);
memBytes = new Uint8Array(memory.buffer);
memView = new DataView(memory.buffer);

const initStatus = __init() >>> 0;
if (initStatus !== 0) {
  process.stderr.write(`run-wasm: __init failed with status ${initStatus}\n`);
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
  const fn = instance.exports[fnName];
  if (typeof fn !== "function") usage(`no exported function '${fnName}'`);

  step += 1;
  mockMode = mockModes[Math.min(step, mockModes.length) - 1];
  curNow = parseToken(nowTok);
  curCaller = parseToken(callerTok);

  memBytes.fill(0, argsPtr, argsPtr + 1024);
  for (let i = 0; i < argToks.length; i++) {
    writeWord(memView, argsPtr + 32 * i, parseToken(argToks[i]));
  }
  writeSentinel(memView, retPtr);

  const snapStorage = new Map(storage);
  const snapBal = new Map(mockBal);
  stepLogs = [];

  let status = 0;
  let trapped = false;
  try {
    status = fn() >>> 0;
  } catch (e) {
    if (e instanceof WebAssembly.RuntimeError) {
      trapped = true;
    } else {
      throw e;
    }
  }

  if (trapped) {
    storage = snapStorage;
    mockBal = snapBal;
    out.push(`STEP ${step}: trap`);
  } else if (status !== 0) {
    storage = snapStorage;
    mockBal = snapBal;
    out.push(`STEP ${step}: refuse ${status}`);
  } else {
    const isView = views !== null ? views.has(fnName) : !isSentinel(memView, retPtr);
    if (isView) {
      out.push(`STEP ${step}: out ${hex64(readWord(memView, retPtr))}`);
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
