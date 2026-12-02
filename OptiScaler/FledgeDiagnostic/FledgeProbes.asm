option casemap:none
EXTERN FledgeOriginal:QWORD
EXTERN FledgeHits:QWORD
.code
PROBE MACRO name, idx
PUBLIC name
name PROC FRAME
    pushfq
    .allocstack 8
    .endprolog
    lock inc QWORD PTR [FledgeHits + idx*8]
    popfq
    jmp QWORD PTR [FledgeOriginal + idx*8]
name ENDP
ENDM
PROBE FledgeProbe0, 0
PROBE FledgeProbe1, 1
PROBE FledgeProbe2, 2
PROBE FledgeProbe3, 3
PROBE FledgeProbe4, 4
PROBE FledgeProbe5, 5
PROBE FledgeProbe9, 9
PROBE FledgeProbe10, 10
END
