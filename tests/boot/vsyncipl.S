/*
 * 試験用の IPL。VSYNC 割り込み (IRQ2、ベクタ 0Ah) を数えながら HLT で待つ。1024 バイトの生のバイナリ。
 * VM メニューを開いて閉じたあとも VSYNC 割り込みが来続けるかを見る (tests/run_dos_tests.py の vsync と hotkey)。
 * この割り込みは、ポート 64h に書くたびに 1 回だけ来る。
 *   VSYNCIPL.BIN  ハンドラの中で次の 1 回を許可する。許可した 1 回が途中で失われると、そのあとは来なくなる
 *   VSYNC1.BIN    最初に 1 回だけ許可し、ハンドラでは許可しない (ONCE)。数が 1 を超えたら、ゲストが許可していない
 *                 割り込みが届いている
 *   VSYNCL.BIN    同じく 1 回だけ許可するが、IRQ2 を閉じたまま待ち、キーが 1 つ届いたら開ける (ONCE と LATE)。開発用の
 *                 -feedkeys のキーは、メニューが閉じてゲストへ戻るときに届く。メニューが閉じる時点では割り込みの要求が
 *                 上がったまま届いていないので、そこで許可し直すと 2 回届く。開けるのを遅らせると、2 つの要求が重なって
 *                 1 回に見える
 *   VSYNCH.BIN    ハンドラの中で割り込みを許可して、次の VSYNC が始まるまで居座る (HOLD)。そのあと割り込みを禁止して、
 *                 次の 1 回を許可し、EOI を出す。次の割り込みは、さらに次の VSYNC で来る (1 枚おき)
 *   VSYNCK.BIN    同じだが、最初の 1 回だけ、キーが 2 つ届いてから 20 回目の VSYNC まで居座る (HOLD と KEYED)。
 *                 修飾キーと GRPH に続けて押したホットキーのキーが、必ずハンドラの処理中に当たる
 *
 * 0000:0600 に届いた数 (語)。LATE と HOLD では、0602 にキーの数 (バイト)。HOLD では、0603 に、ハンドラの終わりで読んだ
 * 処理中の割り込み (ISR) が IRQ2 だけでなかった数 (バイト。ハンドラの途中で誰かが先に片付けるか、読み出しの対象を
 * 変えると増える)、0608 から最初の 8 つのキーの符号
 */
        .arch   i386
        .intel_syntax noprefix
        .code16
        .text

#define COUNT   0x0600
#define KEYS    0x0602
#define BADISR  0x0603
#define CODES   0x0608

        .global start
start:
        cli
        xor     ax, ax
        mov     ss, ax
        mov     sp, 0x7C00
        mov     ds, ax
        mov     ds:[COUNT], ax
        mov     word ptr ds:[0x0A * 4], offset vsync
        mov     ds:[0x0A * 4 + 2], cs
#if defined(LATE) || defined(HOLD)
        mov     ds:[KEYS], ah
        mov     word ptr ds:[0x09 * 4], offset kbd
        mov     ds:[0x09 * 4 + 2], cs
#endif
#ifdef HOLD
        mov     ds:[BADISR], ah
        mov     ds:[CODES], ax
        mov     ds:[CODES + 2], ax
        mov     ds:[CODES + 4], ax
        mov     ds:[CODES + 6], ax
#endif
        mov     al, 0xFF
        out     0x0A, al
#ifdef LATE
        mov     al, 0xFD                /* キーボード (IRQ1) だけを開ける */
        out     0x02, al
        out     0x64, al
        sti
2:      cmp     byte ptr ds:[KEYS], 0
        je      2b
        mov     al, 0xF9
        out     0x02, al
#else
        mov     al, 0xF9                /* キーボード (IRQ1) と VSYNC (IRQ2) だけを開ける */
        out     0x02, al
        out     0x64, al
        sti
#endif
1:      hlt
        jmp     1b

#if defined(LATE) || defined(HOLD)
/* キーの数と符号を記録して EOI を出す。レジスタは壊さない */
kbd:
        push    ax
        push    bx
        push    ds
        xor     bx, bx
        mov     ds, bx
        in      al, 0x41
        mov     bl, ds:[KEYS]
#ifdef HOLD
        cmp     bl, 8
        jae     1f
        mov     ds:[bx + CODES], al
1:
#endif
        inc     bl
        mov     ds:[KEYS], bl
        mov     al, 0x20
        out     0x00, al
        pop     ds
        pop     bx
        pop     ax
        iret
#endif

/* 数えて EOI を出す。レジスタは壊さない */
vsync:
        push    ax
        push    ds
        xor     ax, ax
        mov     ds, ax
        inc     word ptr ds:[COUNT]
#ifdef HOLD
        sti
#ifdef KEYED
        cmp     word ptr ds:[COUNT], 1
        jne     2f
1:      cmp     byte ptr ds:[KEYS], 2
        jb      1b
        mov     ah, 20
#endif
2:      in      al, 0xA0                /* グラフィック GDC の状態の bit 5 (VSYNC 期間) が落ちて、また立つまで */
        test    al, 0x20
        jnz     2b
3:      in      al, 0xA0
        test    al, 0x20
        jz      3b
#ifdef KEYED
        dec     ah
        jg      2b
#endif
        cli
        mov     al, 0x0B                /* 読み出しの対象を ISR にしてから、スレーブに EOI を出す (スレーブは処理中でない) */
        out     0x00, al
        mov     al, 0x20
        out     0x08, al
        in      al, 0x00
        cmp     al, 0x04
        je      4f
        inc     byte ptr ds:[BADISR]
4:      mov     al, 0x0A
        out     0x00, al
        out     0x64, al
        mov     al, 0x20
        out     0x00, al
#else
        mov     al, 0x20
        out     0x00, al
#ifndef ONCE
        out     0x64, al
#endif
#endif
        pop     ds
        pop     ax
        iret

        .org    1024
