;; notraptool refuses this module: function 0 calls function 1 (forward cycle).
(module
  (memory 1 1)
  (func call 1)
  (func call 0))
