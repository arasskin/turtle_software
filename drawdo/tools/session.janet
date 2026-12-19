(defn wait-for [message poll]
  (def deadline (+ (os/clock :monotonic) 12))
  (var result (poll))
  (while (not result)
    (when (> (os/clock :monotonic) deadline) (error message))
    (os/sleep 0.015)
    (set result (poll)))
  result)

(defn read-record [path]
  (when (os/stat path)
    (def fields (string/split " " (string/trim (slurp path))))
    (unless (and (= 4 (length fields)) (= (length (fields 0)) 32)
                 (string/check-set "0123456789abcdef" (fields 0))
                 (peg/match '(* (some :d) -1) (fields 2))
                 (peg/match '(* (some :d) -1) (fields 3)))
      (error "Invalid launch record. Use --cold to start a new session."))
    fields))

(defn ready [base] (read-record (string base "ready")))

(defn report [before record]
  (def [launch status after pid] record)
  (when (and before (not= status "restored"))
    (error "The new process rejected the checkpoint and started normally"))
  (if before
    (print (string/format "Restored in %.1f ms between frame submissions (PID %s)"
                          (/ (- (scan-number after) before) 1000) pid))
    (print "Started a reload session (PID " pid ")")))
