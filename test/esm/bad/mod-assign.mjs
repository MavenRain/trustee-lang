export function bad(x, d) {
  x %= d;
  return [0n, x];
}
