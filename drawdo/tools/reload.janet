(import ./build)
(import ./support :as tool)
(import ./session :prefix "")

(defn running [pid]
  (try (tool/output ["/bin/kill" "-0" pid] true) ([_] nil)))

(defn reload-mac [project cold]
  (def [dir app] (build/mac project))
  (def base (string dir "/.drawdo-"))
  (def token (tool/launch-token))
  (def old (ready base))
  (var before nil)
  (when (and old (running (old 3)))
    (def request (string base "request"))
    (def temp (string request "-" token))
    (spit temp (string (old 0) " " token (if cold " cold " " save ") (+ (os/time) 12)))
    (os/rename temp request)
    (defer (when (os/stat request) (os/rm request))
      (def saved (wait-for "No response. Finish input and bring the Mac window forward."
        (fn []
          (def record (read-record (string base "saved")))
          (when (and record (= token (record 0))) record))))
      (unless (= "saved" (saved 1)) (error "Could not save the running app"))
      (unless cold (set before (scan-number (saved 2))))
      (wait-for "The previous app did not exit" |(not (running (old 3))))))
  (def log (string dir "/app.log"))
  (def cmd @["open" "-n" "--stderr" log "--stdout" log
             "--env" (string "DRAWDO_SESSION=" dir) "--env" (string "DRAWDO_LAUNCH=" token)])
  (when before (array/push cmd "--env" "DRAWDO_RESTORE=1"))
  (tool/run [;cmd app])
  (report before
    (wait-for (string "No first frame. Check " log)
      (fn []
        (def record (ready base))
        (when (and record (= token (record 0))) record)))))

(defn main [_ & args]
  (def usage "Usage: drawdo/tools/reload [--mac] [--cold] [project-directory]")
  (def opt (tool/options args usage :positional [] ["--mac" "--cold"]))
  (try (reload-mac (opt :action) (opt "--cold"))
    ([err] (eprint err) (os/exit 1))))
