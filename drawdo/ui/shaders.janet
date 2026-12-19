# Regenerate source and record the exact compiler used for all backends.
(import ../tools/support :as tool)
(def here (string tool/root "/ui"))
(def compiler
  (or (os/getenv "SOKOL_SHDC")
      (try (string/trim (tool/output ["which" "sokol-shdc"])) ([_] nil))
      (error "Set SOKOL_SHDC to the sokol-shdc executable.")))
(unless (os/stat compiler) (error "Set SOKOL_SHDC to the sokol-shdc executable."))
(def args ["-i" "shaders.glsl" "-o" "shaders.h" "-l" "metal_macos:metal_sim:metal_ios:glsl300es"])
(tool/run [(os/realpath compiler) ;args] here)
(defn sha [path] (first (string/split " " (tool/output ["shasum" "-a" "256" path]))))
(spit (string here "/shaders.json")
  (string/format `{
  "source_sha256": "%s",
  "header_sha256": "%s",
  "compiler_sha256": "%s",
  "command": "sokol-shdc %s"
}
` (sha (string here "/shaders.glsl")) (sha (string here "/shaders.h"))
   (sha compiler) (string/join args " ")))
