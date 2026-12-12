/* Check and run a static Trustee RV64 image. The only shared code is
   the host SHA-256 reference. Use the file format and encodings directly. */
#include "base/sha256.h"

#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

enum {
  PAGE = 4096, STACK_TOP = 0x78000000, TEXT_BASE = STACK_TOP + PAGE,
  TEXT_LIMIT = 1048576, ENTRY_LIMIT = 1024, DESC_LIMIT = 307208,
  FILE_LIMIT = 1360188, RO_BYTES = 288, BSS_BYTES = 280, ECALL = 0x73,
  STACK_BYTES = 1048576, LINE_LIMIT = 1024, HINT_LIMIT = 264,
  PUBLIC_BYTES = 24, DIGEST_WORDS = 8, FUEL = 20000000
};

typedef struct {
  const unsigned char *name, *tags;
  uint32_t length, ordinal, arity, result;
} Entry;

typedef struct {
  unsigned char *file;
  size_t size, text_size, ro_offset, entry_offset;
  Entry *entries;
  uint32_t count;
} Image;

/* Read all expected bytes across partial reads or EINTR, then confirm EOF. */
static int read_all(int fd, unsigned char *buf, size_t size) {
  size_t got = 0;
  unsigned char extra;
  ssize_t r;
  while (got < size) {
    r = read(fd, buf + got, size - got);
    if (r < 0) {
      if (errno == EINTR) continue;
      return 0;
    }
    if (r == 0 || (size_t)r > size - got) return 0;
    got += (size_t)r;
  }
  do {
    r = read(fd, &extra, 1);
  } while (r < 0 && errno == EINTR);
  return r == 0;
}

/* Only read a regular file. Check the extent before allocation. Read one
   more byte to detect a change in length between the two operations. */
static const char *read_image(Image *im, const char *path) {
  struct stat st;
  const char *err = NULL;
  int fd = open(path, O_RDONLY | O_NONBLOCK);
  if (fd < 0) return "USAGE";
  if (fstat(fd, &st) || !S_ISREG(st.st_mode)) err = "USAGE";
  else if (st.st_size < 288 || st.st_size > FILE_LIMIT) err = "RV_ELF";
  else {
    im->size = (size_t)st.st_size;
    im->file = malloc(im->size);
    if (!im->file) err = "RV_MEM";
    else if (!read_all(fd, im->file, im->size))
      err = "RV_ELF";
  }
  if (close(fd) && !err) err = "USAGE";
  return err;
}

static uint32_t u32(const unsigned char *p) {
  return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static uint64_t u64(const unsigned char *p) {
  return u32(p) | (uint64_t)u32(p + 4) << 32;
}

static int zeros(const unsigned char *p, size_t n) {
  size_t i;
  for (i = 0; i < n; i++) if (p[i]) return 0;
  return 1;
}

/* Check the SHA-256 round constants and initial state as LE32 words. */
static int constants(const unsigned char *p) {
  static const uint32_t table[] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
    0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
    0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
    0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
    0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
    0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2,
    0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19
  };
  size_t i;
  for (i = 0; i < sizeof table / sizeof table[0]; i++)
    if (u32(p + 4 * i) != table[i]) return 0;
  return i == RO_BYTES / 4;
}

static int header(const unsigned char *p, unsigned type, unsigned flags, size_t offset,
                  uint64_t addr, size_t file, size_t memory, unsigned align) {
  return u32(p) == type && u32(p + 4) == flags && u64(p + 8) == offset
    && u64(p + 16) == addr && u64(p + 24) == addr
    && u64(p + 32) == file && u64(p + 40) == memory && u64(p + 48) == align;
}

/* Derive the only legal ranges from the bounded text length and file size.
   No unchecked offset or address from a program header enters arithmetic.
   X is above the stack. The next page after text holds the table. BSS
   occupies 280 bytes on the following page. The page after BSS is fresh.
   Even its end at X + TEXT_LIMIT + 3 * PAGE is below the memory limit. */
static int layout(Image *im) {
  static const unsigned char prefix[24] = {
    0x7f, 'E', 'L', 'F', 2, 1, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    2, 0, 243, 0, 1, 0, 0, 0
  };
  const unsigned char *p = im->file;
  uint64_t entry, t, a;
  size_t padded, ro, note, n;
  if (im->size < 288 || memcmp(p, prefix, sizeof prefix) || u64(p + 32) != 64
      || u64(p + 40) || u32(p + 48) || u32(p + 52) != (64u | (56u << 16))
      || u64(p + 56) != 4) return 0;
  entry = u64(p + 24);
  t = u64(p + 96);
  if (!t || t > TEXT_LIMIT || t % 4 || entry < TEXT_BASE || entry % 4
      || entry - TEXT_BASE >= t) return 0;
  padded = ((size_t)t + PAGE - 1) / PAGE * PAGE;
  ro = PAGE + padded;
  a = TEXT_BASE + padded;
  if (ro > im->size || RO_BYTES > im->size - ro) return 0;
  note = ro + RO_BYTES;
  n = im->size - note;
  if (n < 28 || n > 20 + DESC_LIMIT || n % 4) return 0;
  if (!header(p + 64, 1, 5, PAGE, TEXT_BASE, (size_t)t, (size_t)t, PAGE)
      || !header(p + 120, 1, 4, ro, a, RO_BYTES, RO_BYTES, PAGE)
      || !header(p + 176, 1, 6, 0, a + PAGE, 0, BSS_BYTES, PAGE)
      || !header(p + 232, 4, 4, note, 0, n, n, 4)) return 0;
  if (!zeros(p + 288, PAGE - 288) || !zeros(p + PAGE + (size_t)t, padded - (size_t)t)
      || !constants(p + ro)) return 0;
  im->text_size = (size_t)t;
  im->ro_offset = ro;
  im->entry_offset = (size_t)(entry - TEXT_BASE);
  return 1;
}

static int identifier(const unsigned char *s, uint32_t len) {
  uint32_t i;
  for (i = 0; i < len; i++) {
    unsigned c = s[i];
    if (c == '_' || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')) continue;
    if (!i || (c != '\'' && (c < '0' || c > '9'))) return 0;
  }
  return len != 0;
}

static int compare_entries(const void *left, const void *right) {
  const Entry *a = left, *b = right;
  if (a->length != b->length) return a->length < b->length ? -1 : 1;
  return memcmp(a->name, b->name, a->length);
}

/* Keep the ordinal from the file when sorting names. The note supplies
   labels only. The host must bind them to a trusted image for a run. */
static const char *parse_note(Image *im) {
  size_t off = im->ro_offset + RO_BYTES, left = im->size - off;
  const unsigned char *p = im->file + off;
  uint32_t count, i;
  if (left < 28 || u32(p) != 8 || u32(p + 4) != left - 20 || u32(p + 8) != 1
      || memcmp(p + 12, "TRUSTEE", 8) || u32(p + 20) != 1) return "RV_ELF";
  count = u32(p + 24);
  p += 28;
  left -= 28;
  if (!count || count > ENTRY_LIMIT || count > left / 16) return "RV_ELF";
  im->entries = calloc(count, sizeof *im->entries);
  if (!im->entries) return "RV_MEM";
  im->count = count;
  for (i = 0; i < count; i++) {
    Entry *e = &im->entries[i];
    uint32_t j;
    size_t padded;
    if (left < 4) return "RV_ELF";
    e->ordinal = i;
    e->length = u32(p);
    p += 4;
    left -= 4;
    if (!e->length || e->length > 255) return "RV_ELF";
    padded = (e->length + 3u) & ~3u;
    if (left < padded + 8 || !identifier(p, e->length)
        || !zeros(p + e->length, padded - e->length)) return "RV_ELF";
    e->name = p;
    e->arity = u32(p + padded);
    e->result = u32(p + padded + 4);
    p += padded + 8;
    left -= padded + 8;
    if (e->arity > 32 || e->result > 1) return "RV_ELF";
    padded = (e->arity + 3u) & ~3u;
    if (left < padded || !zeros(p + e->arity, padded - e->arity)) return "RV_ELF";
    e->tags = p;
    for (j = 0; j < e->arity; j++) if (p[j] > 1) return "RV_ELF";
    p += padded;
    left -= padded;
  }
  if (left) return "RV_ELF";
  qsort(im->entries, count, sizeof *im->entries, compare_entries);
  for (i = 1; i < count; i++)
    if (!compare_entries(im->entries + i - 1, im->entries + i)) return "RV_ELF";
  return NULL;
}

/* Accept exactly the 30 RV64 forms used by the guest. The high six
   bits of SLLI are fixed. The word shifts have seven fixed bits. */
static int allowed(uint32_t w) {
  unsigned f3 = (w >> 12) & 7, f7 = w >> 25;
  switch (w & 127) {
    case 0x37: return 1;
    case 0x6f: return !(w & 0xf80);
    case 0x63: return f3 == 0 || f3 == 1 || f3 == 7;
    case 0x03: return f3 == 3 || f3 == 4 || f3 == 6;
    case 0x23: return f3 == 2 || f3 == 3;
    case 0x13:
      if (f3 == 1) return (w >> 26) == 0;
      return f3 == 0 || f3 == 3 || f3 == 4 || f3 == 7;
    case 0x1b: return !f3 || ((f3 == 1 || f3 == 5) && !f7);
    case 0x3b: return !f3 && !f7;
    case 0x33:
      if (f7 == 0) return !f3 || f3 == 3 || f3 == 4 || f3 == 6 || f3 == 7;
      if (f7 == 1) return !f3 || f3 == 3 || f3 == 5 || f3 == 7;
      return f7 == 0x20 && !f3;
    case 0x73: return w == ECALL;
  }
  return 0;
}

/* Reassemble the displacement in bytes. Subtract the sign bit twice
   instead of converting an out-of-range unsigned value to a signed one. */
static int32_t displacement(uint32_t w) {
  if ((w & 127) == 0x63) {
    uint32_t bits = ((w >> 7) & 0x1e) | ((w >> 20) & 0x7e0)
      | ((w << 4) & 0x800) | ((w >> 19) & 0x1000);
    return (int32_t)(bits ^ 0x1000u) - 0x1000;
  } else {
    uint32_t bits = ((w >> 20) & 0x7fe) | ((w >> 9) & 0x800)
      | (w & 0xff000) | ((w >> 11) & 0x100000);
    return (int32_t)(bits ^ 0x100000u) - 0x100000;
  }
}

static unsigned call_bit(uint32_t prev) {
  static const uint32_t codes[6] = {0, 2, 0x10, 0x1a, 0xf0, 0xf1};
  unsigned i;
  for (i = 0; i < 6; i++)
    if (prev == (0x293u | (codes[i] << 20))) return 1u << i;
  return 0;
}

static const char *check_text(const Image *im) {
  const unsigned char *text = im->file + PAGE;
  uint32_t prev = 0;
  unsigned seen = 0;
  size_t pc;
  if (u32(text + im->entry_offset) == ECALL) return "RV_ECALL";
  for (pc = 0; pc < im->text_size; pc += 4) {
    uint32_t w = u32(text + pc), op = w & 127;
    int stops = op == 0x6f;
    if (!allowed(w)) return "RV_OPCODE";
    if (op == 0x63 || op == 0x6f) {
      /* Both operands fit in 21 bits. The base is the current PC. */
      int64_t target = (int64_t)pc + displacement(w);
      if (target < 0 || target >= (int64_t)im->text_size || target % 4) return "RV_OPCODE";
      if (u32(text + (size_t)target) == ECALL) return "RV_ECALL";
    }
    if (w == ECALL) {
      unsigned bit = call_bit(prev);
      if (!bit) return "RV_ECALL";
      seen |= bit;
      stops = bit == 1; /* Only HALT has no continuation. */
    }
    if (pc + 4 == im->text_size && !stops) return "RV_OPCODE";
    prev = w;
  }
  return seen == 63 ? NULL : "RV_ECALL";
}

/* The original request is immutable. A null pointer means that the queue
   is empty. A non-null pointer with length zero is an empty vector. */
typedef struct {
  const unsigned char *data;
  size_t len;
} Request;

typedef enum { NEED_LEN, NEED_READ, NEED_WRITE, WRITTEN, HALTED } Phase;

typedef struct {
  const Image *im;
  Request request;
  uint64_t x[32], pc, ro, bss, hint;
  unsigned char stack[STACK_BYTES], data[BSS_BYTES], page[PAGE];
  size_t initialized;
  Phase phase;
  unsigned commits, deferred;
  unsigned char record[PUBLIC_BYTES], digest[SHA256_DIGEST];
} Cpu;

static void put64(unsigned char *dst, uint64_t v) {
  unsigned i;
  for (i = 0; i < 8; i++) dst[i] = (unsigned char)(v >> (8 * i));
}

/* Test the span without forming an unchecked end address. Fetches use
   only the text range. Ordinary accesses cannot make a hint word live. */
static int contains(uint64_t base, size_t size, uint64_t addr, size_t n) {
  return addr >= base && n <= size && addr - base <= size - n;
}

static unsigned char *memory(Cpu *c, uint64_t addr, size_t n, int store) {
  uint64_t bottom = STACK_TOP - STACK_BYTES;
  if (contains(bottom, STACK_BYTES, addr, n)) return c->stack + (addr - bottom);
  if (contains(c->bss, BSS_BYTES, addr, n)) return c->data + (addr - c->bss);
  if (store) return NULL;
  if (contains(c->hint, c->initialized, addr, n)) return c->page + (addr - c->hint);
  if (contains(c->ro, RO_BYTES, addr, n)) return c->im->file + c->im->ro_offset + (addr - c->ro);
  if (contains(TEXT_BASE, c->im->text_size, addr, n))
    return c->im->file + PAGE + (addr - TEXT_BASE);
  return NULL;
}

static uint64_t extend(uint32_t value, uint32_t sign) {
  return (uint64_t)(value ^ sign) - sign;
}

static const char *access_data(Cpu *c, uint32_t w, uint64_t base, uint64_t src,
                               uint64_t *value) {
  unsigned f = (w >> 12) & 7;
  int store = (w & 127) == 0x23;
  size_t width = f == 3 ? 8 : f == 4 ? 1 : 4;
  uint32_t bits = store ? ((w >> 25) << 5) | ((w >> 7) & 31) : w >> 20;
  uint64_t addr = base + extend(bits, 0x800);
  unsigned char *p;
  if (addr % width) return "RV_MEM";
  p = memory(c, addr, width, store);
  if (!p) return "RV_MEM";
  if (store) {
    size_t i;
    for (i = 0; i < width; i++) p[i] = (unsigned char)(src >> (8 * i));
  } else {
    *value = width == 8 ? u64(p) : width == 4 ? u32(p) : *p;
  }
  return NULL;
}

static int readable(Request r) {
  return r.data && r.len && r.len <= HINT_LIMIT && !(r.len % 8);
}

/* Resolve by source ordinal. The image stores its name index in sorted
   order. Check the arity before inspecting any argument, including Flags. */
static int valid_record(const Cpu *c) {
  Request r = c->request;
  uint64_t index = u64(c->record), status = u64(c->record + 8), value = u64(c->record + 16);
  const Entry *e = NULL;
  uint32_t i;
  if (readable(r)) {
    uint64_t selected = u64(r.data);
    for (i = 0; i < c->im->count; i++)
      if (c->im->entries[i].ordinal == selected) {
        e = c->im->entries + i;
        break;
      }
  }
  if (!e || r.len != 8 * (1 + e->arity))
    return index == UINT64_MAX && status == 2 && !value;
  if (index != e->ordinal) return 0;
  for (i = 0; i < e->arity; i++)
    if (e->tags[i] && u64(r.data + 8 * (1 + i)) > 1) return status == 1 && !value;
  return !status && (!e->result || value <= 1);
}

/* Each input permits one fixed call sequence. Hash the snapshot taken at
   WRITE. The guest can reuse its memory before it calls HALT. */
static const char *service(Cpu *c) {
  uint64_t a0 = c->x[10], a1 = c->x[11], a2 = c->x[12];
  switch (c->x[5]) {
    case 0xf0:
      if (c->phase != NEED_LEN) return "RV_ECALL";
      c->x[5] = c->request.data ? c->request.len : UINT64_MAX;
      c->phase = readable(c->request) ? NEED_READ : NEED_WRITE;
      return NULL;
    case 0xf1:
      if (c->phase != NEED_READ || a0 != c->hint || a1 != c->request.len)
        return "RV_ECALL";
      /* Only multiples of eight enter this phase. Include the padded word. */
      c->initialized = c->request.len + 8;
      memcpy(c->page, c->request.data, c->request.len);
      memset(c->page + c->request.len, 0, 8);
      c->phase = NEED_WRITE;
      return NULL;
    case 2:
      if (c->phase != NEED_WRITE || a0 != 13) return "RV_ECALL";
      if (a2 != PUBLIC_BYTES) return "RV_COMMIT";
      if (a1 != c->bss) return "RV_MEM";
      memcpy(c->record, c->data, PUBLIC_BYTES);
      sha256(c->record, PUBLIC_BYTES, c->digest);
      c->phase = WRITTEN;
      return NULL;
    case 0x10:
      if (c->phase != WRITTEN) return "RV_ECALL";
      if (c->commits >= DIGEST_WORDS || a0 != c->commits || a1 > UINT32_MAX)
        return "RV_COMMIT";
      if (a1 != u32(c->digest + 4 * c->commits)) return "RV_COMMIT";
      c->commits++;
      return NULL;
    case 0x1a:
      if (c->phase != WRITTEN) return "RV_ECALL";
      if (c->commits != DIGEST_WORDS || c->deferred >= DIGEST_WORDS
          || a0 != c->deferred || a1) return "RV_COMMIT";
      c->deferred++;
      return NULL;
    case 0:
      if (c->phase != WRITTEN) return "RV_ECALL";
      if (c->commits != DIGEST_WORDS || c->deferred != DIGEST_WORDS) return "RV_COMMIT";
      if (a0 || !valid_record(c)) return "RV_EXIT";
      c->phase = HALTED;
      return NULL;
  }
  return "RV_ECALL";
}

static uint64_t mul_high(uint64_t a, uint64_t b) {
  uint64_t al = (uint32_t)a, ah = a >> 32, bl = (uint32_t)b, bh = b >> 32;
  uint64_t p00 = al * bl, p01 = al * bh, p10 = ah * bl, p11 = ah * bh;
  uint64_t mid = (p00 >> 32) + (uint32_t)p01 + (uint32_t)p10;
  return p11 + (p01 >> 32) + (p10 >> 32) + (mid >> 32);
}

/* check_text has decoded every instruction. The guest cannot change text.
   All operands and register results use unsigned arithmetic. */
static uint64_t reg_op(uint32_t key, uint64_t a, uint64_t b) {
  switch (key) {
    case 0: return a + b;
    case 3: return a < b;
    case 4: return a ^ b;
    case 6: return a | b;
    case 7: return a & b;
    case 8: return a * b;
    case 11: return mul_high(a, b);
    case 13: return b ? a / b : UINT64_MAX;
    case 15: return b ? a % b : a;
    case 256: return a - b;
  }
  return 0;
}

static uint64_t immediate_op(uint32_t f, uint64_t a, uint64_t imm) {
  switch (f) {
    case 0: return a + imm;
    case 1: return a << (imm & 63);
    case 3: return a < imm;
    case 4: return a ^ imm;
    case 7: return a & imm;
  }
  return 0;
}

static uint64_t word_op(uint32_t f, uint32_t a, uint32_t b) {
  uint32_t v;
  if (f == 1) v = a << (b & 31);
  else if (f == 5) v = a >> (b & 31);
  else v = a + b;
  return extend(v, 0x80000000u);
}

static const char *step(Cpu *c, uint32_t w) {
  uint32_t op = w & 127, rd = (w >> 7) & 31, f = (w >> 12) & 7;
  uint64_t a = c->x[(w >> 15) & 31], b = c->x[(w >> 20) & 31];
  uint64_t imm = extend(w >> 20, 0x800), v = 0;
  const char *err;
  if (op == 0x6f || op == 0x63) {
    int taken = op == 0x6f || (f == 0 ? a == b : f == 1 ? a != b : a >= b);
    c->pc += taken ? (uint64_t)displacement(w) : 4;
    return NULL;
  }
  c->pc += 4;
  switch (op) {
    case 0x37: v = extend(w & 0xfffff000u, 0x80000000u); break;
    case 0x03: case 0x23:
      err = access_data(c, w, a, b, &v);
      if (err || op == 0x23) return err;
      break;
    case 0x13: v = immediate_op(f, a, imm); break;
    case 0x1b: v = word_op(f, (uint32_t)a, (uint32_t)imm); break;
    case 0x3b: v = word_op(0, (uint32_t)a, (uint32_t)b); break;
    case 0x33: v = reg_op((w >> 25) * 8 + f, a, b); break;
    case 0x73: return service(c);
  }
  if (rd) c->x[rd] = v;
  return NULL;
}

static const char *execute(Cpu *c) {
  uint32_t count;
  for (count = 0; count < FUEL; count++) {
    const char *err;
    const unsigned char *ip;
    if (c->pc % 4 || !contains(TEXT_BASE, c->im->text_size, c->pc, 4)) return "RV_MEM";
    ip = c->im->file + PAGE + (c->pc - TEXT_BASE);
    err = step(c, u32(ip));
    if (err || c->phase == HALTED) return err;
  }
  return "RV_FUEL";
}

static const char *run(const Image *im, const unsigned char *data, size_t len) {
  Cpu *c = calloc(1, sizeof *c);
  const char *err;
  if (!c) return "RV_MEM";
  c->im = im;
  c->request.data = data;
  c->request.len = len;
  c->phase = NEED_LEN;
  c->pc = TEXT_BASE + im->entry_offset;
  c->ro = STACK_TOP + im->ro_offset;
  c->bss = c->ro + PAGE;
  c->hint = c->bss + PAGE;
  err = execute(c);
  if (!err) {
    uint64_t status = u64(c->record + 8);
    int ok;
    if (status == 0) ok = printf("%llu\n", (unsigned long long)u64(c->record + 16));
    else ok = puts(status == 1 ? "Refused" : "status 2");
    if (ok < 0 || fflush(stdout)) err = "USAGE";
  }
  free(c);
  return err;
}

static const char *line_request(const Image *im, const unsigned char *s, size_t n) {
  unsigned char bytes[HINT_LIMIT + 8];
  size_t pos = 0, len = 8;
  Entry key = {0};
  const Entry *e;
  while (pos < n && s[pos] != ' ') pos++;
  if (pos > 255 || !identifier(s, (uint32_t)pos)) return "USAGE";
  key.name = s;
  key.length = (uint32_t)pos;
  e = bsearch(&key, im->entries, im->count, sizeof *im->entries, compare_entries);
  if (!e) return "USAGE";
  put64(bytes, e->ordinal);
  while (pos < n) {
    uint64_t v = 0;
    pos++;
    if (len == sizeof bytes || pos == n || s[pos] == ' ') return "USAGE";
    while (pos < n && s[pos] != ' ') {
      unsigned digit = (unsigned)s[pos++] - '0';
      if (digit > 9 || v > (UINT64_MAX - digit) / 10) return "USAGE";
      v = v * 10 + digit;
    }
    put64(bytes + len, v);
    len += 8;
  }
  return run(im, bytes, len);
}

static const char *batch(const Image *im) {
  unsigned char line[LINE_LIMIT];
  size_t n = 0;
  int ch, any = 0;
  while ((ch = fgetc(stdin)) != EOF) {
    if (ch == '\n') {
      const char *err = line_request(im, line, n);
      if (err) return err;
      any = 1;
      n = 0;
    } else {
      if (n == sizeof line || !ch || ch > 127) return "USAGE";
      line[n++] = (unsigned char)ch;
    }
  }
  if (ferror(stdin)) return "USAGE";
  if (n) return line_request(im, line, n);
  return any ? NULL : "USAGE";
}

static int hex_digit(int ch) {
  if (ch >= '0' && ch <= '9') return ch - '0';
  if (ch >= 'A' && ch <= 'F') return ch - 'A' + 10;
  if (ch >= 'a' && ch <= 'f') return ch - 'a' + 10;
  return -1;
}

static const char *raw_request(const Image *im, const char *s) {
  unsigned char bytes[PAGE];
  size_t n = 0;
  while (*s) {
    int high = hex_digit(s[0]), low = hex_digit(s[1]);
    if (n == sizeof bytes || high < 0 || low < 0) return "USAGE";
    bytes[n++] = (unsigned char)(16 * high + low);
    s += 2;
  }
  return run(im, bytes, n);
}

int main(int argc, char **argv) {
  Image im = {0};
  int check = argc == 3 && !strcmp(argv[2], "--check");
  int lines = argc == 3 && !strcmp(argv[2], "--run");
  int absent = argc == 3 && !strcmp(argv[2], "--no-hint");
  int raw = argc == 4 && !strcmp(argv[2], "--raw-hint");
  const char *err = check || lines || absent || raw ? read_image(&im, argv[1]) : "USAGE";
  if (!err && !layout(&im)) err = "RV_ELF";
  if (!err) err = parse_note(&im);
  if (!err) err = check_text(&im);
  if (!err && lines) err = batch(&im);
  if (!err && absent) err = run(&im, NULL, 0);
  if (!err && raw) err = raw_request(&im, argv[3]);
  free(im.entries);
  free(im.file);
  if (!err) return 0;
  fprintf(stderr, "rvtool: %s\n", err);
  return !strcmp(err, "USAGE") ? 2 : 1;
}
