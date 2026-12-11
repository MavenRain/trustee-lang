;; Valid module with the exact 5-op divisor guard before i64.div_u and i64.rem_u.
(module
  (memory 1 1)
  (func (param i64 i64) (result i64)
    local.get 0
    local.get 1
    local.get 1
    i64.eqz
    i64.extend_i32_u
    i64.or
    i64.div_u)
  (func (param i64 i64) (result i64)
    local.get 0
    local.get 1
    local.get 1
    i64.eqz
    i64.extend_i32_u
    i64.or
    i64.rem_u))
