export function bad(a, b) {
  return [0n, BigInt.asUintN(32, a + b)];
}
