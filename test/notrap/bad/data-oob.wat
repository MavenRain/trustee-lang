;; notraptool refuses this module: active data segment starts past memory end.
(module (memory 1 1) (data (i32.const 65536) "x"))
