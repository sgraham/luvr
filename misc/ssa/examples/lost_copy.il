; EaC's lost-copy example (Fig. 9.18), written by hand, since luv's loops
; test at the top. It's this loop, with the test at the bottom:
;
;     i = 0
;     loop:
;         y = i
;         i = i + 1
;     while i < 5
;     return y
func i64 @main
  slot $0 i64 i
  slot $1 i64 y
:0
  ;     i = 0
  %1 = SLOT $0
  STORE i64 0 %1
:1
  ;         y = i
  %3 = SLOT $0
  %4 = LOAD i64 %3
  %5 = SLOT $1
  STORE i64 %4 %5
  ;         i = i + 1
  %7 = ADD i64 %4 1
  %8 = SLOT $0
  STORE i64 %7 %8
  ;     while i < 5
  %10 = GE i64 %7 5
  BR %10 :1
:2
  ;     return y
  %12 = SLOT $1
  %13 = LOAD i64 %12
  RET i64 %13
