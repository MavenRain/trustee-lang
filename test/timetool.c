/* S4 U5 grid tests: compare accelerated Time ops against their unary fold/elim
   bodies on 0..32 (unary and pairs), 0..16 (clamp triples), plus tzero, tsucc,
   large timestamps (1700000000), UINT64_MAX saturation, and universal proofs. */
#include <stdio.h>
#include <string.h>

#include "front/check.h"
#include "front/front.h"

static uint32_t find_named(const Machine *m, const char *name) {
  uint32_t i;
  for (i = 0; i < m->def_count; i++)
    if (strcmp(m->defs[i].name, name) == 0)
      return i;
  return UINT32_MAX;
}

static const Value *u64_to_unary(Machine *m, uint64_t n) {
  const Value *v = val_ctor(m, m->time_zero, NULL, 0u);
  uint64_t i;
  for (i = 0; i < n && v != NULL; i++) {
    const Value *arg[1] = {v};
    v = val_ctor(m, m->time_succ, arg, 1u);
  }
  return v;
}

static int unary_to_u64(const Machine *m, const Value *v, uint64_t *out) {
  uint64_t n = 0;
  while (v != NULL && val_is(v, OP_CTOR) && v->inst == m->time_succ && v->argc == 1u) {
    n++;
    v = v->args[0];
  }
  if (v == NULL || !val_is(v, OP_CTOR) || v->inst != m->time_zero || v->argc != 0u)
    return 0;
  *out = n;
  return 1;
}

static int flag_to_int(const Value *v, int *out) {
  if (val_is(v, OP_FLAG_YES)) {
    *out = 1;
    return 1;
  }
  if (val_is(v, OP_FLAG_NO)) {
    *out = 0;
    return 1;
  }
  return 0;
}

static const Value *call1(Machine *m, TimeOp op, const Value *a) {
  m->fuel = EVAL_FUEL_STEPS;
  return apply_value(m, def_value(m, m->time_defs[op]), a);
}

static const Value *call2(Machine *m, TimeOp op, const Value *a, const Value *b) {
  const Value *f;
  m->fuel = EVAL_FUEL_STEPS;
  f = apply_value(m, def_value(m, m->time_defs[op]), a);
  return f == NULL ? NULL : apply_value(m, f, b);
}

static const Value *call3(Machine *m, TimeOp op, const Value *a, const Value *b, const Value *c) {
  const Value *f;
  m->fuel = EVAL_FUEL_STEPS;
  f = apply_value(m, def_value(m, m->time_defs[op]), a);
  f = f == NULL ? NULL : apply_value(m, f, b);
  return f == NULL ? NULL : apply_value(m, f, c);
}

static int same_time(Machine *m, const char *label, uint64_t a, uint64_t b, uint64_t c,
                     const Value *vf, const Value *vu) {
  uint64_t uval = 0;
  if (vf == NULL || vu == NULL || vf->kind != VAL_TIME || !unary_to_u64(m, vu, &uval)) {
    fprintf(stderr, "FAIL %s(%llu,%llu,%llu): bad value (fast kind=%d)\n",
            label, (unsigned long long)a, (unsigned long long)b, (unsigned long long)c,
            vf != NULL ? (int)vf->kind : -1);
    return 0;
  }
  if (vf->nat != uval || !conv_values(m, 0u, vf, vu)) {
    fprintf(stderr, "FAIL %s(%llu,%llu,%llu): fast=%llu unary=%llu\n",
            label, (unsigned long long)a, (unsigned long long)b, (unsigned long long)c,
            (unsigned long long)vf->nat, (unsigned long long)uval);
    return 0;
  }
  return 1;
}

static int same_flag(const char *label, uint64_t a, uint64_t b, const Value *vf, const Value *vu) {
  int ff = -1, fu = -1;
  if (!flag_to_int(vf, &ff) || !flag_to_int(vu, &fu) || ff != fu) {
    fprintf(stderr, "FAIL %s(%llu,%llu): fast=%d unary=%d\n",
            label, (unsigned long long)a, (unsigned long long)b, ff, fu);
    return 0;
  }
  return 1;
}

int main(void) {
  const char *program =
    "def lawAddZeroR : (t : Time) -> Path Time (timeAdd t tzero) t :=\n"
    "  fun (t : Time) => fun (i : I) => t\n"
    "def lawAddZeroL : (t : Time) -> Path Time (timeAdd tzero t) t :=\n"
    "  fun (t : Time) => elim (fun (u : Time) => Path Time (timeAdd tzero u) u)\n"
    "    (fun (i : I) => tzero)\n"
    "    (fun (k : Time) (ih : Path Time (timeAdd tzero k) k) => fun (i : I) => tsucc (ih @ i)) t\n"
    "def lawPredSucc : (t : Time) -> Path Time (timePred (tsucc t)) t :=\n"
    "  fun (t : Time) => fun (i : I) => t\n"
    "def lawSubZeroR : (t : Time) -> Path Time (timeSub t tzero) t :=\n"
    "  fun (t : Time) => fun (i : I) => t\n";
  Arena check_arena;
  Diag diag;
  DeclList decls;
  Machine m;
  uint64_t checks = 0;
  uint32_t op;
  uint64_t a, b, c;

  arena_init(&check_arena, (size_t)1 << 25);
  diag_init(&diag);
  if (!front_load(&check_arena, "timetool", program, strlen(program), &decls, &diag)
      || !check_program(&check_arena, &decls, &m, &diag, CHECK_GUEST)) {
    fprintf(stderr, "FAIL timetool: check_program failed\n");
    if (diag.set) diag_print(&diag, stderr);
    arena_release(&check_arena);
    return 1;
  }
  if (!m.has_time) {
    fprintf(stderr, "FAIL timetool: Time family not registered\n");
    arena_release(&check_arena);
    return 1;
  }
  /* Pre-cache unary closures for all 11 Time defs in check_arena. */
  m.accel_off = 1;
  for (op = 0; op < (uint32_t)TIME_OP_COUNT; op++) {
    if (m.time_defs[op] == UINT32_MAX || def_value(&m, m.time_defs[op]) == NULL) {
      fprintf(stderr, "FAIL timetool: missing Time def %u\n", op);
      arena_release(&check_arena);
      return 1;
    }
  }
  m.accel_off = 0;

  /* 1. tzero, tsucc, timePred, timeIsZero, timeOf on 0..32. */
  {
    Arena scratch;
    const Value *vf, *vu;
    arena_init(&scratch, (size_t)1 << 24);
    m.arena = &scratch;
    m.accel_off = 0;
    vf = val_ctor(&m, m.time_zero, NULL, 0u);
    m.accel_off = 1;
    vu = val_ctor(&m, m.time_zero, NULL, 0u);
    if (!same_time(&m, "tzero", 0, 0, 0, vf, vu)) goto fail_scratch;
    checks++;
    for (a = 0; a <= 32u; a++) {
      const Value *fa[1], *ua[1];
      m.accel_off = 0;
      fa[0] = val_time(&m, a);
      vf = val_ctor(&m, m.time_succ, fa, 1u);
      m.accel_off = 1;
      ua[0] = u64_to_unary(&m, a);
      vu = val_ctor(&m, m.time_succ, ua, 1u);
      if (!same_time(&m, "tsucc", a, 0, 0, vf, vu)) goto fail_scratch;
      checks++;

      m.accel_off = 0;
      vf = call1(&m, TIME_PRED, val_time(&m, a));
      m.accel_off = 1;
      vu = call1(&m, TIME_PRED, u64_to_unary(&m, a));
      if (!same_time(&m, "timePred", a, 0, 0, vf, vu)) goto fail_scratch;
      checks++;

      m.accel_off = 0;
      vf = call1(&m, TIME_IS_ZERO, val_time(&m, a));
      m.accel_off = 1;
      vu = call1(&m, TIME_IS_ZERO, u64_to_unary(&m, a));
      if (!same_flag("timeIsZero", a, 0, vf, vu)) goto fail_scratch;
      checks++;

      m.accel_off = 0;
      vf = call1(&m, TIME_OF, val_nat(&m, a));
      m.accel_off = 1;
      vu = call1(&m, TIME_OF, val_nat(&m, a));
      if (!same_time(&m, "timeOf", a, 0, 0, vf, vu)) goto fail_scratch;
      checks++;
    }
    m.arena = &check_arena;
    arena_release(&scratch);
    goto pairs;
  fail_scratch:
    if (diag.set) diag_print(&diag, stderr);
    m.arena = &check_arena;
    arena_release(&scratch);
    arena_release(&check_arena);
    return 1;
  }

pairs:
  /* 2. Binary Time ops on 0..32 x 0..32. */
  for (a = 0; a <= 32u; a++) {
    for (b = 0; b <= 32u; b++) {
      Arena scratch;
      static const TimeOp time_bin[] = {TIME_ADD, TIME_SUB, TIME_MIN, TIME_MAX};
      static const char *const time_bin_names[] = {"timeAdd", "timeSub", "timeMin", "timeMax"};
      static const TimeOp flag_bin[] = {TIME_LE, TIME_LT, TIME_EQ};
      static const char *const flag_bin_names[] = {"timeLe", "timeLt", "timeEq"};
      const Value *fa;
      const Value *fb;
      const Value *ua;
      const Value *ub;
      size_t k;
      arena_init(&scratch, (size_t)1 << 24);
      m.arena = &scratch;
      fa = val_time(&m, a);
      fb = val_time(&m, b);
      m.accel_off = 1;
      ua = u64_to_unary(&m, a);
      ub = u64_to_unary(&m, b);
      for (k = 0; k < sizeof time_bin / sizeof time_bin[0]; k++) {
        const Value *vf, *vu;
        m.accel_off = 0;
        vf = call2(&m, time_bin[k], fa, fb);
        m.accel_off = 1;
        vu = call2(&m, time_bin[k], ua, ub);
        if (!same_time(&m, time_bin_names[k], a, b, 0, vf, vu)) {
          if (diag.set) diag_print(&diag, stderr);
          m.arena = &check_arena;
          arena_release(&scratch);
          arena_release(&check_arena);
          return 1;
        }
        checks++;
      }
      for (k = 0; k < sizeof flag_bin / sizeof flag_bin[0]; k++) {
        const Value *vf, *vu;
        m.accel_off = 0;
        vf = call2(&m, flag_bin[k], fa, fb);
        m.accel_off = 1;
        vu = call2(&m, flag_bin[k], ua, ub);
        if (!same_flag(flag_bin_names[k], a, b, vf, vu)) {
          if (diag.set) diag_print(&diag, stderr);
          m.arena = &check_arena;
          arena_release(&scratch);
          arena_release(&check_arena);
          return 1;
        }
        checks++;
      }
      m.arena = &check_arena;
      arena_release(&scratch);
    }
  }

  /* 3. timeClamp and timeAddCap on 0..16 x 0..16 x 0..16. */
  for (a = 0; a <= 16u; a++) {
    for (b = 0; b <= 16u; b++) {
      Arena scratch;
      arena_init(&scratch, (size_t)1 << 24);
      m.arena = &scratch;
      for (c = 0; c <= 16u; c++) {
        const Value *vf, *vu;
        const Value *fa, *fb, *fc, *ua, *ub, *uc;
        m.accel_off = 0;
        fa = val_time(&m, a);
        fb = val_time(&m, b);
        fc = val_time(&m, c);
        vf = call3(&m, TIME_CLAMP, fa, fb, fc);
        m.accel_off = 1;
        ua = u64_to_unary(&m, a);
        ub = u64_to_unary(&m, b);
        uc = u64_to_unary(&m, c);
        vu = call3(&m, TIME_CLAMP, ua, ub, uc);
        if (!same_time(&m, "timeClamp", a, b, c, vf, vu)) {
          if (diag.set) diag_print(&diag, stderr);
          m.arena = &check_arena;
          arena_release(&scratch);
          arena_release(&check_arena);
          return 1;
        }
        checks++;
        m.accel_off = 0;
        vf = call3(&m, TIME_ADD_CAP, fa, fb, fc);
        m.accel_off = 1;
        vu = call3(&m, TIME_ADD_CAP, ua, ub, uc);
        if (!same_time(&m, "timeAddCap", a, b, c, vf, vu)) {
          if (diag.set) diag_print(&diag, stderr);
          m.arena = &check_arena;
          arena_release(&scratch);
          arena_release(&check_arena);
          return 1;
        }
        checks++;
      }
      m.arena = &check_arena;
      arena_release(&scratch);
    }
  }

  /* 4. Large timestamp (1700000000), exact UINT64_MAX Peano checks,
     timeAddCap saturation checks, and Map K Time / print_name_taken checks. */
  {
    Arena scratch;
    const Value *v;
    const Value *ts;
    const Value *tmax;
    const Value *succ_max;
    const Value *arg[1];
    int fv = -1;
    arena_init(&scratch, (size_t)1 << 22);
    m.arena = &scratch;
    m.accel_off = 0;
    ts = call1(&m, TIME_OF, val_nat(&m, 1700000000u));
    if (ts == NULL || ts->kind != VAL_TIME || ts->nat != 1700000000u) goto fail_large;
    v = call2(&m, TIME_ADD, ts, val_time(&m, 3600u));
    if (v == NULL || v->kind != VAL_TIME || v->nat != 1700003600u) goto fail_large;
    v = call2(&m, TIME_SUB, ts, val_time(&m, 1000u));
    if (v == NULL || v->kind != VAL_TIME || v->nat != 1699999000u) goto fail_large;
    v = call3(&m, TIME_CLAMP, ts, val_time(&m, 1700003600u), val_time(&m, 1700001800u));
    if (v == NULL || v->kind != VAL_TIME || v->nat != 1700001800u) goto fail_large;
    /* Exact Peano semantics at UINT64_MAX: tsucc and timeAdd never saturate. */
    tmax = val_time(&m, UINT64_MAX);
    arg[0] = tmax;
    succ_max = val_ctor(&m, m.time_succ, arg, 1u);
    if (succ_max == NULL || !val_is(succ_max, OP_CTOR) || succ_max->inst != m.time_succ) goto fail_large;
    if (conv_values(&m, 0u, succ_max, tmax)) goto fail_large;
    v = call1(&m, TIME_PRED, succ_max);
    if (v == NULL || v->kind != VAL_TIME || v->nat != UINT64_MAX) goto fail_large;
    v = call2(&m, TIME_LE, succ_max, tmax);
    if (!flag_to_int(v, &fv) || fv != 0) goto fail_large;
    v = call2(&m, TIME_ADD, val_time(&m, UINT64_MAX - 5u), val_time(&m, 100u));
    v = v == NULL ? NULL : call2(&m, TIME_SUB, v, tmax);
    if (v == NULL || v->kind != VAL_TIME || v->nat != 95u) goto fail_large;
    /* Explicit capped addition saturates soundly in O(1), including tmax + tmax. */
    v = call3(&m, TIME_ADD_CAP, tmax, val_time(&m, UINT64_MAX - 5u), val_time(&m, 100u));
    if (v == NULL || v->kind != VAL_TIME || v->nat != UINT64_MAX) goto fail_large;
    v = call3(&m, TIME_ADD_CAP, tmax, tmax, tmax);
    if (v == NULL || v->kind != VAL_TIME || v->nat != UINT64_MAX) goto fail_large;
    v = call2(&m, TIME_LT, tmax, tmax);
    if (!flag_to_int(v, &fv) || fv != 0) goto fail_large;
    v = call2(&m, TIME_LE, tmax, tmax);
    if (!flag_to_int(v, &fv) || fv != 1) goto fail_large;
    checks += 13u;
    m.arena = &check_arena;
    arena_release(&scratch);
    goto check_map;
  fail_large:
    fprintf(stderr, "FAIL timetool: large timestamp or exact Time check failed\n");
    if (diag.set) diag_print(&diag, stderr);
    m.arena = &check_arena;
    arena_release(&scratch);
    arena_release(&check_arena);
    return 1;
  }

check_map:
  /* 5. Map K Time reset-to-tzero under accel_off = 1 and binder freshening for Time ops. */
  {
    const char *map_prog =
      "def addH : Time -> Time -> Time := fun (a : Time) (b : Time) => timeAdd a b\n"
      "def m0 : Map Nat Time := mapEmpty\n"
      "def m1 : Map Nat Time := mapSet (mapSet m0 1 (tsucc tzero)) 1 tzero\n"
      "def g0 : Time := mapGet m0 0\n"
      "def lamTime : Unit -> Time -> Time -> Time := fun (timeAdd : Unit) => addH\n";
    Arena ma;
    Diag md;
    DeclList mdl;
    Machine mm;
    const Value *m0v, *m1v, *g0v;
    const char *names[1] = {NULL};
    char buf[256];
    arena_init(&ma, (size_t)1 << 24);
    diag_init(&md);
    if (!front_load(&ma, "timemap", map_prog, strlen(map_prog), &mdl, &md)
        || !check_program(&ma, &mdl, &mm, &md, CHECK_GUEST)) {
      fprintf(stderr, "FAIL timetool: Map K Time / lamTime check failed\n");
      if (md.set) diag_print(&md, stderr);
      arena_release(&ma);
      arena_release(&check_arena);
      return 1;
    }
    mm.accel_off = 1;
    mm.fuel = EVAL_FUEL_STEPS;
    m0v = eval_core(&mm, NULL, mm.defs[find_named(&mm, "m0")].body);
    m1v = eval_core(&mm, NULL, mm.defs[find_named(&mm, "m1")].body);
    g0v = eval_core(&mm, NULL, mm.defs[find_named(&mm, "g0")].body);
    if (m0v == NULL || m1v == NULL || g0v == NULL || !conv_values(&mm, 0u, m0v, m1v)
        || !val_is(g0v, OP_CTOR) || g0v->inst != mm.time_zero) {
      fprintf(stderr, "FAIL timetool: Map K Time accel_off=1 failed\n");
      if (md.set) diag_print(&md, stderr);
      arena_release(&ma);
      arena_release(&check_arena);
      return 1;
    }
    mm.accel_off = 0;
    mm.lower_time = 1;
    mm.fuel = EVAL_FUEL_STEPS;
    if (!value_print(&mm, names, 0u, def_value(&mm, find_named(&mm, "lamTime")), buf, sizeof buf)
        || strstr(buf, "fun timeAdd =>") != NULL) {
      fprintf(stderr, "FAIL timetool: value_print captured timeAdd binder: %s\n", buf);
      arena_release(&ma);
      arena_release(&check_arena);
      return 1;
    }
    checks += 3u;
    arena_release(&ma);
  }

  arena_release(&check_arena);
  printf("time grid regressions: %llu checks passed\n", (unsigned long long)checks);
  return 0;
}
