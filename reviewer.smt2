(declare-const X_0 Real)
(declare-const Y_0 Real)

; Fix X_0 to the decimal constant
(assert (>= X_0 0.3333333432674407958984375))
(assert (<= X_0 0.3333333432674407958984375))

; Define the relationship Y_0 = 3*X_0 - 1
(assert (= Y_0 (- (* 3.0 X_0) 1.0)))

; Assert property to test
(assert (<= Y_0 0.0))

(check-sat)
