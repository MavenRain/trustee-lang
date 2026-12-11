;; notraptool refuses this module: it has call_indirect (0x11).
(module
  (type $t (func))
  (table 1 funcref)
  (memory 1 1)
  (func (call_indirect (type $t) (i32.const 0))))
