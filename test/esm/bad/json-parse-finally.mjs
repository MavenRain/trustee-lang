export function bad(s) {
  try {
    return JSON.parse(s);
  } finally {
    0n;
  }
}
