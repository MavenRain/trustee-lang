/* The throw and escape scan of an ES module of the writer (src/esm.c), S5 U5.
 * Port of notary-lang test/esmtool.c (d49a6ef). Precedent: test/notraptool.c.
 * Usage: esmtool FILE.mjs.
 *
 * Exit 0 and print nothing when FILE.mjs passes. At the first failure, print
 * one line `esmtool: FILE: REASON` on stderr and exit 1. A usage error, a
 * file that the tool cannot open or read, or a failed allocation gives exit 2.
 * The source buffer and the token table are on the heap (no mutable static
 * data). The token table grows by doubling up to TOK_MAX.
 *
 * Refuses:
 * - `throw`;
 * - unguarded `JSON.parse` (outside a `try { ... } catch` block);
 * - bare numeric literal (without `n` suffix), except the width `64` or `256`
 *   in `BigInt.asUintN(64, ...)` and `BigInt.asUintN(256, ...)` (64-bit
 *   Keccak lanes and 256-bit words) and positive integer array length in
 *   `new BigUint64Array(W)`;
 * - `/` or `%` outside the `d === 0n ? 0n : x / d` (or `%`) guard form, and
 *   any `/=` or `%=`;
 * - `eval`;
 * - `Function` (including `Function(` and `new Function(`);
 * - `new Error` (and built-in `*Error` constructors);
 * - dynamic `import(`. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
  FILE_MAX = 32 << 20, /* 32 MiB max ES module source */
  TOK_START = 4096,    /* first size of the token table */
  TOK_MAX = 1 << 23,   /* max tokens per source (8,388,608) */
  TPL_MAX = 64         /* max nested template literal interpolations */
};

typedef enum {
  TOK_EOF,
  TOK_IDENT,
  TOK_NUM,
  TOK_STR,
  TOK_LPAREN,
  TOK_RPAREN,
  TOK_LBRACK,
  TOK_RBRACK,
  TOK_LBRACE,
  TOK_RBRACE,
  TOK_SEMI,
  TOK_COMMA,
  TOK_DOT,
  TOK_QMARK,
  TOK_COLON,
  TOK_ARROW,
  TOK_PLUS,
  TOK_MINUS,
  TOK_STAR,
  TOK_STARSTAR,
  TOK_DIV,
  TOK_MOD,
  TOK_AMP,
  TOK_PIPE,
  TOK_CARET,
  TOK_TILDE,
  TOK_BANG,
  TOK_PLUSPLUS,
  TOK_MINUSMINUS,
  TOK_ASSIGN,
  TOK_COMP_ASSIGN,
  TOK_DIV_EQ,
  TOK_MOD_EQ,
  TOK_EQEQ,
  TOK_EQEQEQ,
  TOK_NEQ,
  TOK_NEQEQ,
  TOK_LT,
  TOK_GT,
  TOK_LE,
  TOK_GE,
  TOK_ANDAND,
  TOK_OROR,
  TOK_QQ,
  TOK_SHL,
  TOK_SHR,
  TOK_USHR
} TokKind;

typedef struct {
  TokKind kind;
  size_t pos;
  size_t len;
} Tok;

typedef struct {
  const char *src;
  size_t end;
  size_t pos;
  size_t count;
  size_t tpl_braces[TPL_MAX];
  size_t tpl_top;
  Tok *toks;
  size_t cap;
  int oom;
  const char *why;
} Lexer;

static int fail(Lexer *lx, const char *why) {
  lx->why = why;
  return 0;
}

/* Make room for one more token: double the table up to TOK_MAX. */
static int grow(Lexer *lx) {
  size_t cap = lx->cap == 0 ? (size_t)TOK_START : lx->cap * 2u;
  Tok *grown;
  if (lx->cap >= (size_t)TOK_MAX) return fail(lx, "token limit reached");
  if (cap > (size_t)TOK_MAX) cap = (size_t)TOK_MAX;
  grown = realloc(lx->toks, cap * sizeof *grown);
  if (grown == NULL) {
    lx->oom = 1;
    return fail(lx, "cannot allocate memory");
  }
  lx->toks = grown;
  lx->cap = cap;
  return 1;
}

static int push(Lexer *lx, TokKind kind, size_t pos, size_t len) {
  if (lx->count >= lx->cap && !grow(lx)) return 0;
  lx->toks[lx->count].kind = kind;
  lx->toks[lx->count].pos = pos;
  lx->toks[lx->count].len = len;
  lx->count++;
  return 1;
}

static int is_space(unsigned char c) {
  return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' || c == '\f';
}

static int is_digit(unsigned char c) {
  return c >= '0' && c <= '9';
}

static int is_hex(unsigned char c) {
  return is_digit(c) || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
}

static int is_ident_start(unsigned char c) {
  return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' || c == '$';
}

static int is_ident_cont(unsigned char c) {
  return is_ident_start(c) || is_digit(c);
}

static int tok_eq(const char *src, Tok t, const char *s) {
  size_t slen = strlen(s);
  return t.len == slen && memcmp(src + t.pos, s, slen) == 0;
}

static int tok_same(const char *src, Tok a, Tok b) {
  return a.len == b.len && memcmp(src + a.pos, src + b.pos, a.len) == 0;
}

static int lex_string(Lexer *lx, char quote) {
  size_t start = lx->pos;
  lx->pos++;
  while (lx->pos < lx->end) {
    char c = lx->src[lx->pos++];
    if (c == '\\') {
      if (lx->pos >= lx->end) return fail(lx, "unclosed string literal");
      lx->pos++;
    } else if (c == quote) {
      return push(lx, TOK_STR, start, lx->pos - start);
    } else if (c == '\n') {
      return fail(lx, "unclosed string literal");
    }
  }
  return fail(lx, "unclosed string literal");
}

static int lex_tpl_tail(Lexer *lx, size_t start) {
  while (lx->pos < lx->end) {
    char c = lx->src[lx->pos++];
    if (c == '\\') {
      if (lx->pos >= lx->end) return fail(lx, "unclosed template literal");
      lx->pos++;
    } else if (c == '`') {
      return push(lx, TOK_STR, start, lx->pos - start);
    } else if (c == '$' && lx->pos < lx->end && lx->src[lx->pos] == '{') {
      lx->pos++;
      if (!push(lx, TOK_STR, start, lx->pos - start)) return 0;
      if (lx->tpl_top >= TPL_MAX) return fail(lx, "template nesting too deep");
      lx->tpl_braces[lx->tpl_top++] = 0;
      return 1;
    }
  }
  return fail(lx, "unclosed template literal");
}

static int lex_number(Lexer *lx) {
  size_t start = lx->pos;
  if (lx->src[lx->pos] == '0' && lx->pos + 1 < lx->end &&
      (lx->src[lx->pos + 1] == 'x' || lx->src[lx->pos + 1] == 'X' || lx->src[lx->pos + 1] == 'o' ||
       lx->src[lx->pos + 1] == 'O' || lx->src[lx->pos + 1] == 'b' || lx->src[lx->pos + 1] == 'B')) {
    lx->pos += 2;
    while (lx->pos < lx->end && (is_ident_cont((unsigned char)lx->src[lx->pos]))) lx->pos++;
    return push(lx, TOK_NUM, start, lx->pos - start);
  }
  if (lx->src[lx->pos] == '.') lx->pos++;
  while (lx->pos < lx->end && (is_digit((unsigned char)lx->src[lx->pos]) || lx->src[lx->pos] == '_')) lx->pos++;
  if (lx->pos < lx->end && lx->src[lx->pos] == '.' && lx->src[start] != '.') {
    lx->pos++;
    while (lx->pos < lx->end && (is_digit((unsigned char)lx->src[lx->pos]) || lx->src[lx->pos] == '_')) lx->pos++;
  }
  if (lx->pos < lx->end && (lx->src[lx->pos] == 'e' || lx->src[lx->pos] == 'E')) {
    lx->pos++;
    if (lx->pos < lx->end && (lx->src[lx->pos] == '+' || lx->src[lx->pos] == '-')) lx->pos++;
    while (lx->pos < lx->end && (is_digit((unsigned char)lx->src[lx->pos]) || lx->src[lx->pos] == '_')) lx->pos++;
  }
  if (lx->pos < lx->end && is_ident_cont((unsigned char)lx->src[lx->pos])) {
    while (lx->pos < lx->end && is_ident_cont((unsigned char)lx->src[lx->pos])) lx->pos++;
  }
  return push(lx, TOK_NUM, start, lx->pos - start);
}

static int lex_punct(Lexer *lx) {
  size_t p = lx->pos;
  char c = lx->src[p];
  char n1 = p + 1 < lx->end ? lx->src[p + 1] : '\0';
  char n2 = p + 2 < lx->end ? lx->src[p + 2] : '\0';
  char n3 = p + 3 < lx->end ? lx->src[p + 3] : '\0';
  if (c == '>' && n1 == '>' && n2 == '>' && n3 == '=') {
    lx->pos += 4;
    return push(lx, TOK_COMP_ASSIGN, p, 4);
  }
  if (c == '=' && n1 == '=' && n2 == '=') {
    lx->pos += 3;
    return push(lx, TOK_EQEQEQ, p, 3);
  }
  if (c == '!' && n1 == '=' && n2 == '=') {
    lx->pos += 3;
    return push(lx, TOK_NEQEQ, p, 3);
  }
  if (c == '>' && n1 == '>' && n2 == '>') {
    lx->pos += 3;
    return push(lx, TOK_USHR, p, 3);
  }
  if ((c == '<' && n1 == '<' && n2 == '=') || (c == '>' && n1 == '>' && n2 == '=') ||
      (c == '*' && n1 == '*' && n2 == '=') || (c == '&' && n1 == '&' && n2 == '=') ||
      (c == '|' && n1 == '|' && n2 == '=') || (c == '?' && n1 == '?' && n2 == '=')) {
    lx->pos += 3;
    return push(lx, TOK_COMP_ASSIGN, p, 3);
  }
  if (c == '.' && n1 == '.' && n2 == '.') {
    lx->pos += 3;
    return push(lx, TOK_DOT, p, 3);
  }
  if (c == '=' && n1 == '>') {
    lx->pos += 2;
    return push(lx, TOK_ARROW, p, 2);
  }
  if (c == '=' && n1 == '=') {
    lx->pos += 2;
    return push(lx, TOK_EQEQ, p, 2);
  }
  if (c == '!' && n1 == '=') {
    lx->pos += 2;
    return push(lx, TOK_NEQ, p, 2);
  }
  if (c == '<' && n1 == '=') {
    lx->pos += 2;
    return push(lx, TOK_LE, p, 2);
  }
  if (c == '>' && n1 == '=') {
    lx->pos += 2;
    return push(lx, TOK_GE, p, 2);
  }
  if (c == '&' && n1 == '&') {
    lx->pos += 2;
    return push(lx, TOK_ANDAND, p, 2);
  }
  if (c == '|' && n1 == '|') {
    lx->pos += 2;
    return push(lx, TOK_OROR, p, 2);
  }
  if (c == '?' && n1 == '?') {
    lx->pos += 2;
    return push(lx, TOK_QQ, p, 2);
  }
  if (c == '*' && n1 == '*') {
    lx->pos += 2;
    return push(lx, TOK_STARSTAR, p, 2);
  }
  if (c == '<' && n1 == '<') {
    lx->pos += 2;
    return push(lx, TOK_SHL, p, 2);
  }
  if (c == '>' && n1 == '>') {
    lx->pos += 2;
    return push(lx, TOK_SHR, p, 2);
  }
  if (c == '+' && n1 == '+') {
    lx->pos += 2;
    return push(lx, TOK_PLUSPLUS, p, 2);
  }
  if (c == '-' && n1 == '-') {
    lx->pos += 2;
    return push(lx, TOK_MINUSMINUS, p, 2);
  }
  if (c == '/' && n1 == '=') {
    lx->pos += 2;
    return push(lx, TOK_DIV_EQ, p, 2);
  }
  if (c == '%' && n1 == '=') {
    lx->pos += 2;
    return push(lx, TOK_MOD_EQ, p, 2);
  }
  if ((c == '+' || c == '-' || c == '*' || c == '&' || c == '|' || c == '^') && n1 == '=') {
    lx->pos += 2;
    return push(lx, TOK_COMP_ASSIGN, p, 2);
  }
  lx->pos++;
  switch (c) {
    case '(':
      return push(lx, TOK_LPAREN, p, 1);
    case ')':
      return push(lx, TOK_RPAREN, p, 1);
    case '[':
      return push(lx, TOK_LBRACK, p, 1);
    case ']':
      return push(lx, TOK_RBRACK, p, 1);
    case '{':
      if (lx->tpl_top > 0) lx->tpl_braces[lx->tpl_top - 1]++;
      return push(lx, TOK_LBRACE, p, 1);
    case '}':
      if (lx->tpl_top > 0) {
        if (lx->tpl_braces[lx->tpl_top - 1] == 0) {
          lx->tpl_top--;
          return lex_tpl_tail(lx, p);
        }
        lx->tpl_braces[lx->tpl_top - 1]--;
      }
      return push(lx, TOK_RBRACE, p, 1);
    case ';':
      return push(lx, TOK_SEMI, p, 1);
    case ',':
      return push(lx, TOK_COMMA, p, 1);
    case '.':
      return push(lx, TOK_DOT, p, 1);
    case '?':
      return push(lx, TOK_QMARK, p, 1);
    case ':':
      return push(lx, TOK_COLON, p, 1);
    case '+':
      return push(lx, TOK_PLUS, p, 1);
    case '-':
      return push(lx, TOK_MINUS, p, 1);
    case '*':
      return push(lx, TOK_STAR, p, 1);
    case '/':
      return push(lx, TOK_DIV, p, 1);
    case '%':
      return push(lx, TOK_MOD, p, 1);
    case '&':
      return push(lx, TOK_AMP, p, 1);
    case '|':
      return push(lx, TOK_PIPE, p, 1);
    case '^':
      return push(lx, TOK_CARET, p, 1);
    case '~':
      return push(lx, TOK_TILDE, p, 1);
    case '!':
      return push(lx, TOK_BANG, p, 1);
    case '<':
      return push(lx, TOK_LT, p, 1);
    case '>':
      return push(lx, TOK_GT, p, 1);
    case '=':
      return push(lx, TOK_ASSIGN, p, 1);
    default:
      return fail(lx, "unexpected character");
  }
}

static int lex_all(Lexer *lx) {
  while (lx->pos < lx->end) {
    unsigned char c = (unsigned char)lx->src[lx->pos];
    if (is_space(c)) {
      lx->pos++;
      continue;
    }
    if (c == '/' && lx->pos + 1 < lx->end && lx->src[lx->pos + 1] == '/') {
      lx->pos += 2;
      while (lx->pos < lx->end && lx->src[lx->pos] != '\n') lx->pos++;
      continue;
    }
    if (c == '/' && lx->pos + 1 < lx->end && lx->src[lx->pos + 1] == '*') {
      int closed = 0;
      lx->pos += 2;
      while (lx->pos + 1 < lx->end) {
        if (lx->src[lx->pos] == '*' && lx->src[lx->pos + 1] == '/') {
          lx->pos += 2;
          closed = 1;
          break;
        }
        lx->pos++;
      }
      if (!closed) return fail(lx, "unclosed block comment");
      continue;
    }
    if (c == '\'' || c == '"') {
      if (!lex_string(lx, (char)c)) return 0;
      continue;
    }
    if (c == '`') {
      size_t start = lx->pos++;
      if (!lex_tpl_tail(lx, start)) return 0;
      continue;
    }
    if (is_ident_start(c)) {
      size_t start = lx->pos++;
      while (lx->pos < lx->end && is_ident_cont((unsigned char)lx->src[lx->pos])) lx->pos++;
      if (!push(lx, TOK_IDENT, start, lx->pos - start)) return 0;
      continue;
    }
    if (is_digit(c) || (c == '.' && lx->pos + 1 < lx->end && is_digit((unsigned char)lx->src[lx->pos + 1]))) {
      if (!lex_number(lx)) return 0;
      continue;
    }
    if (!lex_punct(lx)) return 0;
  }
  if (lx->tpl_top != 0) return fail(lx, "unclosed template literal");
  return 1;
}

/* True if T is a valid BigInt integer literal (ends in 'n', valid digits for
   its base). */
static int is_bigint_lit(const char *src, Tok t) {
  const char *p = src + t.pos;
  size_t i = 0;
  size_t n = t.len;
  size_t digits = 0;
  int base = 10;
  if (n < 2 || p[n - 1] != 'n') return 0;
  n--;
  if (n >= 2 && p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) {
    base = 16;
    i = 2;
  } else if (n >= 2 && p[0] == '0' && (p[1] == 'o' || p[1] == 'O')) {
    base = 8;
    i = 2;
  } else if (n >= 2 && p[0] == '0' && (p[1] == 'b' || p[1] == 'B')) {
    base = 2;
    i = 2;
  }
  for (; i < n; i++) {
    unsigned char c = (unsigned char)p[i];
    if (c == '_') continue;
    if (base == 10 && !is_digit(c)) return 0;
    if (base == 16 && !is_hex(c)) return 0;
    if (base == 8 && (c < '0' || c > '7')) return 0;
    if (base == 2 && c != '0' && c != '1') return 0;
    digits++;
  }
  return digits > 0;
}

static int is_zero_bigint(const char *src, Tok t) {
  return t.kind == TOK_NUM && t.len == 2 && src[t.pos] == '0' && src[t.pos + 1] == 'n';
}

/* Parses a plain unsigned decimal integer literal (no 'n', no '.', no 'e'). */
static int parse_plain_dec(const char *src, Tok t, uint64_t *val) {
  const char *p = src + t.pos;
  uint64_t v = 0;
  size_t i;
  if (t.len == 0) return 0;
  for (i = 0; i < t.len; i++) {
    unsigned char c = (unsigned char)p[i];
    uint64_t d;
    if (!is_digit(c)) return 0;
    d = (uint64_t)(c - '0');
    if (v > (UINT64_MAX - d) / 10u) return 0;
    v = v * 10u + d;
  }
  *val = v;
  return 1;
}

/* Bare numeric literals (without `n` suffix) are allowed ONLY as:
   - the bit width `64` or `256` in `BigInt.asUintN(64, ...)` or
     `BigInt.asUintN(256, ...)`
   - the positive length `W` in `new BigUint64Array(W)`. */
static int is_allowed_bare_num(const Tok *toks, const char *src, size_t n, size_t i) {
  uint64_t v = 0;
  if (!parse_plain_dec(src, toks[i], &v)) return 0;
  if ((v == 64u || v == 256u) && i >= 4 && i + 1 < n && toks[i - 4].kind == TOK_IDENT && tok_eq(src, toks[i - 4], "BigInt") &&
      toks[i - 3].kind == TOK_DOT && toks[i - 2].kind == TOK_IDENT && tok_eq(src, toks[i - 2], "asUintN") &&
      toks[i - 1].kind == TOK_LPAREN && toks[i + 1].kind == TOK_COMMA) {
    return 1;
  }
  if (v >= 1u && i >= 3 && i + 1 < n && toks[i - 3].kind == TOK_IDENT && tok_eq(src, toks[i - 3], "new") &&
      toks[i - 2].kind == TOK_IDENT && tok_eq(src, toks[i - 2], "BigUint64Array") && toks[i - 1].kind == TOK_LPAREN &&
      toks[i + 1].kind == TOK_RPAREN) {
    return 1;
  }
  return 0;
}

static size_t match_brace(const Tok *toks, size_t n, size_t open) {
  size_t depth = 0;
  size_t j;
  for (j = open; j < n; j++) {
    if (toks[j].kind == TOK_LBRACE) depth++;
    else if (toks[j].kind == TOK_RBRACE) {
      if (depth == 0) return n;
      depth--;
      if (depth == 0) return j;
    }
  }
  return n;
}

/* True when token POS lies inside a `try { ... } catch` block. */
static int in_try_catch(const Tok *toks, const char *src, size_t n, size_t pos) {
  size_t depth = 0;
  size_t j = pos;
  while (j > 0) {
    j--;
    if (toks[j].kind == TOK_RBRACE) {
      depth++;
    } else if (toks[j].kind == TOK_LBRACE) {
      if (depth > 0) {
        depth--;
      } else if (j > 0 && toks[j - 1].kind == TOK_IDENT && tok_eq(src, toks[j - 1], "try")) {
        size_t close = match_brace(toks, n, j);
        if (close + 1 < n && toks[close + 1].kind == TOK_IDENT && tok_eq(src, toks[close + 1], "catch")) return 1;
      }
    }
  }
  return 0;
}

static int is_guard_boundary(const char *src, Tok t) {
  return t.kind == TOK_LPAREN || t.kind == TOK_LBRACE || t.kind == TOK_SEMI || t.kind == TOK_COMMA ||
         t.kind == TOK_QMARK || t.kind == TOK_COLON || t.kind == TOK_ASSIGN || t.kind == TOK_ANDAND ||
         t.kind == TOK_OROR || t.kind == TOK_QQ || t.kind == TOK_ARROW ||
         (t.kind == TOK_IDENT && tok_eq(src, t, "return"));
}

static int is_postfix(TokKind k) {
  return k == TOK_LBRACK || k == TOK_LPAREN || k == TOK_DOT || k == TOK_PLUSPLUS || k == TOK_MINUSMINUS ||
         k == TOK_STARSTAR;
}

static int is_mutation(TokKind k) {
  return k == TOK_ASSIGN || k == TOK_COMP_ASSIGN || k == TOK_DIV_EQ || k == TOK_MOD_EQ || k == TOK_PLUSPLUS ||
         k == TOK_MINUSMINUS;
}

/* `/` or `%` at index i must appear in `d === 0n ? 0n : x / d` (or `%`). */
static int div_guarded(const Tok *toks, const char *src, size_t n, size_t i) {
  size_t j;
  size_t colon = n;
  size_t paren = 0;
  if (i == 0 || i + 1 >= n || toks[i + 1].kind != TOK_IDENT) return 0;
  if (i + 2 < n && is_postfix(toks[i + 2].kind)) return 0;
  for (j = i; j > 0; j--) {
    TokKind k = toks[j - 1].kind;
    if (is_mutation(k)) return 0;
    if (k == TOK_RPAREN) paren++;
    else if (k == TOK_LPAREN) {
      if (paren == 0) return 0;
      paren--;
    } else if (paren == 0) {
      if (k == TOK_COLON) {
        colon = j - 1;
        break;
      }
      if (k == TOK_SEMI || k == TOK_COMMA || k == TOK_QMARK || k == TOK_LBRACE || k == TOK_RBRACE) return 0;
    }
  }
  if (colon >= n || colon + 1 >= i || colon < 5) return 0;
  if (!is_zero_bigint(src, toks[colon - 1])) return 0;
  if (toks[colon - 2].kind != TOK_QMARK) return 0;
  if (!is_zero_bigint(src, toks[colon - 3])) return 0;
  if (toks[colon - 4].kind != TOK_EQEQEQ) return 0;
  if (toks[colon - 5].kind != TOK_IDENT || !tok_same(src, toks[colon - 5], toks[i + 1])) return 0;
  if (colon >= 6 && !is_guard_boundary(src, toks[colon - 6])) return 0;
  return 1;
}

static int is_error_ctor(const char *src, Tok t) {
  return t.kind == TOK_IDENT &&
         (tok_eq(src, t, "Error") || tok_eq(src, t, "TypeError") || tok_eq(src, t, "RangeError") ||
          tok_eq(src, t, "SyntaxError") || tok_eq(src, t, "ReferenceError") || tok_eq(src, t, "URIError") ||
          tok_eq(src, t, "EvalError") || tok_eq(src, t, "AggregateError"));
}

static int check_tokens(Lexer *lx) {
  size_t i;
  size_t n = lx->count;
  const char *src = lx->src;
  const Tok *toks = lx->toks;
  for (i = 0; i < n; i++) {
    Tok t = toks[i];
    if (t.kind == TOK_IDENT) {
      if (tok_eq(src, t, "throw")) return fail(lx, "throw is forbidden");
      if (tok_eq(src, t, "eval")) return fail(lx, "eval is forbidden");
      if (tok_eq(src, t, "Function")) return fail(lx, "Function is forbidden");
      if (tok_eq(src, t, "new") && i + 1 < n && is_error_ctor(src, toks[i + 1])) {
        return fail(lx, "new Error is forbidden");
      }
      if (tok_eq(src, t, "import") && i + 1 < n && toks[i + 1].kind == TOK_LPAREN) {
        return fail(lx, "dynamic import is forbidden");
      }
      if (tok_eq(src, t, "JSON") && i + 2 < n && toks[i + 1].kind == TOK_DOT && toks[i + 2].kind == TOK_IDENT &&
          tok_eq(src, toks[i + 2], "parse") && !in_try_catch(toks, src, n, i)) {
        return fail(lx, "unguarded JSON.parse");
      }
    } else if (t.kind == TOK_NUM) {
      if (!is_bigint_lit(src, t) && !is_allowed_bare_num(toks, src, n, i)) return fail(lx, "bare number literal");
    } else if (t.kind == TOK_DIV || t.kind == TOK_MOD) {
      if (!div_guarded(toks, src, n, i)) return fail(lx, "unguarded division or remainder");
    } else if (t.kind == TOK_DIV_EQ || t.kind == TOK_MOD_EQ) {
      return fail(lx, "unguarded division or remainder");
    }
  }
  return 1;
}

int main(int argc, char **argv) {
  Lexer lx;
  FILE *f;
  char *buf;
  int bad;
  int ok;
  memset(&lx, 0, sizeof lx);
  if (argc != 2) {
    fputs("usage: esmtool FILE.mjs\n", stderr);
    return 2;
  }
  f = fopen(argv[1], "rb");
  if (f == NULL) {
    fprintf(stderr, "esmtool: %s: cannot open the file\n", argv[1]);
    return 2;
  }
  buf = malloc((size_t)FILE_MAX + 1u);
  if (buf == NULL) {
    fclose(f);
    fprintf(stderr, "esmtool: %s: cannot allocate memory\n", argv[1]);
    return 2;
  }
  lx.end = fread(buf, 1, (size_t)FILE_MAX + 1u, f);
  bad = ferror(f);
  fclose(f);
  if (bad) {
    free(buf);
    fprintf(stderr, "esmtool: %s: cannot read the file\n", argv[1]);
    return 2;
  }
  if (lx.end <= (size_t)FILE_MAX) buf[lx.end] = '\0';
  lx.src = buf;
  ok = lx.end <= (size_t)FILE_MAX ? (lex_all(&lx) && check_tokens(&lx)) : fail(&lx, "the file is larger than 32 MiB");
  free(lx.toks);
  free(buf);
  if (ok) return 0;
  if (lx.oom) {
    fprintf(stderr, "esmtool: %s: cannot allocate memory\n", argv[1]);
    return 2;
  }
  fprintf(stderr, "esmtool: %s: %s\n", argv[1], lx.why == NULL ? "no reason" : lx.why);
  return 1;
}
