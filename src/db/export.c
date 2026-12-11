/* The canonical tree decoder and term printer of the codebase database
 * (S3 U5 and U6; ported from notary-lang 215253e for trustee-lang). Decodes
 * canonical tree bytes (the inverse of src/db/tree.c) and prints surface text
 * for one named definition or for the full program. No global mutable state. */
#define _POSIX_C_SOURCE 200809L
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "base/field.h"
#include "db/export.h"
#include "db/store.h"

#define EX_HASH_BYTES 32u
#define EX_MAX_DEPTH 4096u
#define EX_FRESH_TRIES 64u

/* Tree node tags: must stay equal to src/db/tree.c. */
typedef enum {
  EX_TAG_NONE = 0x00,
  EX_TAG_VAR = 0x01,
  EX_TAG_DEF = 0x02,
  EX_TAG_ITEM = 0x03,
  EX_TAG_NAT = 0x04,
  EX_TAG_UNIV = 0x05,
  EX_TAG_LAM = 0x06,
  EX_TAG_PI = 0x07,
  EX_TAG_SIGMA = 0x08,
  EX_TAG_APP = 0x09,
  EX_TAG_OP = 0x0a,
  EX_TAG_PLAM = 0x0b,
  EX_TAG_PAPP = 0x0c,
  EX_TAG_PATHP = 0x0d,
  EX_TAG_IZERO = 0x0e,
  EX_TAG_IONE = 0x0f,
  EX_TAG_INEG = 0x10,
  EX_TAG_IMEET = 0x11,
  EX_TAG_IJOIN = 0x12,
  EX_TAG_WORD = 0x13
} ExTag;

/* Op sub-tags: must stay equal to src/db/tree.c. */
typedef enum {
  EX_OP_FAMILY = 0x01,
  EX_OP_CTOR = 0x02,
  EX_OP_PROJ = 0x03,
  EX_OP_FOLD = 0x04,
  EX_OP_CARRIER = 0x05,
  EX_OP_PLAIN = 0x06,
  EX_OP_ELIM = 0x07
} ExOpTag;

/* Precedence levels, loosest first. */
typedef enum {
  EX_LV_TERM = 0,
  EX_LV_JOIN = 1,
  EX_LV_MEET = 2,
  EX_LV_PAPP = 3,
  EX_LV_APP = 4,
  EX_LV_ATOM = 5
} ExLevel;

typedef struct ExNode ExNode;
struct ExNode {
  ExTag tag;
  ExOpTag op_sub;
  unsigned char sub;
  unsigned char carrier;
  uint64_t num;
  const unsigned char *hash;
  const char *name;
  const char *extra;
  const ExNode *a;
  const ExNode *b;
  const ExNode *const *args;
  uint32_t argc;
};

typedef struct {
  Arena *arena;
  const unsigned char *bytes;
  size_t len;
  size_t pos;
  unsigned depth;
  int ok;
  int oom;
} ExReader;

typedef struct {
  char *data;
  size_t len;
  size_t cap;
  int oom;
} ExBuf;

typedef struct {
  const char *name;
  const unsigned char *hash;
} ExName;

typedef struct {
  const Machine *m;
  Arena *arena;
  const ExName *names;
  uint32_t name_count;
  ExBuf *out;
  const ExNode *root_term;
  const ExNode *root_type;
  const char **binders;
  uint32_t binder_cap;
  uint32_t depth;
  int in_type;
  const char *shape;
} ExPrinter;

/* Reserved surface words that a fresh binder name must not take:
   the 13 keywords, 4 reserved names, 6 time words, and 5 path/interval words. */
static const char *const EX_WORDS[] = {
  "def", "rec", "fun", "family", "axiom", "Type", "Sigma",
  "state", "event", "and", "cofamily", "sealed", "law",
  "Bool", "Text", "Prop", "SProp",
  "now", "block", "timestamp", "time", "clock", "epoch",
  "I", "i0", "i1", "Path", "PathP"
};

static const char EX_HEX[] = "0123456789abcdef";

/* --- Canonical tree decoder --- */

static int ex_read_byte(ExReader *r, unsigned char *out) {
  if (!r->ok || r->pos >= r->len) {
    r->ok = 0;
    return 0;
  }
  *out = r->bytes[r->pos++];
  return 1;
}

static int ex_read_bytes(ExReader *r, size_t n, const unsigned char **out) {
  if (!r->ok || n > r->len - r->pos) {
    r->ok = 0;
    return 0;
  }
  *out = r->bytes + r->pos;
  r->pos += n;
  return 1;
}

static int ex_read_be64(ExReader *r, uint64_t *out) {
  const unsigned char *p = NULL;
  uint64_t v = 0;
  size_t i;
  if (!ex_read_bytes(r, 8u, &p)) return 0;
  for (i = 0; i < 8u; i++)
    v = (v << 8) | (uint64_t)p[i];
  *out = v;
  return 1;
}

static int ex_read_leb(ExReader *r, uint64_t *out) {
  uint64_t v = 0;
  unsigned shift = 0;
  unsigned char b = 0;
  while (ex_read_byte(r, &b)) {
    if (shift == 63u && b > 1u) {
      r->ok = 0;
      return 0;
    }
    v |= (uint64_t)(b & 0x7fu) << shift;
    if ((b & 0x80u) == 0u) {
      *out = v;
      return 1;
    }
    if (shift >= 63u) {
      r->ok = 0;
      return 0;
    }
    shift += 7u;
  }
  r->ok = 0;
  return 0;
}

static const char *ex_read_text(ExReader *r) {
  uint64_t n = 0;
  const unsigned char *p = NULL;
  char *copy;
  if (!ex_read_leb(r, &n)) return NULL;
  if (n > (uint64_t)(r->len - r->pos)) {
    r->ok = 0;
    return NULL;
  }
  if (!ex_read_bytes(r, (size_t)n, &p)) return NULL;
  if (n > 0u && memchr(p, 0, (size_t)n) != NULL) {
    r->ok = 0;
    return NULL;
  }
  copy = arena_strndup(r->arena, (const char *)p, (size_t)n);
  if (copy == NULL) {
    r->oom = 1;
    r->ok = 0;
    return NULL;
  }
  return copy;
}

static const ExNode *ex_node(ExReader *r, int allow_none);

static int ex_read_args(ExReader *r, const ExNode *const **out_args, uint32_t *out_argc) {
  uint64_t count = 0;
  const ExNode **args;
  uint32_t i;
  if (!ex_read_leb(r, &count)) return 0;
  if (count > (uint64_t)(r->len - r->pos) || count > (uint64_t)UINT32_MAX) {
    r->ok = 0;
    return 0;
  }
  if (count == 0u) {
    *out_args = NULL;
    *out_argc = 0u;
    return 1;
  }
  args = arena_alloc(r->arena, (size_t)count * sizeof *args);
  if (args == NULL) {
    r->oom = 1;
    r->ok = 0;
    return 0;
  }
  for (i = 0; i < (uint32_t)count; i++) {
    args[i] = ex_node(r, 0);
    if (!r->ok || args[i] == NULL) {
      r->ok = 0;
      return 0;
    }
  }
  *out_args = args;
  *out_argc = (uint32_t)count;
  return 1;
}

static int ex_read_op(ExReader *r, ExNode *n) {
  unsigned char sb = 0;
  unsigned char flag = 0;
  ExOpTag sub;
  if (!ex_read_byte(r, &sb)) return 0;
  if (sb < (unsigned char)EX_OP_FAMILY || sb > (unsigned char)EX_OP_ELIM) {
    r->ok = 0;
    return 0;
  }
  sub = (ExOpTag)sb;
  n->op_sub = sub;
  switch (sub) {
    case EX_OP_FAMILY:
    case EX_OP_CTOR:
    case EX_OP_FOLD:
    case EX_OP_PLAIN:
      n->name = ex_read_text(r);
      if (!r->ok) return 0;
      return ex_read_args(r, &n->args, &n->argc);
    case EX_OP_PROJ:
      n->name = ex_read_text(r);
      if (!r->ok || !ex_read_leb(r, &n->num)) return 0;
      return ex_read_args(r, &n->args, &n->argc);
    case EX_OP_CARRIER:
      n->name = ex_read_text(r);
      if (!r->ok || !ex_read_byte(r, &n->carrier)) return 0;
      if (n->carrier < 0x01u || n->carrier > 0x03u) {
        r->ok = 0;
        return 0;
      }
      return ex_read_args(r, &n->args, &n->argc);
    case EX_OP_ELIM:
      n->name = ex_read_text(r);
      if (!r->ok || !ex_read_byte(r, &flag)) return 0;
      if (flag == 0x01u) {
        n->extra = ex_read_text(r);
        if (!r->ok) return 0;
      } else if (flag != 0x00u) {
        r->ok = 0;
        return 0;
      }
      return ex_read_args(r, &n->args, &n->argc);
  }
  r->ok = 0;
  return 0;
}

static int ex_read_payload(ExReader *r, ExNode *n, ExTag tag) {
  unsigned char sort = 0;
  switch (tag) {
    case EX_TAG_NONE:
      r->ok = 0;
      return 0;
    case EX_TAG_VAR:
      return ex_read_leb(r, &n->num);
    case EX_TAG_DEF:
      return ex_read_bytes(r, EX_HASH_BYTES, &n->hash);
    case EX_TAG_ITEM:
      n->name = ex_read_text(r);
      return r->ok;
    case EX_TAG_NAT:
    case EX_TAG_UNIV:
      return ex_read_be64(r, &n->num);
    case EX_TAG_WORD:
      if (!ex_read_byte(r, &sort)) return 0;
      if (sort != 0x01u && sort != 0x02u && sort != 0x03u) {
        r->ok = 0;
        return 0;
      }
      n->sub = sort;
      return ex_read_bytes(r, EX_HASH_BYTES, &n->hash);
    case EX_TAG_LAM:
      n->a = ex_node(r, 1);
      if (!r->ok) return 0;
      n->b = ex_node(r, 0);
      return r->ok;
    case EX_TAG_PLAM:
      n->a = ex_node(r, 1);
      if (!r->ok || n->a != NULL) {
        r->ok = 0;
        return 0;
      }
      n->b = ex_node(r, 0);
      return r->ok;
    case EX_TAG_PI:
    case EX_TAG_SIGMA:
    case EX_TAG_APP:
    case EX_TAG_IMEET:
    case EX_TAG_IJOIN:
      n->a = ex_node(r, 0);
      if (!r->ok) return 0;
      n->b = ex_node(r, 0);
      return r->ok;
    case EX_TAG_INEG:
      n->a = ex_node(r, 0);
      return r->ok;
    case EX_TAG_PAPP:
      n->a = ex_node(r, 0);
      if (!r->ok) return 0;
      n->b = ex_node(r, 0);
      if (!r->ok) return 0;
      return ex_read_args(r, &n->args, &n->argc);
    case EX_TAG_PATHP:
      n->a = ex_node(r, 1);
      if (!r->ok) return 0;
      n->b = ex_node(r, 0);
      if (!r->ok) return 0;
      return ex_read_args(r, &n->args, &n->argc);
    case EX_TAG_OP:
      return ex_read_op(r, n);
    case EX_TAG_IZERO:
    case EX_TAG_IONE:
      return 1;
  }
  r->ok = 0;
  return 0;
}

static const ExNode *ex_node(ExReader *r, int allow_none) {
  unsigned char b = 0;
  ExTag tag;
  ExNode *n;
  if (!r->ok || r->depth >= EX_MAX_DEPTH) {
    r->ok = 0;
    return NULL;
  }
  if (!ex_read_byte(r, &b)) return NULL;
  if (b > (unsigned char)EX_TAG_WORD) {
    r->ok = 0;
    return NULL;
  }
  tag = (ExTag)b;
  if (tag == EX_TAG_NONE) {
    if (!allow_none) r->ok = 0;
    return NULL;
  }
  n = arena_alloc(r->arena, sizeof *n);
  if (n == NULL) {
    r->oom = 1;
    r->ok = 0;
    return NULL;
  }
  memset(n, 0, sizeof *n);
  n->tag = tag;
  r->depth++;
  if (!ex_read_payload(r, n, tag)) {
    r->depth--;
    r->ok = 0;
    return NULL;
  }
  r->depth--;
  return n;
}

/* Copies BLOB into ARENA so hash pointers outlive sqlite3_finalize. */
static const ExNode *ex_decode(Arena *arena, const void *blob, int blob_len, int *ok, int *oom) {
  unsigned char *copy;
  ExReader r;
  const ExNode *root;
  *ok = 0;
  *oom = 0;
  if (blob == NULL || blob_len <= 0) return NULL;
  copy = arena_alloc(arena, (size_t)blob_len);
  if (copy == NULL) {
    *oom = 1;
    return NULL;
  }
  memcpy(copy, blob, (size_t)blob_len);
  r.arena = arena;
  r.bytes = copy;
  r.len = (size_t)blob_len;
  r.pos = 0;
  r.depth = 0;
  r.ok = 1;
  r.oom = 0;
  root = ex_node(&r, 0);
  if (r.oom) {
    *oom = 1;
    return NULL;
  }
  if (!r.ok || root == NULL || r.pos != r.len) return NULL;
  *ok = 1;
  return root;
}

/* --- Output buffer --- */

static int ex_grow(ExBuf *b, size_t need) {
  size_t cap;
  char *next;
  if (b->oom) return 0;
  if (need >= ((size_t)-1) - b->len) {
    b->oom = 1;
    return 0;
  }
  if (need + 1u <= b->cap - b->len) return 1;
  cap = b->cap == 0 ? 256u : b->cap;
  while (cap - b->len < need + 1u) {
    if (cap > ((size_t)-1) / 2u) {
      b->oom = 1;
      return 0;
    }
    cap *= 2u;
  }
  next = realloc(b->data, cap);
  if (next == NULL) {
    b->oom = 1;
    return 0;
  }
  b->data = next;
  b->cap = cap;
  return 1;
}

static void ex_putn(ExBuf *b, const char *s, size_t n) {
  if (!ex_grow(b, n)) return;
  if (n > 0u) memcpy(b->data + b->len, s, n);
  b->len += n;
  b->data[b->len] = '\0';
}

static void ex_put(ExBuf *b, const char *s) {
  ex_putn(b, s, strlen(s));
}

static void ex_putc(ExBuf *b, char c) {
  ex_putn(b, &c, 1u);
}

/* --- Name resolution and fresh binders --- */

static int ex_same(const char *a, const char *b) {
  return a != NULL && b != NULL && strcmp(a, b) == 0;
}

static int ex_in_tree(const ExNode *n, const char *cand) {
  uint32_t i;
  if (n == NULL) return 0;
  if (n->tag == EX_TAG_ITEM && ex_same(n->name, cand)) return 1;
  if (n->tag == EX_TAG_OP && (ex_same(n->name, cand) || ex_same(n->extra, cand))) return 1;
  if (ex_in_tree(n->a, cand) || ex_in_tree(n->b, cand)) return 1;
  for (i = 0; i < n->argc; i++) {
    if (ex_in_tree(n->args[i], cand)) return 1;
  }
  return 0;
}

static int ex_ctor_has(const CtorInfo *c, const char *cand) {
  uint32_t i;
  if (ex_same(c->name, cand)) return 1;
  for (i = 0; i < c->field_count; i++) {
    if (ex_same(c->fields[i].name, cand)) return 1;
  }
  return 0;
}

static int ex_machine_has(const Machine *m, const char *cand) {
  uint32_t i;
  for (i = 0; i < m->def_count; i++) {
    if (ex_same(m->defs[i].name, cand)) return 1;
  }
  for (i = 0; i < m->family_count; i++) {
    if (ex_same(m->families[i].name, cand)) return 1;
  }
  for (i = 0; i < m->ctor_count; i++) {
    if (ex_ctor_has(&m->ctors[i], cand)) return 1;
  }
  return 0;
}

static int ex_taken(const ExPrinter *p, const char *cand) {
  size_t w;
  uint32_t i;
  for (w = 0; w < sizeof EX_WORDS / sizeof EX_WORDS[0]; w++) {
    if (ex_same(EX_WORDS[w], cand)) return 1;
  }
  for (i = 0; i < p->name_count; i++) {
    if (ex_same(p->names[i].name, cand)) return 1;
  }
  if (ex_machine_has(p->m, cand)) return 1;
  if (ex_in_tree(p->root_term, cand) || ex_in_tree(p->root_type, cand)) return 1;
  for (i = 0; i < p->depth; i++) {
    if (ex_same(p->binders[i], cand)) return 1;
  }
  return 0;
}

static void ex_refuse(ExPrinter *p, const char *shape) {
  if (p->shape == NULL) p->shape = shape;
}

static const char *ex_fresh(ExPrinter *p) {
  uint32_t n = p->depth;
  uint32_t tries;
  char buf[32];
  for (tries = 0; tries < EX_FRESH_TRIES; tries++) {
    snprintf(buf, sizeof buf, "x%u", (unsigned)n);
    if (!ex_taken(p, buf)) {
      char *copy = arena_strndup(p->arena, buf, strlen(buf));
      if (copy == NULL) {
        p->out->oom = 1;
        return NULL;
      }
      return copy;
    }
    n += 1u;
  }
  ex_refuse(p, "no fresh binder name");
  return NULL;
}

static const char *ex_name_of(const ExPrinter *p, const unsigned char *hash) {
  uint32_t i;
  for (i = 0; i < p->name_count; i++) {
    if (memcmp(p->names[i].hash, hash, EX_HASH_BYTES) == 0) return p->names[i].name;
  }
  return NULL;
}

static int ex_push(ExPrinter *p, const char *name) {
  if (name == NULL) return 0;
  if (p->depth >= p->binder_cap) {
    ex_refuse(p, "binder stack overflow");
    return 0;
  }
  p->binders[p->depth++] = name;
  return 1;
}

static void ex_pop(ExPrinter *p) {
  if (p->depth > 0u) p->depth--;
}

/* --- Tree queries --- */

static uint32_t ex_count(const ExNode *n) {
  uint32_t total = 1u;
  uint32_t i;
  if (n == NULL) return 0u;
  total += ex_count(n->a);
  total += ex_count(n->b);
  for (i = 0; i < n->argc; i++)
    total += ex_count(n->args[i]);
  return total;
}

static int ex_uses(const ExNode *n, uint32_t index) {
  uint32_t i;
  if (n == NULL) return 0;
  switch (n->tag) {
    case EX_TAG_NONE:
    case EX_TAG_DEF:
    case EX_TAG_ITEM:
    case EX_TAG_NAT:
    case EX_TAG_UNIV:
    case EX_TAG_IZERO:
    case EX_TAG_IONE:
    case EX_TAG_WORD:
      return 0;
    case EX_TAG_VAR:
      return n->num == (uint64_t)index;
    case EX_TAG_LAM:
    case EX_TAG_PI:
    case EX_TAG_SIGMA:
      return ex_uses(n->a, index) || ex_uses(n->b, index + 1u);
    case EX_TAG_PLAM:
      return ex_uses(n->b, index + 1u);
    case EX_TAG_APP:
    case EX_TAG_PAPP:
    case EX_TAG_IMEET:
    case EX_TAG_IJOIN:
      return ex_uses(n->a, index) || ex_uses(n->b, index);
    case EX_TAG_INEG:
      return ex_uses(n->a, index);
    case EX_TAG_PATHP:
      if (n->a != NULL) {
        if (ex_uses(n->a, index)) return 1;
      } else {
        if (ex_uses(n->b, index + 1u)) return 1;
      }
      for (i = 0; i < n->argc; i++) {
        if (ex_uses(n->args[i], index)) return 1;
      }
      return 0;
    case EX_TAG_OP:
      for (i = 0; i < n->argc; i++) {
        if (ex_uses(n->args[i], index)) return 1;
      }
      return 0;
  }
  return 0;
}

static size_t ex_cofamily_len(const ExNode *n) {
  size_t len;
  if (n == NULL || n->tag != EX_TAG_PI || n->a == NULL || n->b == NULL) return 0u;
  if (ex_uses(n->b, 0u)) return 0u;
  if (n->a->tag != EX_TAG_OP || n->a->op_sub != EX_OP_FAMILY || n->a->argc != 0u || n->a->name == NULL) return 0u;
  len = strlen(n->a->name);
  if (len <= 4u || strcmp(n->a->name + len - 4u, ".pos") != 0) return 0u;
  return len - 4u;
}

static int ex_is_f_val(const ExNode *n) {
  return n->tag == EX_TAG_OP && n->op_sub == EX_OP_PLAIN && n->name != NULL && ex_same(n->name, "fVal");
}

static ExLevel ex_level(const ExNode *n) {
  switch (n->tag) {
    case EX_TAG_NONE:
    case EX_TAG_VAR:
    case EX_TAG_DEF:
    case EX_TAG_ITEM:
    case EX_TAG_NAT:
    case EX_TAG_WORD:
    case EX_TAG_IZERO:
    case EX_TAG_IONE:
    case EX_TAG_INEG:
      return EX_LV_ATOM;
    case EX_TAG_UNIV:
    case EX_TAG_SIGMA:
    case EX_TAG_APP:
    case EX_TAG_PATHP:
      return EX_LV_APP;
    case EX_TAG_OP:
      if (n->op_sub == EX_OP_PLAIN && ex_same(n->name, "system")) return EX_LV_TERM;
      if (ex_is_f_val(n)) return EX_LV_ATOM;
      return n->argc == 0u ? EX_LV_ATOM : EX_LV_APP;
    case EX_TAG_PAPP:
      return EX_LV_PAPP;
    case EX_TAG_IMEET:
      return EX_LV_MEET;
    case EX_TAG_IJOIN:
      return EX_LV_JOIN;
    case EX_TAG_LAM:
    case EX_TAG_PLAM:
      return EX_LV_TERM;
    case EX_TAG_PI:
      return ex_cofamily_len(n) > 0u ? EX_LV_APP : EX_LV_TERM;
  }
  return EX_LV_TERM;
}

/* --- Term printer --- */

static void ex_print_ctx(ExPrinter *p, const ExNode *n, ExLevel need, int infer);

static void ex_print(ExPrinter *p, const ExNode *n, ExLevel need) {
  ex_print_ctx(p, n, need, 0);
}

static void ex_head(ExPrinter *p, const ExNode *n, ExLevel need) {
  if (p->shape != NULL || p->out->oom) return;
  if (n != NULL && n->tag == EX_TAG_LAM && n->a == NULL) {
    ex_refuse(p, "bare lambda in infer position");
    return;
  }
  ex_print_ctx(p, n, need, 1);
}

static void ex_lam(ExPrinter *p, const ExNode *n, int infer) {
  const char *name = ex_fresh(p);
  if (name == NULL) return;
  if (n->a != NULL) {
    ex_put(p->out, "fun (");
    ex_put(p->out, name);
    ex_put(p->out, " : ");
    ex_print(p, n->a, EX_LV_TERM);
    ex_put(p->out, ") => ");
  } else {
    ex_put(p->out, "fun ");
    ex_put(p->out, name);
    ex_put(p->out, " => ");
  }
  if (!ex_push(p, name)) return;
  ex_print_ctx(p, n->b, EX_LV_TERM, infer);
  ex_pop(p);
}

static void ex_plam(ExPrinter *p, const ExNode *n, int infer) {
  const char *name = ex_fresh(p);
  if (name == NULL) return;
  ex_put(p->out, "fun (");
  ex_put(p->out, name);
  ex_put(p->out, " : I) => ");
  if (!ex_push(p, name)) return;
  ex_print_ctx(p, n->b, EX_LV_TERM, infer);
  ex_pop(p);
}

static void ex_pi(ExPrinter *p, const ExNode *n) {
  size_t cflen = ex_cofamily_len(n);
  const char *name;
  if (cflen > 0u) {
    ex_putn(p->out, n->a->name, cflen);
    ex_putc(p->out, ' ');
    if (!ex_push(p, "_")) return;
    ex_print(p, n->b, EX_LV_ATOM);
    ex_pop(p);
    return;
  }
  name = ex_fresh(p);
  if (name == NULL) return;
  if (!ex_uses(n->b, 0u)) {
    ex_print(p, n->a, EX_LV_JOIN);
    ex_put(p->out, " -> ");
  } else {
    ex_put(p->out, "(");
    ex_put(p->out, name);
    ex_put(p->out, " : ");
    ex_print(p, n->a, EX_LV_TERM);
    ex_put(p->out, ") -> ");
  }
  if (!ex_push(p, name)) return;
  ex_print(p, n->b, EX_LV_TERM);
  ex_pop(p);
}

static void ex_sigma(ExPrinter *p, const ExNode *n) {
  const char *name = ex_fresh(p);
  if (name == NULL) return;
  ex_put(p->out, "Sigma (");
  ex_put(p->out, name);
  ex_put(p->out, " : ");
  ex_print(p, n->a, EX_LV_TERM);
  ex_put(p->out, ") ");
  if (!ex_push(p, name)) return;
  ex_print(p, n->b, EX_LV_ATOM);
  ex_pop(p);
}

static void ex_pathp(ExPrinter *p, const ExNode *n) {
  if (n->argc != 2u) {
    ex_refuse(p, "bad PathP arity");
    return;
  }
  if (n->a != NULL) {
    ex_put(p->out, "Path ");
    ex_print(p, n->a, EX_LV_ATOM);
  } else {
    const char *name = ex_fresh(p);
    if (name == NULL) return;
    ex_put(p->out, "PathP (fun (");
    ex_put(p->out, name);
    ex_put(p->out, " : I) => ");
    if (!ex_push(p, name)) return;
    ex_print(p, n->b, EX_LV_TERM);
    ex_pop(p);
    ex_putc(p->out, ')');
  }
  ex_putc(p->out, ' ');
  ex_print(p, n->args[0], EX_LV_ATOM);
  ex_putc(p->out, ' ');
  ex_print(p, n->args[1], EX_LV_ATOM);
}

static const CtorInfo *ex_ctor_with_field(const Machine *m, const char *field) {
  uint32_t i;
  uint32_t j;
  for (i = 0; i < m->ctor_count; i++) {
    for (j = 0; j < m->ctors[i].field_count; j++) {
      if (ex_same(m->ctors[i].fields[j].name, field)) return &m->ctors[i];
    }
  }
  return NULL;
}

static const char *ex_proj_field(ExPrinter *p, const char *ctor_name, uint64_t field) {
  uint32_t i;
  for (i = 0; i < p->m->ctor_count; i++) {
    const CtorInfo *c = &p->m->ctors[i];
    if (ex_same(c->name, ctor_name)) {
      const char *fname;
      if (field >= (uint64_t)c->field_count) {
        ex_refuse(p, "projection field out of range");
        return NULL;
      }
      fname = c->fields[field].name;
      if (ex_ctor_with_field(p->m, fname) != c) {
        ex_refuse(p, "ambiguous projection field");
        return NULL;
      }
      return fname;
    }
  }
  ex_refuse(p, "unknown projection constructor");
  return NULL;
}

static const FamilyInfo *ex_family(const Machine *m, const char *name) {
  uint32_t i;
  for (i = 0; i < m->family_count; i++) {
    if (ex_same(m->families[i].name, name)) return &m->families[i];
  }
  return NULL;
}

static const CtorInfo *ex_ctor(const Machine *m, const char *name) {
  uint32_t i;
  for (i = 0; i < m->ctor_count; i++) {
    if (ex_same(m->ctors[i].name, name)) return &m->ctors[i];
  }
  return NULL;
}

static int ex_is_orbit_name(const char *s) {
  return ex_same(s, "Orbit") || ex_same(s, "orbitProj") || ex_same(s, "orbitEq") || ex_same(s, "orbitSquash");
}

static void ex_system(ExPrinter *p, const ExNode *n) {
  uint32_t i;
  int uses = 0;
  const char *name;
  if ((n->argc & 1u) != 0u) {
    ex_refuse(p, "bad system arity");
    return;
  }
  for (i = 0; i < n->argc; i += 2u) {
    if (n->args[i + 1u] == NULL || n->args[i + 1u]->tag != EX_TAG_PLAM) {
      ex_refuse(p, "bad system branch");
      return;
    }
    if (ex_uses(n->args[i + 1u]->b, 0u)) uses = 1;
  }
  name = uses ? ex_fresh(p) : "_";
  if (name == NULL) return;
  ex_put(p->out, "fun (");
  ex_put(p->out, name);
  ex_put(p->out, " : I) => [");
  if (n->argc == 0u) {
    ex_put(p->out, " ]");
    return;
  }
  for (i = 0; i < n->argc; i += 2u) {
    ex_put(p->out, i == 0u ? " " : ", ");
    ex_print(p, n->args[i], EX_LV_JOIN);
    ex_put(p->out, " -> ");
    if (!ex_push(p, name)) return;
    ex_print(p, n->args[i + 1u]->b, EX_LV_TERM);
    ex_pop(p);
  }
  ex_put(p->out, " ]");
}

static const char *ex_op_word(ExPrinter *p, const ExNode *n) {
  switch (n->op_sub) {
    case EX_OP_FAMILY:
      if (n->name == NULL || strchr(n->name, '.') != NULL) {
        ex_refuse(p, "internal op");
        return NULL;
      }
      if (!ex_is_orbit_name(n->name) && ex_family(p->m, n->name) == NULL) {
        ex_refuse(p, "unknown family");
        return NULL;
      }
      return n->name;
    case EX_OP_CTOR:
      if (n->name == NULL || strchr(n->name, '.') != NULL) {
        ex_refuse(p, "internal op");
        return NULL;
      }
      if (!ex_is_orbit_name(n->name) && ex_ctor(p->m, n->name) == NULL) {
        ex_refuse(p, "unknown constructor");
        return NULL;
      }
      return n->name;
    case EX_OP_CARRIER:
      if (n->name == NULL || strchr(n->name, '.') != NULL) {
        ex_refuse(p, "internal op");
        return NULL;
      }
      return n->name;
    case EX_OP_PROJ:
      return ex_proj_field(p, n->name, n->num);
    case EX_OP_FOLD:
      return "fold";
    case EX_OP_ELIM:
      return "elim";
    case EX_OP_PLAIN:
      if (ex_same(n->name, "foldNat") || ex_same(n->name, "foldList")) return "fold";
      if (ex_same(n->name, "mapOf")) return "mapEmpty";
      if (ex_same(n->name, "finCase")) {
        ex_refuse(p, "finCase");
        return NULL;
      }
      if (ex_same(n->name, "?") || n->name == NULL || strchr(n->name, '.') != NULL) {
        ex_refuse(p, "internal op");
        return NULL;
      }
      return n->name;
  }
  ex_refuse(p, "unknown op sub-tag");
  return NULL;
}

/* Emits `((fun (x : TY [ARG]) => x) ` so a hex literal in infer mode has a
   type hint and beta-reduces back to the same value in normalized types. */
static int ex_ascribe_open(ExPrinter *p, const char *ty, const char *arg) {
  const char *name = ex_fresh(p);
  if (name == NULL) return 0;
  ex_put(p->out, "((fun (");
  ex_put(p->out, name);
  ex_put(p->out, " : ");
  ex_put(p->out, ty);
  if (arg != NULL) {
    ex_putc(p->out, ' ');
    ex_put(p->out, arg);
  }
  ex_put(p->out, ") => ");
  ex_put(p->out, name);
  ex_put(p->out, ") ");
  return 1;
}

/* S6 U3: a canonical fVal [p, w0, w1, w2, w3] prints as 0x and minimal
   lowercase hex digits. A non-canonical value refuses. */
static void ex_f_val(ExPrinter *p, const ExNode *n, int infer) {
  const ExNode *tag;
  uint64_t w[4];
  uint32_t j;
  int ok = n->argc == 5u && n->args[0] != NULL && n->args[0]->tag == EX_TAG_OP &&
           n->args[0]->op_sub == EX_OP_PLAIN && n->args[0]->argc == 0u && n->args[0]->name != NULL;
  for (j = 1u; j < 5u && ok; j++) ok = n->args[j] != NULL && n->args[j]->tag == EX_TAG_NAT;
  if (!ok) {
    ex_refuse(p, "field literal");
    return;
  }
  tag = n->args[0];
  for (j = 0u; j < 4u; j++) w[j] = n->args[1u + j]->num;
  if (ex_same(tag->name, "BN254")) {
    Fe fe;
    char ef_buf[67];
    if (!fr_from_u64x4(&fe, w)) {
      ex_refuse(p, "field literal");
      return;
    }
    fr_to_hex(ef_buf, &fe);
    if (infer) {
      if (!ex_ascribe_open(p, "F", "BN254")) return;
      ex_put(p->out, ef_buf);
      ex_putc(p->out, ')');
      return;
    }
    ex_put(p->out, ef_buf);
    return;
  }
  if (ex_same(tag->name, "Goldilocks")) {
    char ef_buf[19];
    if (w[0] >= FG_MODULUS || w[1] != 0u || w[2] != 0u || w[3] != 0u) {
      ex_refuse(p, "field literal");
      return;
    }
    fg_to_hex(ef_buf, w[0]);
    if (infer) {
      if (!ex_ascribe_open(p, "F", "Goldilocks")) return;
      ex_put(p->out, ef_buf);
      ex_putc(p->out, ')');
      return;
    }
    ex_put(p->out, ef_buf);
    return;
  }
  ex_refuse(p, "field literal");
}

static int ex_arg_infer(const ExNode *n, uint32_t idx, int infer) {
  if (n->op_sub != EX_OP_PLAIN || n->name == NULL) return 0;
  if (idx == 0u && (ex_same(n->name, "first") || ex_same(n->name, "second") ||
                    ex_same(n->name, "witness") || ex_same(n->name, "payload")))
    return 1;
  if (idx == 2u && (ex_same(n->name, "option") || ex_same(n->name, "either")))
    return 1;
  if ((idx == 1u || idx == 2u) && (ex_same(n->name, "boolIf") || ex_same(n->name, "flagIf")))
    return infer;
  if ((idx == 0u || idx == 1u) && (ex_same(n->name, "option") || ex_same(n->name, "either")))
    return infer;
  if (ex_same(n->name, "pair") || ex_same(n->name, "some") || ex_same(n->name, "inl") ||
      ex_same(n->name, "inr") || ex_same(n->name, "pack") || ex_same(n->name, "nonZero") ||
      ex_same(n->name, "nonZeroValue"))
    return infer;
  return 0;
}

static void ex_op_print(ExPrinter *p, const ExNode *n, int infer) {
  const char *word;
  uint32_t i;
  if (ex_is_f_val(n)) {
    ex_f_val(p, n, infer);
    return;
  }
  if (n->op_sub == EX_OP_PLAIN && ex_same(n->name, "system")) {
    ex_system(p, n);
    return;
  }
  if (n->op_sub == EX_OP_PLAIN && ex_same(n->name, "glue")) {
    if (n->argc != 3u) {
      ex_refuse(p, "bad glue arity");
      return;
    }
    ex_put(p->out, "glue ");
    ex_print(p, n->args[1], EX_LV_ATOM);
    ex_putc(p->out, ' ');
    ex_print(p, n->args[2], EX_LV_ATOM);
    return;
  }
  if (n->op_sub == EX_OP_PLAIN && ex_same(n->name, "unglue")) {
    if (n->argc != 4u) {
      ex_refuse(p, "bad unglue arity");
      return;
    }
    ex_put(p->out, "unglue ");
    ex_print(p, n->args[3], EX_LV_ATOM);
    return;
  }
  if (n->op_sub == EX_OP_PLAIN && ex_same(n->name, "mapGet")) {
    if (n->argc != 3u) {
      ex_refuse(p, "bad mapGet arity");
      return;
    }
    ex_put(p->out, "mapGet ");
    ex_print(p, n->args[1], EX_LV_ATOM);
    ex_putc(p->out, ' ');
    ex_print(p, n->args[2], EX_LV_ATOM);
    return;
  }
  if (n->op_sub == EX_OP_PLAIN && ex_same(n->name, "mapSet")) {
    if (n->argc != 4u) {
      ex_refuse(p, "bad mapSet arity");
      return;
    }
    ex_put(p->out, "mapSet ");
    ex_print(p, n->args[1], EX_LV_ATOM);
    ex_putc(p->out, ' ');
    ex_print(p, n->args[2], EX_LV_ATOM);
    ex_putc(p->out, ' ');
    ex_print(p, n->args[3], EX_LV_ATOM);
    return;
  }
  word = ex_op_word(p, n);
  if (word == NULL) return;
  if (n->op_sub == EX_OP_FOLD) {
    const FamilyInfo *fam = ex_family(p->m, n->name);
    uint32_t bn = fam != NULL && fam->block_count > 1u ? fam->block_count : 0u;
    if (n->argc < bn + 2u) {
      ex_refuse(p, "bad fold arity");
      return;
    }
    if (bn > 1u) {
      uint32_t total = n->argc - bn - 2u;
      ex_put(p->out, word);
      for (i = 0; i < bn; i++) {
        ex_putc(p->out, ' ');
        ex_print(p, n->args[total + i], EX_LV_ATOM);
      }
      for (i = 0; i < total; i++) {
        ex_putc(p->out, ' ');
        ex_print(p, n->args[i], EX_LV_ATOM);
      }
      ex_putc(p->out, ' ');
      ex_print(p, n->args[n->argc - 1u], EX_LV_ATOM);
      return;
    }
    if (p->in_type) {
      const char *v = ex_fresh(p);
      if (v == NULL) return;
      ex_put(p->out, "(fun (");
      ex_put(p->out, v);
      ex_put(p->out, " : ");
      ex_print(p, n->args[n->argc - 2u], EX_LV_TERM);
      ex_put(p->out, ") => ");
      ex_put(p->out, v);
      ex_put(p->out, ") (");
      ex_put(p->out, word);
      for (i = 0; i < n->argc; i++) {
        if (i == n->argc - 2u) continue;
        ex_putc(p->out, ' ');
        ex_print(p, n->args[i], EX_LV_ATOM);
      }
      ex_putc(p->out, ')');
      return;
    }
  }
  ex_put(p->out, word);
  for (i = 0; i < n->argc; i++) {
    /* OP_FOLD_FAMILY stores the result type at args[argc - 2], before the scrutinee. */
    if (n->op_sub == EX_OP_FOLD && i == n->argc - 2u) continue;
    ex_putc(p->out, ' ');
    ex_print_ctx(p, n->args[i], EX_LV_ATOM, ex_arg_infer(n, i, infer));
  }
}

static void ex_var(ExPrinter *p, const ExNode *n) {
  if (n->num >= (uint64_t)p->depth) {
    ex_refuse(p, "open variable");
    return;
  }
  ex_put(p->out, p->binders[p->depth - 1u - (uint32_t)n->num]);
}

static void ex_def_ref(ExPrinter *p, const ExNode *n) {
  const char *name = ex_name_of(p, n->hash);
  if (name == NULL) {
    ex_refuse(p, "unnamed definition reference");
    return;
  }
  ex_put(p->out, name);
}

static void ex_nat(ExPrinter *p, uint64_t v) {
  char buf[32];
  snprintf(buf, sizeof buf, "%llu", (unsigned long long)v);
  ex_put(p->out, buf);
}

static void ex_univ(ExPrinter *p, uint64_t v) {
  char buf[40];
  snprintf(buf, sizeof buf, "Type %llu", (unsigned long long)v);
  ex_put(p->out, buf);
}

static void ex_word(ExPrinter *p, const ExNode *n) {
  size_t i;
  if (n->sub == 0x01u) {
    ex_put(p->out, "0x");
    for (i = 0u; i < EX_HASH_BYTES; i++) {
      ex_putc(p->out, EX_HEX[n->hash[i] >> 4]);
      ex_putc(p->out, EX_HEX[n->hash[i] & 0x0fu]);
    }
    ex_putc(p->out, 'u');
    return;
  }
  if (n->sub == 0x02u) {
    for (i = 0u; i < 12u; i++) {
      if (n->hash[i] != 0u) {
        ex_refuse(p, "addr word high bytes");
        return;
      }
    }
    ex_put(p->out, "0x");
    for (i = 12u; i < EX_HASH_BYTES; i++) {
      ex_putc(p->out, EX_HEX[n->hash[i] >> 4]);
      ex_putc(p->out, EX_HEX[n->hash[i] & 0x0fu]);
    }
    return;
  }
  if (n->sub == 0x03u) {
    ex_put(p->out, "0x");
    for (i = 0u; i < EX_HASH_BYTES; i++) {
      ex_putc(p->out, EX_HEX[n->hash[i] >> 4]);
      ex_putc(p->out, EX_HEX[n->hash[i] & 0x0fu]);
    }
    return;
  }
  ex_refuse(p, "unknown word sort");
}

static int ex_is_var(const ExNode *n, uint64_t idx) {
  return n != NULL && n->tag == EX_TAG_VAR && n->num == idx;
}

static int ex_app_sugar(ExPrinter *p, const ExNode *n) {
  const ExNode *fn = n->a;
  if (fn != NULL && fn->tag == EX_TAG_LAM && fn->a == NULL && fn->b != NULL && fn->b->tag == EX_TAG_PLAM) {
    const ExNode *b = fn->b->b;
    if (b != NULL && b->tag == EX_TAG_PAPP && ex_is_var(b->a, 1u) && b->b != NULL && b->b->tag == EX_TAG_INEG && ex_is_var(b->b->a, 0u)) {
      ex_put(p->out, "sym ");
      ex_print(p, n->b, EX_LV_ATOM);
      return 1;
    }
    if (b != NULL && b->tag == EX_TAG_LAM && b->a == NULL && b->b != NULL && b->b->tag == EX_TAG_PAPP &&
        b->b->a != NULL && b->b->a->tag == EX_TAG_APP && ex_is_var(b->b->a->a, 2u) && ex_is_var(b->b->a->b, 0u) && ex_is_var(b->b->b, 1u)) {
      ex_put(p->out, "funExt ");
      ex_print(p, n->b, EX_LV_ATOM);
      return 1;
    }
  }
  if (fn != NULL && fn->tag == EX_TAG_APP && fn->a != NULL && fn->a->tag == EX_TAG_LAM && fn->a->a == NULL &&
      fn->a->b != NULL && fn->a->b->tag == EX_TAG_LAM && fn->a->b->a == NULL && fn->a->b->b != NULL && fn->a->b->b->tag == EX_TAG_PLAM) {
    const ExNode *b = fn->a->b->b->b;
    if (b != NULL && b->tag == EX_TAG_APP && ex_is_var(b->a, 2u) &&
        b->b != NULL && b->b->tag == EX_TAG_PAPP && ex_is_var(b->b->a, 1u) && ex_is_var(b->b->b, 0u)) {
      ex_put(p->out, "cong ");
      ex_print(p, fn->b, EX_LV_ATOM);
      ex_putc(p->out, ' ');
      ex_print(p, n->b, EX_LV_ATOM);
      return 1;
    }
  }
  return 0;
}

static void ex_shape(ExPrinter *p, const ExNode *n, int infer) {
  switch (n->tag) {
    case EX_TAG_NONE:
      ex_refuse(p, "absent node");
      return;
    case EX_TAG_VAR:
      ex_var(p, n);
      return;
    case EX_TAG_DEF:
      ex_def_ref(p, n);
      return;
    case EX_TAG_ITEM:
      ex_put(p->out, n->name);
      return;
    case EX_TAG_NAT:
      ex_nat(p, n->num);
      return;
    case EX_TAG_UNIV:
      ex_univ(p, n->num);
      return;
    case EX_TAG_WORD:
      ex_word(p, n);
      return;
    case EX_TAG_LAM:
      ex_lam(p, n, infer);
      return;
    case EX_TAG_PLAM:
      ex_plam(p, n, infer);
      return;
    case EX_TAG_PI:
      ex_pi(p, n);
      return;
    case EX_TAG_SIGMA:
      ex_sigma(p, n);
      return;
    case EX_TAG_APP:
      if (ex_app_sugar(p, n)) return;
      ex_head(p, n->a, n->a != NULL && n->a->tag == EX_TAG_OP && n->a->argc > 0u ? EX_LV_ATOM : EX_LV_APP);
      ex_putc(p->out, ' ');
      ex_print(p, n->b, EX_LV_ATOM);
      return;
    case EX_TAG_PAPP:
      ex_head(p, n->a, EX_LV_PAPP);
      ex_put(p->out, " @ ");
      ex_print(p, n->b, EX_LV_APP);
      return;
    case EX_TAG_PATHP:
      ex_pathp(p, n);
      return;
    case EX_TAG_OP:
      ex_op_print(p, n, infer);
      return;
    case EX_TAG_IZERO:
      ex_put(p->out, "i0");
      return;
    case EX_TAG_IONE:
      ex_put(p->out, "i1");
      return;
    case EX_TAG_INEG:
      ex_putc(p->out, '~');
      ex_print(p, n->a, EX_LV_ATOM);
      return;
    case EX_TAG_IMEET:
      ex_print(p, n->a, EX_LV_MEET);
      ex_put(p->out, " /\\ ");
      ex_print(p, n->b, EX_LV_PAPP);
      return;
    case EX_TAG_IJOIN:
      ex_print(p, n->a, EX_LV_JOIN);
      ex_put(p->out, " \\/ ");
      ex_print(p, n->b, EX_LV_MEET);
      return;
  }
  ex_refuse(p, "unknown node tag");
}

static void ex_print_ctx(ExPrinter *p, const ExNode *n, ExLevel need, int infer) {
  int paren;
  if (p->shape != NULL || p->out->oom) return;
  if (n == NULL) {
    ex_refuse(p, "missing node");
    return;
  }
  paren = ex_level(n) < need;
  if (paren) ex_putc(p->out, '(');
  ex_shape(p, n, infer);
  if (paren) ex_putc(p->out, ')');
}

/* --- SQLite loaders --- */

static int ex_count_names(sqlite3 *db, uint32_t *count) {
  sqlite3_stmt *st = NULL;
  int ok = sqlite3_prepare_v2(db, "SELECT count(*) FROM names WHERE namespace = ?1", -1, &st, NULL) == SQLITE_OK
      && sqlite3_bind_text(st, 1, STORE_NAMESPACE, -1, SQLITE_STATIC) == SQLITE_OK
      && sqlite3_step(st) == SQLITE_ROW;
  sqlite3_int64 n = ok ? sqlite3_column_int64(st, 0) : 0;
  sqlite3_finalize(st);
  if (!ok || n < 0 || (uint64_t)n > (uint64_t)UINT32_MAX) return 0;
  *count = (uint32_t)n;
  return 1;
}

static int ex_name_row(sqlite3_stmt *st, Arena *arena, ExName *out, int *oom) {
  const unsigned char *text = sqlite3_column_text(st, 0);
  int text_len = sqlite3_column_bytes(st, 0);
  const void *hash = sqlite3_column_blob(st, 1);
  int hash_len = sqlite3_column_bytes(st, 1);
  unsigned char *copy;
  char *dup;
  *oom = 0;
  if (text == NULL || text_len < 0 || hash == NULL || hash_len != (int)EX_HASH_BYTES) return 0;
  copy = arena_alloc(arena, EX_HASH_BYTES);
  dup = arena_strndup(arena, (const char *)text, (size_t)text_len);
  if (copy == NULL || dup == NULL) {
    *oom = 1;
    return 0;
  }
  memcpy(copy, hash, EX_HASH_BYTES);
  out->name = dup;
  out->hash = copy;
  return 1;
}

static int ex_load_names(sqlite3 *db, Arena *arena, ExName *names, uint32_t count, int *oom) {
  sqlite3_stmt *st = NULL;
  uint32_t i = 0;
  int ok = sqlite3_prepare_v2(db, "SELECT name, hash FROM names WHERE namespace = ?1 ORDER BY name", -1, &st, NULL) == SQLITE_OK
      && sqlite3_bind_text(st, 1, STORE_NAMESPACE, -1, SQLITE_STATIC) == SQLITE_OK;
  int rc = ok ? sqlite3_step(st) : SQLITE_ERROR;
  *oom = 0;
  while (ok && rc == SQLITE_ROW && i < count) {
    ok = ex_name_row(st, arena, &names[i], oom);
    i++;
    if (ok) rc = sqlite3_step(st);
  }
  sqlite3_finalize(st);
  return ok && rc == SQLITE_DONE && i == count;
}

static const ExNode *ex_tree_row(sqlite3 *db, Arena *arena, const unsigned char *hash, const char *kind, unsigned char type_hash[EX_HASH_BYTES], int *oom) {
  sqlite3_stmt *st = NULL;
  const ExNode *tree = NULL;
  int decoded = 0;
  int ok = sqlite3_prepare_v2(db, "SELECT tree, type_hash FROM defs WHERE hash = ?1 AND kind = ?2", -1, &st, NULL) == SQLITE_OK
      && sqlite3_bind_blob(st, 1, hash, (int)EX_HASH_BYTES, SQLITE_STATIC) == SQLITE_OK
      && sqlite3_bind_text(st, 2, kind, -1, SQLITE_STATIC) == SQLITE_OK
      && sqlite3_step(st) == SQLITE_ROW;
  const void *th = ok ? sqlite3_column_blob(st, 1) : NULL;
  int th_ok = th != NULL && sqlite3_column_bytes(st, 1) == (int)EX_HASH_BYTES;
  *oom = 0;
  if (ok) {
    tree = ex_decode(arena, sqlite3_column_blob(st, 0), sqlite3_column_bytes(st, 0), &decoded, oom);
  }
  ok = ok && decoded && (type_hash == NULL || th_ok);
  if (ok && type_hash != NULL) memcpy(type_hash, th, EX_HASH_BYTES);
  sqlite3_finalize(st);
  return ok ? tree : NULL;
}

/* Prints `def NAME : TYPE := BODY\n` for one loaded definition. */
static void ex_def_line(ExPrinter *p, const ExNode *term, const ExNode *type, const char *name) {
  p->root_term = term;
  p->root_type = type;
  p->binder_cap = ex_count(term) + ex_count(type) + 1u;
  p->binders = arena_alloc(p->arena, (size_t)p->binder_cap * sizeof *p->binders);
  if (p->binders == NULL) {
    p->out->oom = 1;
    return;
  }
  ex_put(p->out, "def ");
  ex_put(p->out, name);
  ex_put(p->out, " : ");
  p->depth = 0u;
  p->in_type = 1;
  ex_print(p, type, EX_LV_TERM);
  p->in_type = 0;
  ex_put(p->out, " := ");
  p->depth = 0u;
  ex_print(p, term, EX_LV_TERM);
  ex_putc(p->out, '\n');
}

/* --- Public API --- */

int export_def_text(sqlite3 *db, const Machine *m, Arena *arena, const char *name, char **text, const char **shape) {
  uint32_t name_count = 0;
  ExName *names = NULL;
  const unsigned char *target = NULL;
  unsigned char type_hash[EX_HASH_BYTES];
  const ExNode *term;
  const ExNode *type;
  ExBuf out;
  ExPrinter p;
  uint32_t i;
  int oom = 0;

  *text = NULL;
  *shape = NULL;
  if (db == NULL || m == NULL || arena == NULL || name == NULL) {
    *shape = "bad arguments";
    return 1;
  }
  if (!ex_count_names(db, &name_count)) {
    *shape = "bad names query";
    return 1;
  }
  if (name_count > 0u) {
    names = arena_alloc(arena, (size_t)name_count * sizeof *names);
    if (names == NULL) return 2;
    if (!ex_load_names(db, arena, names, name_count, &oom)) {
      if (oom) return 2;
      *shape = "bad names row";
      return 1;
    }
  }
  for (i = 0; i < name_count; i++) {
    if (ex_same(names[i].name, name)) {
      target = names[i].hash;
      break;
    }
  }
  if (target == NULL) {
    *shape = "unknown name";
    return 1;
  }
  term = ex_tree_row(db, arena, target, "term", type_hash, &oom);
  if (term == NULL) {
    if (oom) return 2;
    *shape = "bad term row";
    return 1;
  }
  type = ex_tree_row(db, arena, type_hash, "type", NULL, &oom);
  if (type == NULL) {
    if (oom) return 2;
    *shape = "bad type row";
    return 1;
  }

  memset(&out, 0, sizeof out);
  memset(&p, 0, sizeof p);
  p.m = m;
  p.arena = arena;
  p.names = names;
  p.name_count = name_count;
  p.out = &out;
  ex_def_line(&p, term, type, name);

  if (out.oom) {
    free(out.data);
    return 2;
  }
  if (p.shape != NULL) {
    free(out.data);
    *shape = p.shape;
    return 1;
  }
  *text = out.data;
  return 0;
}

/* --- Program export (S3 U6) --- */

typedef struct {
  const unsigned char *hash;
  const ExNode *term;
  const ExNode *type;
  int emitted;
} ExDef;

/* One D-5 fault line of the export verb on OUT. Gives RC. */
static int ex_fault(FILE *out, const unsigned char *hash, const char *name, const char *constraint, StoreFaultKind kind, int rc) {
  store_fault_line(out, "export", hash, name, constraint, kind);
  return rc;
}

/* The unique hashes of NAMES in name order. Gives the count. */
static uint32_t ex_collect(const ExName *names, uint32_t count, ExDef *defs) {
  uint32_t i;
  uint32_t j;
  uint32_t n = 0;
  for (i = 0; i < count; i++) {
    int seen = 0;
    for (j = 0; j < n && !seen; j++) seen = memcmp(defs[j].hash, names[i].hash, EX_HASH_BYTES) == 0;
    if (!seen) {
      defs[n].hash = names[i].hash;
      defs[n].term = NULL;
      defs[n].type = NULL;
      defs[n].emitted = 0;
      n++;
    }
  }
  return n;
}

/* 1 when HASH is one of the KEEP_COUNT hashes at KEEP (KEEP NULL: all). */
static int ex_kept(const unsigned char *keep, uint32_t keep_count, const unsigned char *hash) {
  uint32_t i;
  int hit = keep == NULL;
  for (i = 0; i < keep_count && !hit; i++) hit = memcmp(keep + (size_t)i * EX_HASH_BYTES, hash, EX_HASH_BYTES) == 0;
  return hit;
}

/* Drops the definitions whose hash is not kept. Gives the new count. */
static uint32_t ex_filter(ExDef *defs, uint32_t count, const unsigned char *keep, uint32_t keep_count) {
  uint32_t i;
  uint32_t n = 0;
  for (i = 0; i < count; i++) {
    defs[n] = defs[i];
    n += ex_kept(keep, keep_count, defs[i].hash) ? 1u : 0u;
  }
  return n;
}

static const char *ex_first_name(const ExName *names, uint32_t count, const unsigned char *hash) {
  uint32_t i;
  for (i = 0; i < count; i++) {
    if (memcmp(names[i].hash, hash, EX_HASH_BYTES) == 0) return names[i].name;
  }
  return "";
}

static int ex_load_def(sqlite3 *db, Arena *arena, ExDef *d, const char *name, FILE *out) {
  unsigned char type_hash[EX_HASH_BYTES];
  int oom = 0;
  d->term = ex_tree_row(db, arena, d->hash, "term", type_hash, &oom);
  if (d->term != NULL) d->type = ex_tree_row(db, arena, type_hash, "type", NULL, &oom);
  if (oom) return ex_fault(out, d->hash, name, "no memory", STORE_KIND_DB, 2);
  if (d->type == NULL) return ex_fault(out, d->hash, name, "bad defs row", STORE_KIND_DB, 1);
  return 0;
}

static const char *const EX_ACT_DEPS[] = {"Member", "Choice", "Group"};
static const char *const EX_OUTCOMESET_DEPS[] = {"Outcome"};
static const char *const EX_ORBIT_DEPS[] = {"Member", "Choice", "Group", "act"};
static const char *const EX_DAO_DEPS[] = {"Member", "Choice", "Group", "Outcome", "act", "outcomeSet"};

static int ex_is_dao_name(const char *s) {
  return ex_same(s, "Config") || ex_same(s, "Constitution") || ex_same(s, "Aggregation") ||
         ex_same(s, "Tally") || ex_same(s, "aggregate") || ex_same(s, "gov") || ex_same(s, "amend");
}

/* 1 when SLOT is not among the exported definitions, or is already emitted. */
static int ex_slot_ready(const ExName *names, uint32_t name_count, const ExDef *defs, uint32_t count, const char *slot) {
  uint32_t i;
  uint32_t k;
  for (i = 0; i < name_count; i++) {
    if (!ex_same(names[i].name, slot)) continue;
    for (k = 0; k < count; k++) {
      if (memcmp(defs[k].hash, names[i].hash, EX_HASH_BYTES) == 0) return defs[k].emitted;
    }
  }
  return 1;
}

static int ex_slots_ready(const ExName *names, uint32_t name_count, const ExDef *defs, uint32_t count, const char *const *slots, uint32_t n) {
  uint32_t i;
  for (i = 0; i < n; i++) {
    if (!ex_slot_ready(names, name_count, defs, count, slots[i])) return 0;
  }
  return 1;
}

static int ex_def_slots_ready(const ExName *names, uint32_t name_count, const ExDef *defs, uint32_t count, const unsigned char *hash) {
  uint32_t i;
  for (i = 0; i < name_count; i++) {
    if (memcmp(names[i].hash, hash, EX_HASH_BYTES) != 0) continue;
    if (ex_same(names[i].name, "act") && !ex_slots_ready(names, name_count, defs, count, EX_ACT_DEPS, 3u)) return 0;
    if (ex_same(names[i].name, "outcomeSet") && !ex_slots_ready(names, name_count, defs, count, EX_OUTCOMESET_DEPS, 1u)) return 0;
    if (ex_same(names[i].name, "menu") && !ex_slots_ready(names, name_count, defs, count, EX_DAO_DEPS, 6u)) return 0;
  }
  return 1;
}

/* 1 when each definition of DEFS that N refers to is emitted. A reference
   to a definition that is not in DEFS prints its stored name. */
static int ex_ready(const ExNode *n, const ExName *names, uint32_t name_count, const ExDef *defs, uint32_t count) {
  uint32_t i;
  int dep_ready = 1;
  if (n == NULL) return 1;
  for (i = 0; n->tag == EX_TAG_DEF && i < count && dep_ready; i++)
    dep_ready = defs[i].emitted || memcmp(defs[i].hash, n->hash, EX_HASH_BYTES) != 0;
  if (dep_ready && n->tag == EX_TAG_OP && ex_is_orbit_name(n->name))
    dep_ready = ex_slots_ready(names, name_count, defs, count, EX_ORBIT_DEPS, 4u);
  if (dep_ready && n->tag == EX_TAG_ITEM && ex_is_dao_name(n->name))
    dep_ready = ex_slots_ready(names, name_count, defs, count, EX_DAO_DEPS, 6u);
  dep_ready = dep_ready && ex_ready(n->a, names, name_count, defs, count) && ex_ready(n->b, names, name_count, defs, count);
  for (i = 0; i < n->argc && dep_ready; i++) dep_ready = ex_ready(n->args[i], names, name_count, defs, count);
  return dep_ready;
}

/* The first definition in name order that is not emitted and is ready
   (hash-dependency order with the name order as the tie-break). */
static uint32_t ex_next(const ExName *names, uint32_t name_count, const ExDef *defs, uint32_t count) {
  uint32_t j;
  for (j = 0; j < count; j++) {
    if (!defs[j].emitted && ex_def_slots_ready(names, name_count, defs, count, defs[j].hash) &&
        ex_ready(defs[j].term, names, name_count, defs, count) && ex_ready(defs[j].type, names, name_count, defs, count)) return j;
  }
  return count;
}

/* Prints the next ready definition one time for each of its names. */
static int ex_emit_next(ExPrinter *p, ExDef *defs, uint32_t count, FILE *out) {
  uint32_t j = ex_next(p->names, p->name_count, defs, count);
  uint32_t i;
  char constraint[192];
  if (j == count) return ex_fault(out, NULL, "", "dependency cycle", STORE_KIND_DB, 1);
  for (i = 0; i < p->name_count; i++) {
    const char *name = p->names[i].name;
    if (memcmp(p->names[i].hash, defs[j].hash, EX_HASH_BYTES) == 0) {
      ex_def_line(p, defs[j].term, defs[j].type, name);
      if (p->out->oom) return ex_fault(out, defs[j].hash, name, "no memory", STORE_KIND_DB, 2);
      if (p->shape != NULL) {
        snprintf(constraint, sizeof constraint, "no surface form: %s", p->shape);
        return ex_fault(out, defs[j].hash, name, constraint, STORE_KIND_DEFINITION, 1);
      }
    }
  }
  defs[j].emitted = 1;
  return 0;
}

/* Prints the named definitions of DB whose hash is kept (KEEP NULL: all)
   into TEXT. *COUNT gets the names, *DEF_COUNT the printed definitions.
   Each result that is not 0 prints one fault line on OUT. */
static int ex_run(sqlite3 *db, const Machine *m, Arena *arena, const unsigned char *keep, uint32_t keep_count, ExBuf *text, uint32_t *count, uint32_t *def_count, FILE *out) {
  ExName *names;
  ExDef *defs;
  ExPrinter p;
  uint32_t i;
  int oom = 0;
  int rc = 0;
  *count = 0;
  *def_count = 0;
  if (!ex_count_names(db, count)) return ex_fault(out, NULL, "", "names read", STORE_KIND_DB, 1);
  names = arena_alloc(arena, ((size_t)*count + 1u) * sizeof *names);
  defs = arena_alloc(arena, ((size_t)*count + 1u) * sizeof *defs);
  if (names == NULL || defs == NULL) return ex_fault(out, NULL, "", "no memory", STORE_KIND_DB, 2);
  if (!ex_load_names(db, arena, names, *count, &oom))
    return oom ? ex_fault(out, NULL, "", "no memory", STORE_KIND_DB, 2) : ex_fault(out, NULL, "", "names read", STORE_KIND_DB, 1);
  *def_count = ex_filter(defs, ex_collect(names, *count, defs), keep, keep_count);
  for (i = 0; i < *def_count && rc == 0; i++) rc = ex_load_def(db, arena, &defs[i], ex_first_name(names, *count, defs[i].hash), out);
  memset(&p, 0, sizeof p);
  p.m = m;
  p.arena = arena;
  p.names = names;
  p.name_count = *count;
  p.out = text;
  for (i = 0; i < *def_count && rc == 0; i++) rc = ex_emit_next(&p, defs, *def_count, out);
  return rc;
}

/* Writes TEXT to DIR/program.lang. The path is opened with no truncation
   first: when it is the database file, the write is refused and the file
   does not change. */
static int ex_write(sqlite3 *db, const char *dir, const ExBuf *text, uint32_t names, uint32_t defs, FILE *out) {
  char path[4096];
  struct stat source;
  struct stat dest;
  FILE *file;
  int fd;
  int ok;
  const char *db_path = sqlite3_db_filename(db, "main");
  int len = snprintf(path, sizeof path, "%s/program.lang", dir);
  if (len < 0 || len >= (int)sizeof path) return ex_fault(out, NULL, "", "output path too long", STORE_KIND_DB, 1);
  if (db_path == NULL || stat(db_path, &source) != 0) return ex_fault(out, NULL, "", "database path", STORE_KIND_DB, 1);
  fd = open(path, O_WRONLY | O_CREAT, 0666);
  if (fd < 0) return ex_fault(out, NULL, "", "cannot open output", STORE_KIND_DB, 1);
  if (fstat(fd, &dest) != 0) {
    close(fd);
    return ex_fault(out, NULL, "", "cannot open output", STORE_KIND_DB, 1);
  }
  if (source.st_dev == dest.st_dev && source.st_ino == dest.st_ino) {
    close(fd);
    return ex_fault(out, NULL, "", "output is the database", STORE_KIND_DB, 1);
  }
  file = fdopen(fd, "wb");
  if (file == NULL) {
    close(fd);
    return ex_fault(out, NULL, "", "write failure", STORE_KIND_DB, 2);
  }
  ok = ftruncate(fd, 0) == 0 && fwrite(text->data == NULL ? "" : text->data, 1, text->len, file) == text->len;
  ok = fclose(file) == 0 && ok;
  if (!ok) return ex_fault(out, NULL, "", "write failure", STORE_KIND_DB, 2);
  fprintf(out, "{\"names\":%u,\"defs\":%u}\n", (unsigned)names, (unsigned)defs);
  return 0;
}

int export_program(sqlite3 *db, const Machine *m, Arena *arena, const char *dir, FILE *out) {
  uint32_t count = 0;
  uint32_t def_count = 0;
  ExBuf text;
  int rc;
  memset(&text, 0, sizeof text);
  /* One read snapshot holds the name count, the names and the definitions. */
  if (sqlite3_exec(db, "BEGIN", NULL, NULL, NULL) != SQLITE_OK)
    return ex_fault(out, NULL, "", "begin read", STORE_KIND_DB, 1);
  rc = ex_run(db, m, arena, NULL, 0, &text, &count, &def_count, out);
  if (sqlite3_exec(db, "ROLLBACK", NULL, NULL, NULL) != SQLITE_OK && rc == 0)
    rc = ex_fault(out, NULL, "", "end read", STORE_KIND_DB, 1);
  if (rc == 0) rc = ex_write(db, dir, &text, count, def_count, out);
  free(text.data);
  return rc;
}

int export_text(sqlite3 *db, const Machine *m, Arena *arena, const unsigned char *keep, uint32_t keep_count, char **text, size_t *len, FILE *out) {
  uint32_t count = 0;
  uint32_t def_count = 0;
  ExBuf buf;
  int rc;
  memset(&buf, 0, sizeof buf);
  rc = ex_run(db, m, arena, keep, keep_count, &buf, &count, &def_count, out);
  *text = rc == 0 ? buf.data : NULL;
  *len = rc == 0 ? buf.len : 0u;
  if (rc != 0) free(buf.data);
  return rc;
}

int export_type_text(sqlite3 *db, const Machine *m, Arena *arena, const unsigned char type_hash[32], const char **text, const char **shape) {
  uint32_t count = 0;
  ExName *names = NULL;
  const ExNode *type = NULL;
  ExBuf buf;
  ExPrinter p;
  char *copy;
  int oom = 0;
  int type_oom = 0;
  int names_ok = 0;
  int in_tx = sqlite3_get_autocommit(db) != 0;
  *text = NULL;
  *shape = NULL;
  if (in_tx && sqlite3_exec(db, "BEGIN", NULL, NULL, NULL) != SQLITE_OK) {
    *shape = "begin read";
    return 1;
  }
  if (ex_count_names(db, &count)) {
    names = arena_alloc(arena, ((size_t)count + 1u) * sizeof *names);
    oom = names == NULL;
    names_ok = names != NULL && ex_load_names(db, arena, names, count, &oom);
  }
  if (names_ok) type = ex_tree_row(db, arena, type_hash, "type", NULL, &type_oom);
  if (in_tx) sqlite3_exec(db, "ROLLBACK", NULL, NULL, NULL);
  if (oom || type_oom) return 2;
  if (!names_ok) {
    *shape = "names read";
    return 1;
  }
  if (type == NULL) {
    *shape = "bad type row";
    return 1;
  }
  memset(&buf, 0, sizeof buf);
  memset(&p, 0, sizeof p);
  p.m = m;
  p.arena = arena;
  p.names = names;
  p.name_count = count;
  p.out = &buf;
  p.root_type = type;
  p.in_type = 1;
  p.binder_cap = ex_count(type) + 1u;
  p.binders = arena_alloc(arena, (size_t)p.binder_cap * sizeof *p.binders);
  if (p.binders == NULL) return 2;
  ex_print(&p, type, EX_LV_TERM);
  if (buf.oom) {
    free(buf.data);
    return 2;
  }
  if (p.shape != NULL) {
    free(buf.data);
    *shape = p.shape;
    return 1;
  }
  copy = arena_strndup(arena, buf.data != NULL ? buf.data : "", buf.len);
  free(buf.data);
  if (copy == NULL) return 2;
  *text = copy;
  return 0;
}
