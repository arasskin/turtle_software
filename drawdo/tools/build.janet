(import ./support :as tool)

(defn mac [project]
  (def source (os/realpath (or project (string tool/repo "/examples/curves"))))
  (def dir (string source "/build/mac"))
  # Ninja reconfigures automatically when an included CMake file changes.
  (unless (os/stat (string dir "/build.ninja"))
    (tool/run ["cmake" "-S" source "-B" dir "-G" "Ninja" "-DCMAKE_BUILD_TYPE=Debug"]))
  (tool/run ["cmake" "--build" dir "--parallel" "4"])
  (def bundle (string/trim (slurp (string dir "/drawdo-Debug.txt"))))
  (unless (os/stat bundle) (error "Missing macOS app bundle"))
  [dir bundle])

(defn main [_ & args]
  (def usage "Usage: drawdo/tools/build [--mac] [project-directory]")
  (def opt (tool/options args usage :positional [] ["--mac"]))
  (print ((mac (opt :action)) 1)))
