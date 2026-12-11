;; notraptool refuses this module: function 1 calls itself (N_imp = 1, body 0).
(module
  (import "env" "f" (func))
  (memory 1 1)
  (func call 1))
