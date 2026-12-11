export function bad(x, d) {
  return [0n, d == 0n ? 0n : x / d];
}
