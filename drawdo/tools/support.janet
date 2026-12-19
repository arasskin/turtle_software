(def root (os/realpath (string (dyn :current-file) "/../..")))
(def repo (os/realpath (string root "/..")))

(defn launch-token []
  (string/join (map |(string/format "%02x" $) (os/cryptorand 16))))

(defn run [argv &opt dir]
  (os/execute argv :px (if dir {:cd dir} {})))

(defn output [argv &opt merged]
  (def child (os/spawn argv :p (if merged {:out :pipe :err :out} {:out :pipe})))
  (defer (os/proc-close child)
    (def text (string (or (ev/read (child :out) :all) "")))
    (unless (zero? (os/proc-wait child))
      (error (string (argv 0) " failed\n" text)))
    text))

(defn options [args usage actions values flags]
  # Named values may use either --name=value or --name value.
  (def opts @{})
  (var i 0)
  (while (< i (length args))
    (def arg (args i))
    (++ i)
    (def [key inline] (string/split "=" arg 0 2))
    (cond
      (or (= arg "-h") (= arg "--help")) (do (print usage) (os/exit 0))
      (index-of arg flags) (put opts arg true)
      (index-of key values)
        (do
          (def value (or inline (get args i)))
          (unless (and value (not (string/has-prefix? "--" value))) (error usage))
          (unless inline (++ i))
          (put opts key value))
      (and (not (opts :action))
           (if (= actions :positional) (not (string/has-prefix? "-" arg)) (index-of arg actions)))
        (put opts :action arg)
      (error usage)))
  (unless (or (opts :action) (= actions :positional)) (put opts :action (get actions 0)))
  opts)
