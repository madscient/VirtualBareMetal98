/*
 * 試験用の IPL。割り込みの処理の途中 (EOI を出す前) に、ゲストの続きが実行されなくなる形を作る。割り込みコントローラに
 * 処理中のまま残った割り込みを、VBM98 が片付けるかを見る (tests/run_dos_tests.py の isr と hotkey)。1024 バイトの生の
 * バイナリ。どれも EOI を出さない
 *   ISRIPL.BIN  VSYNC 割り込み (IRQ2、ベクタ 0Ah) のハンドラの中で、割り込みを許可して回り続ける。より優先順位の高い
 *               割り込み (タイマ、キーボード) は入ってくる
 *   ISRHLT.BIN  同じハンドラの中で、割り込みを禁止して HLT する (HALT)。VBM98 はメニューを開く
 *   ISRRST.BIN  同じハンドラの中からリセットベクタへ飛ぶ (RESET)。2 回目の起動では、EOI を出すハンドラで VSYNC 割り込みを
 *               数える。リセットのときに片付いていなければ、2 回目には 1 つも来ない。0000:0600 に届いた数 (語)
 *   ISRFLT.BIN  タイマ割り込み (IRQ0、ベクタ 08h) のハンドラの中で、VBM98 が代行しない特権命令を実行する (FAULT)
 */
        .arch   i386
        .intel_syntax noprefix
        .code16
        .text

#define COUNT   0x0600
#define MARK    0x0604          /* リセットの前に置く印。ゲストの RAM はリセットで消えない */

        .global start
start:
        cli
        xor     ax, ax
        mov     ss, ax
        mov     sp, 0x7C00
        mov     ds, ax
#ifdef FAULT
        mov     word ptr ds:[0x08 * 4], offset handler
        mov     ds:[0x08 * 4 + 2], cs
        in      al, 0x02                /* 割り込みマスクの IRQ0 を開ける */
        and     al, 0xFE
        out     0x02, al
#else
        mov     word ptr ds:[0x0A * 4], offset handler
        mov     ds:[0x0A * 4 + 2], cs
#ifdef RESET
        mov     ds:[COUNT], ax
        cmp     word ptr ds:[MARK], 0x5AA5
        mov     ds:[MARK], ax           /* 前の実行の印が拡張メモリに残っていても、次の起動を 1 回目に見せる */
        jne     3f
        mov     word ptr ds:[0x0A * 4], offset count
3:
#endif
        in      al, 0x02                /* 割り込みマスクの IRQ2 を開ける */
        and     al, 0xFB
        out     0x02, al
        out     0x64, al                /* VSYNC 割り込みを 1 回ぶん許可する */
#endif
        sti
1:      hlt
        jmp     1b

handler:
#if defined(HALT)
        cli
2:      hlt
        jmp     2b
#elif defined(RESET)
        xor     ax, ax
        mov     ds, ax
        mov     word ptr ds:[MARK], 0x5AA5
        .byte   0xEA                    /* JMP FFFF:0000 */
        .word   0x0000, 0xFFFF
#elif defined(FAULT)
        clts                            /* 仮想 86 モードでは一般保護例外 (エラーコード 0) */
2:      jmp     2b
#else
        sti
2:      jmp     2b
#endif

#ifdef RESET
/* 数えて EOI を出し、次の 1 回を許可する。レジスタは壊さない */
count:
        push    ax
        push    ds
        xor     ax, ax
        mov     ds, ax
        inc     word ptr ds:[COUNT]
        mov     al, 0x20
        out     0x00, al
        out     0x64, al
        pop     ds
        pop     ax
        iret
#endif
        .org    1024
