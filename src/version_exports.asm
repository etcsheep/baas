EXTERN EnsureVersionDllLoaded : PROC

.code

MAKE_PROXY MACRO name
    LOCAL lazy_init, fail_ret
    EXTERN g_orig_&name : QWORD
    PUBLIC Proxy_&name
    Proxy_&name PROC
        mov     rax, qword ptr [g_orig_&name]
        test    rax, rax
        jz      short lazy_init
        jmp     rax
    lazy_init:
        ; Entry RSP % 16 == 8. Subtract 88h -> RSP % 16 == 0.
        sub     rsp, 88h
        mov     qword ptr [rsp + 20h], rcx
        mov     qword ptr [rsp + 28h], rdx
        mov     qword ptr [rsp + 30h], r8
        mov     qword ptr [rsp + 38h], r9
        movaps  xmmword ptr [rsp + 40h], xmm0
        movaps  xmmword ptr [rsp + 50h], xmm1
        movaps  xmmword ptr [rsp + 60h], xmm2
        movaps  xmmword ptr [rsp + 70h], xmm3
        call    EnsureVersionDllLoaded
        movaps  xmm3, xmmword ptr [rsp + 70h]
        movaps  xmm2, xmmword ptr [rsp + 60h]
        movaps  xmm1, xmmword ptr [rsp + 50h]
        movaps  xmm0, xmmword ptr [rsp + 40h]
        mov     r9,  qword ptr [rsp + 38h]
        mov     r8,  qword ptr [rsp + 30h]
        mov     rdx, qword ptr [rsp + 28h]
        mov     rcx, qword ptr [rsp + 20h]
        add     rsp, 88h
        mov     rax, qword ptr [g_orig_&name]
        test    rax, rax
        jz      short fail_ret
        jmp     rax
    fail_ret:
        xor     eax, eax
        ret
    Proxy_&name ENDP
ENDM

MAKE_PROXY GetFileVersionInfoA
MAKE_PROXY GetFileVersionInfoByHandle
MAKE_PROXY GetFileVersionInfoExA
MAKE_PROXY GetFileVersionInfoExW
MAKE_PROXY GetFileVersionInfoSizeA
MAKE_PROXY GetFileVersionInfoSizeExA
MAKE_PROXY GetFileVersionInfoSizeExW
MAKE_PROXY GetFileVersionInfoSizeW
MAKE_PROXY GetFileVersionInfoW
MAKE_PROXY VerFindFileA
MAKE_PROXY VerFindFileW
MAKE_PROXY VerInstallFileA
MAKE_PROXY VerInstallFileW
MAKE_PROXY VerLanguageNameA
MAKE_PROXY VerLanguageNameW
MAKE_PROXY VerQueryValueA
MAKE_PROXY VerQueryValueW

END
