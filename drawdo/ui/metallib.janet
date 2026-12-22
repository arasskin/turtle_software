# Use the exact MSL stages embedded by sokol-shdc. Each exports main0, so
# build and load them independently, as Sokol does for runtime compilation.
(import ../tools/support :as tool)

(defn main [_ header output &opt deployment]
  (def input (slurp header))
  (def result (buffer))
  (each name ["shape_vs" "shape_fs" "text_vs" "text_fs"]
    (def start (assert (string/find (string name "_source_metal_macos[") input)))
    (def begin (+ 1 (assert (string/find "{" input start))))
    (def end (assert (string/find "}" input begin)))
    (def bytes (buffer))
    (each item (string/split "," (string/slice input begin end))
      (def hex (string/trim item))
      (unless (empty? hex) (buffer/push-byte bytes (scan-number hex))))
    (assert (and (> (length bytes) 1) (= 0 (last bytes))) "Expected a terminated Metal source string")
    (def source (string name ".metal"))
    (def library (string name ".metallib"))
    (spit source (string/slice bytes 0 -2))
    (def args @["xcrun" "-sdk" "macosx" "metal" "-fmodules-cache-path=metal-modules"])
    (when (and deployment (not (empty? deployment)))
      (array/push args (string "-mmacosx-version-min=" deployment)))
    (tool/run [;args source "-o" library])
    (def binary (slurp library))
    (assert (string/has-prefix? "MTLB" binary) "Expected a Metal library")
    (buffer/push result "static const uint8_t " name "_metallib[] = {")
    (eachp [i b] binary
      (when (zero? (% i 16)) (buffer/push result "\n  "))
      (buffer/push result (string/format "0x%02x," b)))
    (buffer/push result "\n};\n"))
  (spit output result))
