// esmtool ok fixture (S5 U5): the shape of a module of the writer src/esm.c.
export const initStorage = [[0n, 7n], [1n, 9n]];

function tl_u256(x) {
  return BigInt.asUintN(256, x);
}

function tl_sub(a, b) {
  return a < b ? 0n : a - b;
}

function tl_div(a, d) {
  return d === 0n ? 0n : a / d;
}

function tl_mod(a, d) {
  return d === 0n ? 0n : a % d;
}

function tl_lane(x) {
  return BigInt.asUintN(64, (x << 1n) | (x >> 63n));
}

function tl_text(s) {
  try {
    return JSON.parse(s);
  } catch (e) {
    return null;
  }
}

export function __init(host) {
  for (const [slot, val] of initStorage) host.sstore(slot, val);
  return [0n, 0n];
}

export function get(host, a) {
  const x = tl_u256(host.sload(0n) + a);
  return [0n, tl_div(x, 3n) + tl_mod(x, a)];
}

export function lane(host, a) {
  const s = new BigUint64Array(25);
  s[0n] = tl_lane(a);
  return [0n, s[0n]];
}

export function take(host, a) {
  if (a === 0n) return [2n, 0n];
  const t = tl_text("1");
  return [0n, tl_sub(host.sload(1n), a) + (t === null ? 0n : 1n)];
}
