# Regenerate source and record the exact compiler used for all backends.
(import ../tools/support :as tool)
(def here (string tool/root "/ui"))
(def compiler
  (or (os/getenv "SOKOL_SHDC")
      (try (string/trim (tool/output ["which" "sokol-shdc"])) ([_] nil))
      (error "Set SOKOL_SHDC to the sokol-shdc executable.")))
(unless (os/stat compiler) (error "Set SOKOL_SHDC to the sokol-shdc executable."))
(def args ["-i" "shaders.glsl" "-o" "drawdo_ui_shaders.h" "-l" "metal_macos:metal_sim:metal_ios:glsl300es"])
(tool/run [(os/realpath compiler) ;args] here)
(def temporary (string here "/drawdo_ui_shaders.h"))
(def header (string tool/repo "/drawdo_ui_shaders.h"))
# Keep the C declarations in the library namespace. The shader byte arrays
# and Metal entry points belong to the backend.
(var source (slurp temporary))
(each [before after] [
  ["ATTR_shape_color0" "ATTR_SHAPE_COLOR0"]
  ["ATTR_shape_extent0" "ATTR_SHAPE_EXTENT0"]
  ["ATTR_shape_pos" "ATTR_SHAPE_POS"]
  ["ATTR_shape_uv0" "ATTR_SHAPE_UV0"]
  ["ATTR_text_color0" "ATTR_TEXT_COLOR0"]
  ["ATTR_text_mode0" "ATTR_TEXT_MODE0"]
  ["ATTR_text_pos" "ATTR_TEXT_POS"]
  ["ATTR_text_texcoord0" "ATTR_TEXT_TEXCOORD0"]
  ["SMP_smp" "SMP_SMP"]
  ["UB_shape_params" "UB_SHAPE_PARAMS"]
  ["UB_text_vs_params" "UB_TEXT_VS_PARAMS"]
  ["VIEW_tex" "VIEW_TEX"]
  ["shape_params_t" "DrawdoUiShapeParamsT"]
  ["shape_shader_desc" "drawdo_ui_shape_shader_desc"]
  ["text_shader_desc" "drawdo_ui_text_shader_desc"]
  ["text_vs_params_t" "DrawdoUiTextVsParamsT"]
]
  (set source (string/replace-all before after source)))
(spit header source)
(os/rm temporary)
(defn sha [path] (first (string/split " " (tool/output ["shasum" "-a" "256" path]))))
(spit (string here "/shaders.json")
  (string/format `{
  "source_sha256": "%s",
  "header_sha256": "%s",
  "compiler_sha256": "%s",
  "command": "sokol-shdc %s"
}
` (sha (string here "/shaders.glsl")) (sha header)
   (sha compiler) (string/join args " ")))
