;; notraptool refuses this module: negative i32.const wraps to 0xFFFFFFFF (OOB).
(module (memory 1 1) (data (i32.const -1) "x"))
