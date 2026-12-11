/* The canonical bytes of a checked core tree (S3 U3; ported from notary-lang 215253e,
 * the word node and the ELIM sub-tag are new). See tree.h. Tag values are fixed here,
 * not CoreKind or Op ordinals, so that a new enum member does not change a hash. */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "db/tree.h"
#include "front/u256.h"

typedef enum {
  TREE_TAG_NONE = 0x00,
  TREE_TAG_VAR = 0x01,
  TREE_TAG_DEF = 0x02,
  TREE_TAG_ITEM = 0x03,
  TREE_TAG_NAT = 0x04,
  TREE_TAG_UNIV = 0x05,
  TREE_TAG_LAM = 0x06,
  TREE_TAG_PI = 0x07,
  TREE_TAG_SIGMA = 0x08,
  TREE_TAG_APP = 0x09,
  TREE_TAG_OP = 0x0a,
  TREE_TAG_PLAM = 0x0b,
  TREE_TAG_PAPP = 0x0c,
  TREE_TAG_PATHP = 0x0d,
  TREE_TAG_IZERO = 0x0e,
  TREE_TAG_IONE = 0x0f,
  TREE_TAG_INEG = 0x10,
  TREE_TAG_IMEET = 0x11,
  TREE_TAG_IJOIN = 0x12,
  TREE_TAG_WORD = 0x13
} TreeTag;

/* The sub-tag of an OP node: how the op names its item. */
typedef enum {
  TREE_OP_FAMILY = 0x01,  /* the family name */
  TREE_OP_CTOR = 0x02,    /* the constructor name */
  TREE_OP_PROJ = 0x03,    /* the constructor name + LEB128 field number */
  TREE_OP_FOLD = 0x04,    /* the family name */
  TREE_OP_CARRIER = 0x05, /* the op name + the carrier byte */
  TREE_OP_PLAIN = 0x06,   /* the op name */
  TREE_OP_ELIM = 0x07     /* the op name + 0, or 1 and the family name */
} TreeOpKind;

void tree_buf_init(TreeBuf *buf) {
  buf->bytes = NULL;
  buf->len = 0;
  buf->cap = 0;
  buf->failed = 0;
}

void tree_buf_free(TreeBuf *buf) {
  free(buf->bytes);
  tree_buf_init(buf);
}

/* Gives 1 when BUF has room for N more bytes. */
static int tree_grow(TreeBuf *buf, size_t n) {
  size_t cap = buf->cap == 0 ? 256u : buf->cap;
  unsigned char *grown;
  while (cap - buf->len < n) {
    if (cap > SIZE_MAX / 2u) return 0;
    cap *= 2u;
  }
  grown = realloc(buf->bytes, cap);
  if (grown == NULL) return 0;
  buf->bytes = grown;
  buf->cap = cap;
  return 1;
}

static void tree_put(TreeBuf *buf, const void *src, size_t n) {
  if (buf->failed || n == 0) return;
  if (n > buf->cap - buf->len && !tree_grow(buf, n)) {
    buf->failed = 1;
    return;
  }
  memcpy(buf->bytes + buf->len, src, n);
  buf->len += n;
}

static void tree_byte(TreeBuf *buf, unsigned value) {
  unsigned char b = (unsigned char)value;
  tree_put(buf, &b, 1);
}

static void tree_leb(TreeBuf *buf, uint64_t value) {
  unsigned char b[10];
  size_t n = 0;
  do {
    b[n] = (unsigned char)(value & 0x7fu);
    value >>= 7;
    if (value != 0) b[n] |= 0x80u;
    n++;
  } while (value != 0);
  tree_put(buf, b, n);
}

static void tree_be64(TreeBuf *buf, uint64_t value) {
  unsigned char b[8];
  unsigned i;
  for (i = 0; i < 8u; i++)
    b[i] = (unsigned char)(value >> (56u - 8u * i));
  tree_put(buf, b, 8);
}

/* A name: LEB128 byte count, then the bytes. op_name gives "?" for an
   index outside its table; that fails the buffer. */
static void tree_text(TreeBuf *buf, const char *text) {
  size_t n;
  if (text == NULL || strcmp(text, "?") == 0) {
    buf->failed = 1;
    return;
  }
  n = strlen(text);
  tree_leb(buf, n);
  tree_put(buf, text, n);
}

static void tree_global(TreeBuf *buf, const TreeRefs *refs, uint32_t index) {
  const DefInfo *def;
  if (index >= refs->m->def_count) {
    buf->failed = 1;
    return;
  }
  def = &refs->m->defs[index];
  if (def->origin != ORIGIN_PROGRAM) {
    tree_byte(buf, TREE_TAG_ITEM);
    tree_text(buf, def->name);
    return;
  }
  if (refs->known == NULL || !refs->known[index]) {
    buf->failed = 1;
    return;
  }
  tree_byte(buf, TREE_TAG_DEF);
  tree_put(buf, refs->hashes + (size_t)index * TREE_HASH_BYTES, TREE_HASH_BYTES);
  if (refs->used != NULL) refs->used[index] = 1;
}

static TreeOpKind tree_op_kind(Op op) {
  switch (op) {
    case OP_FAMILY: return TREE_OP_FAMILY;
    case OP_CTOR: return TREE_OP_CTOR;
    case OP_PROJ: return TREE_OP_PROJ;
    case OP_FOLD_FAMILY: return TREE_OP_FOLD;
    case OP_ELIM: return TREE_OP_ELIM;
    case OP_PURE:
    case OP_MAP:
    case OP_BIND:
    case OP_FILTER: return TREE_OP_CARRIER;
    case OP_NAT:
    case OP_FLAG:
    case OP_U256:
    case OP_ADDR:
    case OP_BYTES32:
    case OP_UNIT:
    case OP_PROD:
    case OP_SUM:
    case OP_OPTION:
    case OP_LIST:
    case OP_UNIT_VAL:
    case OP_FLAG_YES:
    case OP_FLAG_NO:
    case OP_PAIR:
    case OP_INL:
    case OP_INR:
    case OP_NONE:
    case OP_SOME:
    case OP_NIL:
    case OP_CONS:
    case OP_PACK:
    case OP_FIRST:
    case OP_SECOND:
    case OP_EITHER:
    case OP_OPTION_ELIM:
    case OP_FOLD_NAT:
    case OP_FOLD_LIST:
    case OP_UNFOLD:
    case OP_WITNESS:
    case OP_PAYLOAD:
    case OP_NAT_ADD:
    case OP_NAT_SUB:
    case OP_NAT_EQ:
    case OP_NAT_LE:
    case OP_FLAG_IF:
    case OP_U256_ADD:
    case OP_U256_SUB:
    case OP_U256_MUL:
    case OP_U256_DIV:
    case OP_U256_LE:
    case OP_U256_EQ:
    case OP_U256_MIN:
    case OP_TO_U256:
    case OP_ADDR_EQ:
    case OP_BYTES32_EQ:
    case OP_NAT_DIV:
    case OP_NAT_MOD:
    case OP_FM_LEN:
    case OP_KMAP:
    case OP_KMAP_OF:
    case OP_KMAP_GET:
    case OP_KMAP_SET:
    case OP_INTERVAL:
    case OP_TRANSP:
    case OP_SYSTEM:
    case OP_HCOMP:
    case OP_FIN:
    case OP_FIN_ADD:
    case OP_FIN_NEG:
    case OP_FIN_CASE:
    case OP_GLUE:
    case OP_GLUE_ELEM:
    case OP_UNGLUE:
    case OP_NONZERO:
    case OP_NONZERO_OF:
    case OP_NONZERO_VALUE:
    case OP_ADD_FITS:
    case OP_MUL_FITS:
    case OP_FITS:
    case OP_ADD_FITS_OF:
    case OP_MUL_FITS_OF:
    case OP_NAT_MUL:
    case OP_U256_ADD_FITS:
    case OP_U256_MUL_FITS:
    case OP_U256_ADD_FITS_OF:
    case OP_U256_MUL_FITS_OF:
    case OP_TIME_OP:
    case OP_U256_LAW:
    case OP_BOOL:
    case OP_TRUE:
    case OP_FALSE:
    case OP_BOOL_IF:
    case OP_BOOL_NOT:
    case OP_BOOL_AND:
    case OP_BOOL_OR:
    case OP_BOOL_XOR:
    case OP_BOOL_EQ:
    case OP_U32:
    case OP_U32_ADD:
    case OP_U32_MUL:
    case OP_U32_EQ:
    case OP_U32_TO_U64:
    case OP_U32_ADD_FITS:
    case OP_U32_MUL_FITS:
    case OP_U32_ADD_FITS_OF:
    case OP_U32_MUL_FITS_OF:
    case OP_U64:
    case OP_U64_ADD:
    case OP_U64_EQ:
    case OP_U64_ADD_FITS:
    case OP_U64_ADD_FITS_OF:
    case OP_FIELD_ID:
    case OP_FIELD_BN254:
    case OP_FIELD_GOLDILOCKS:
    case OP_F:
    case OP_F_VAL:
    case OP_F_ZERO:
    case OP_F_ONE:
    case OP_F_ADD:
    case OP_F_SUB:
    case OP_F_MUL:
    case OP_F_NEG:
    case OP_F_INV:
    case OP_F_EQ:
    case OP_F_FROM_U64:
    case OP_STMT:
    case OP_STMT_VAL:
    case OP_STMT_PUB:
    case OP_ZK_WITNESS:
    case OP_WITNESS_VAL:
    case OP_WITNESS_GET:
    case OP_PROOF:
    case OP_ZK_PROVE:
      return TREE_OP_PLAIN;
  }
  return TREE_OP_PLAIN;
}

/* The carrier byte of pure, map, bind and filter (Core.inst). */
static void tree_carrier(TreeBuf *buf, uint32_t inst) {
  if (inst > (uint32_t)CARRIER_SUM) {
    buf->failed = 1;
    return;
  }
  switch ((Carrier)inst) {
    case CARRIER_OPTION: tree_byte(buf, 0x01); return;
    case CARRIER_LIST: tree_byte(buf, 0x02); return;
    case CARRIER_SUM: tree_byte(buf, 0x03); return;
  }
  buf->failed = 1;
}

static void tree_args(TreeBuf *buf, const TreeRefs *refs, const Core *const *args, uint32_t argc) {
  uint32_t i;
  tree_leb(buf, argc);
  if (argc != 0 && args == NULL) {
    buf->failed = 1;
    return;
  }
  for (i = 0; i < argc; i++)
    tree_encode(buf, refs, args[i]);
}

static void tree_op(TreeBuf *buf, const TreeRefs *refs, const Core *c) {
  TreeOpKind kind = tree_op_kind(c->op);
  tree_byte(buf, TREE_TAG_OP);
  tree_byte(buf, (unsigned)kind);
  switch (kind) {
    case TREE_OP_FAMILY:
    case TREE_OP_CTOR:
      tree_text(buf, op_name(refs->m, c->op, c->inst, 0));
      break;
    case TREE_OP_PROJ:
      tree_text(buf, op_name(refs->m, OP_CTOR, c->inst, 0));
      tree_leb(buf, c->field);
      break;
    case TREE_OP_FOLD:
      tree_text(buf, op_name(refs->m, OP_FAMILY, c->inst, 0));
      break;
    case TREE_OP_CARRIER:
      tree_text(buf, op_name(refs->m, c->op, 0, 0));
      tree_carrier(buf, c->inst);
      break;
    case TREE_OP_PLAIN:
      /* OP_FOLD_NAT and OP_FOLD_LIST share "fold" in OP_NAMES; use distinct names. */
      if (c->op == OP_FOLD_NAT) tree_text(buf, "foldNat");
      else if (c->op == OP_FOLD_LIST) tree_text(buf, "foldList");
      else if (c->op == OP_TIME_OP || c->op == OP_U256_LAW) tree_text(buf, op_name(refs->m, c->op, c->inst, 0));
      else tree_text(buf, op_name(refs->m, c->op, 0, 0));
      break;
    case TREE_OP_ELIM:
      tree_text(buf, op_name(refs->m, c->op, 0, 0));
      if (c->field == 0u) {
        tree_byte(buf, 0x00);
      } else {
        tree_byte(buf, 0x01);
        tree_text(buf, op_name(refs->m, OP_FAMILY, c->field - 1u, 0));
      }
      break;
  }
  tree_args(buf, refs, c->args, c->argc);
}

/* TAG, then the children a and b (an absent child gives the absent tag). */
static void tree_pair(TreeBuf *buf, const TreeRefs *refs, unsigned tag, const Core *c) {
  tree_byte(buf, tag);
  tree_encode(buf, refs, c->a);
  tree_encode(buf, refs, c->b);
}

/* Sort byte (0x01 U256, 0x02 Addr, 0x03 Bytes32), then 32 bytes big-endian (limb[3] first). */
static void tree_word(TreeBuf *buf, const Core *c) {
  if (c->word == NULL) {
    buf->failed = 1;
    return;
  }
  if (c->nat == (uint64_t)WORD_U256) {
    tree_byte(buf, 0x01);
  } else if (c->nat == (uint64_t)WORD_ADDR) {
    tree_byte(buf, 0x02);
  } else if (c->nat == (uint64_t)WORD_BYTES32) {
    tree_byte(buf, 0x03);
  } else {
    buf->failed = 1;
    return;
  }
  tree_be64(buf, c->word->limb[3]);
  tree_be64(buf, c->word->limb[2]);
  tree_be64(buf, c->word->limb[1]);
  tree_be64(buf, c->word->limb[0]);
}

void tree_encode(TreeBuf *buf, const TreeRefs *refs, const Core *c) {
  if (buf->failed) return;
  if (c == NULL) {
    tree_byte(buf, TREE_TAG_NONE);
    return;
  }
  switch (c->kind) {
    case CORE_VAR:
      tree_byte(buf, TREE_TAG_VAR);
      tree_leb(buf, c->index);
      return;
    case CORE_GLOBAL: tree_global(buf, refs, c->index); return;
    case CORE_NAT:
      tree_byte(buf, TREE_TAG_NAT);
      tree_be64(buf, c->nat);
      return;
    case CORE_WORD:
      tree_byte(buf, TREE_TAG_WORD);
      tree_word(buf, c);
      return;
    case CORE_UNIV:
      tree_byte(buf, TREE_TAG_UNIV);
      tree_be64(buf, c->nat);
      return;
    case CORE_LAM: tree_pair(buf, refs, TREE_TAG_LAM, c); return;
    case CORE_PI: tree_pair(buf, refs, TREE_TAG_PI, c); return;
    case CORE_SIGMA: tree_pair(buf, refs, TREE_TAG_SIGMA, c); return;
    case CORE_APP: tree_pair(buf, refs, TREE_TAG_APP, c); return;
    case CORE_OP: tree_op(buf, refs, c); return;
    case CORE_PLAM: tree_pair(buf, refs, TREE_TAG_PLAM, c); return;
    case CORE_PAPP:
      tree_pair(buf, refs, TREE_TAG_PAPP, c);
      tree_args(buf, refs, c->args, c->argc);
      return;
    case CORE_PATHP:
      tree_pair(buf, refs, TREE_TAG_PATHP, c);
      tree_args(buf, refs, c->args, c->argc);
      return;
    case CORE_IZERO: tree_byte(buf, TREE_TAG_IZERO); return;
    case CORE_IONE: tree_byte(buf, TREE_TAG_IONE); return;
    case CORE_INEG:
      tree_byte(buf, TREE_TAG_INEG);
      tree_encode(buf, refs, c->a);
      return;
    case CORE_IMEET: tree_pair(buf, refs, TREE_TAG_IMEET, c); return;
    case CORE_IJOIN: tree_pair(buf, refs, TREE_TAG_IJOIN, c); return;
  }
  buf->failed = 1;
}

#define TREE_MAX_DEPTH 4096u

typedef struct {
  const unsigned char *bytes;
  size_t len;
  size_t pos;
  size_t flushed;
  unsigned depth;
  TreeBuf *out;
  const unsigned char *olds;
  const unsigned char *news;
  size_t pairs;
  size_t hits;
} TreeMap;

static int tm_byte(TreeMap *tm, unsigned char *out) {
  if (tm->pos >= tm->len) return 0;
  *out = tm->bytes[tm->pos++];
  return 1;
}

static int tm_skip(TreeMap *tm, size_t n) {
  if (n > tm->len - tm->pos) return 0;
  tm->pos += n;
  return 1;
}

static int tm_leb(TreeMap *tm, uint64_t *out) {
  uint64_t v = 0;
  unsigned shift = 0;
  unsigned char b = 0;
  while (tm_byte(tm, &b)) {
    if (shift == 63u && b > 1u) return 0;
    v |= (uint64_t)(b & 0x7fu) << shift;
    if ((b & 0x80u) == 0u) {
      *out = v;
      return 1;
    }
    if (shift >= 63u) return 0;
    shift += 7u;
  }
  return 0;
}

static int tm_text(TreeMap *tm) {
  uint64_t n = 0;
  if (!tm_leb(tm, &n)) return 0;
  if (n > (uint64_t)(tm->len - tm->pos)) return 0;
  if (n > 0u && memchr(tm->bytes + tm->pos, 0, (size_t)n) != NULL) return 0;
  tm->pos += (size_t)n;
  return 1;
}

static int tm_node(TreeMap *tm, int allow_none);

static int tm_args(TreeMap *tm) {
  uint64_t count = 0;
  uint32_t i;
  if (!tm_leb(tm, &count)) return 0;
  if (count > (uint64_t)(tm->len - tm->pos) || count > (uint64_t)UINT32_MAX) return 0;
  for (i = 0; i < (uint32_t)count; i++) {
    if (!tm_node(tm, 0)) return 0;
  }
  return 1;
}

static int tm_op(TreeMap *tm) {
  unsigned char sb = 0;
  unsigned char byte = 0;
  uint64_t num = 0;
  TreeOpKind kind;
  if (!tm_byte(tm, &sb)) return 0;
  if (sb < (unsigned char)TREE_OP_FAMILY || sb > (unsigned char)TREE_OP_ELIM) return 0;
  kind = (TreeOpKind)sb;
  switch (kind) {
    case TREE_OP_FAMILY:
    case TREE_OP_CTOR:
    case TREE_OP_FOLD:
    case TREE_OP_PLAIN:
      if (!tm_text(tm)) return 0;
      return tm_args(tm);
    case TREE_OP_PROJ:
      if (!tm_text(tm) || !tm_leb(tm, &num)) return 0;
      return tm_args(tm);
    case TREE_OP_CARRIER:
      if (!tm_text(tm) || !tm_byte(tm, &byte)) return 0;
      if (byte < 0x01u || byte > 0x03u) return 0;
      return tm_args(tm);
    case TREE_OP_ELIM:
      if (!tm_text(tm) || !tm_byte(tm, &byte)) return 0;
      if (byte == 0x01u) {
        if (!tm_text(tm)) return 0;
      } else if (byte != 0x00u) {
        return 0;
      }
      return tm_args(tm);
  }
  return 0;
}

static int tm_def(TreeMap *tm) {
  size_t ref_pos;
  size_t k;
  if (TREE_HASH_BYTES > tm->len - tm->pos) return 0;
  ref_pos = tm->pos;
  tm->pos += TREE_HASH_BYTES;
  for (k = 0; k < tm->pairs; k++) {
    if (memcmp(tm->bytes + ref_pos, tm->olds + k * TREE_HASH_BYTES, TREE_HASH_BYTES) == 0) {
      tm->hits++;
      if (tm->out != NULL) {
        tree_put(tm->out, tm->bytes + tm->flushed, ref_pos - tm->flushed);
        tree_put(tm->out, tm->news + k * TREE_HASH_BYTES, TREE_HASH_BYTES);
        tm->flushed = ref_pos + TREE_HASH_BYTES;
        if (tm->out->failed) return 0;
      }
      break;
    }
  }
  return 1;
}

static int tm_node(TreeMap *tm, int allow_none) {
  unsigned char b = 0;
  unsigned char sub = 0;
  uint64_t num = 0;
  TreeTag tag;
  int ok = 0;
  if (tm->depth >= TREE_MAX_DEPTH) return 0;
  if (!tm_byte(tm, &b)) return 0;
  if (b > (unsigned char)TREE_TAG_WORD) return 0;
  tag = (TreeTag)b;
  if (tag == TREE_TAG_NONE) return allow_none ? 1 : 0;
  tm->depth++;
  switch (tag) {
    case TREE_TAG_NONE:
      ok = 0;
      break;
    case TREE_TAG_VAR:
      ok = tm_leb(tm, &num);
      break;
    case TREE_TAG_DEF:
      ok = tm_def(tm);
      break;
    case TREE_TAG_ITEM:
      ok = tm_text(tm);
      break;
    case TREE_TAG_NAT:
    case TREE_TAG_UNIV:
      ok = tm_skip(tm, 8u);
      break;
    case TREE_TAG_WORD:
      ok = tm_byte(tm, &sub) && (sub == 0x01u || sub == 0x02u || sub == 0x03u) && tm_skip(tm, TREE_HASH_BYTES);
      break;
    case TREE_TAG_LAM:
      ok = tm_node(tm, 1) && tm_node(tm, 0);
      break;
    case TREE_TAG_PLAM:
      ok = tm->depth < TREE_MAX_DEPTH && tm_byte(tm, &sub) && sub == (unsigned char)TREE_TAG_NONE && tm_node(tm, 0);
      break;
    case TREE_TAG_PI:
    case TREE_TAG_SIGMA:
    case TREE_TAG_APP:
    case TREE_TAG_IMEET:
    case TREE_TAG_IJOIN:
      ok = tm_node(tm, 0) && tm_node(tm, 0);
      break;
    case TREE_TAG_INEG:
      ok = tm_node(tm, 0);
      break;
    case TREE_TAG_PAPP:
      ok = tm_node(tm, 0) && tm_node(tm, 0) && tm_args(tm);
      break;
    case TREE_TAG_PATHP:
      ok = tm_node(tm, 1) && tm_node(tm, 0) && tm_args(tm);
      break;
    case TREE_TAG_OP:
      ok = tm_op(tm);
      break;
    case TREE_TAG_IZERO:
    case TREE_TAG_IONE:
      ok = 1;
      break;
  }
  tm->depth--;
  return ok;
}

int tree_map_refs(TreeBuf *out, const unsigned char *bytes, size_t len,
                  const unsigned char *olds, const unsigned char *news,
                  size_t pairs, size_t *hits) {
  TreeMap tm;
  size_t start_len = out != NULL ? out->len : 0u;
  if (hits != NULL) *hits = 0u;
  if (out != NULL && out->failed) return 0;
  if (bytes == NULL || len == 0u) goto fail;
  if (pairs != 0u && (olds == NULL || (out != NULL && news == NULL))) goto fail;
  memset(&tm, 0, sizeof tm);
  tm.bytes = bytes;
  tm.len = len;
  tm.out = out;
  tm.olds = olds;
  tm.news = news;
  tm.pairs = pairs;
  if (!tm_node(&tm, 0) || tm.pos != tm.len) goto fail;
  if (out != NULL) {
    tree_put(out, bytes + tm.flushed, len - tm.flushed);
    if (out->failed) goto fail;
  }
  if (hits != NULL) *hits = tm.hits;
  return 1;
fail:
  if (out != NULL) {
    out->len = start_len;
    out->failed = 1;
  }
  if (hits != NULL) *hits = 0u;
  return 0;
}
