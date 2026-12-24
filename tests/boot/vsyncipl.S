/*
 * 試験用の IPL。VSYNC 割り込み (IRQ2、ベクタ 0Ah) を数えながら HLT で待つ。1024 バイトの生のバイナリ。
 * VM メニューを開いて閉じたあとも VSYNC 割り込みが来続けるかを見る (tests/run_dos_tests.py の vsync)。
 * この割り込みは、ポート 64h に書くたびに 1 回だけ来る。
 *   VSYNCIPL.BIN  ハンドラの中で次の 1 回を許可する。許可した 1 回が途中で失われると、そのあとは来なくなる
 *   VSYNC1.BIN    最初に 1 回だけ許可し、ハンドラでは許可しない (ONCE)。数が 1 を超えたら、ゲストが許可していない
 *                 割り込みが届いている
 *   VSYNCL.BIN    同じく 1 回だけ許可するが、IRQ2 を閉じたまま待ち、キーが 1 つ届いたら開ける (ONCE と LATE)。開発用の
 *                 -feedkeys のキーは、メニューが閉じてゲストへ戻るときに届く。メニューが閉じる時点では割り込みの要求が
 *                 上がったまま届いていないので、そこで許可し直すと 2 回届く。開けるのを遅らせると、2 つの要求が重なって
 *                 1 回に見える
 *
 * 0000:0600 に届いた数 (語)
 */
        .arch   i386
        .intel_syntax noprefix
        .code16
        .text

#define COUNT   0x0600
#define KEYS    0x0602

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
        mov     al, 0xFF
        out     0x0A, al
#ifdef LATE
        mov     ds:[KEYS], ah
        mov     word ptr ds:[0x09 * 4], offset kbd
        mov     ds:[0x09 * 4 + 2], cs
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

#ifdef LATE
/* キーの数だけを数えて EOI を出す。レジスタは壊さない */
kbd:
        push    ax
        push    ds
        xor     ax, ax
        mov     ds, ax
        in      al, 0x41
        inc     byte ptr ds:[KEYS]
        mov     al, 0x20
        out     0x00, al
        pop     ds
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
        mov     al, 0x20
        out     0x00, al
#ifndef ONCE
        out     0x64, al
#endif
        pop     ds
        pop     ax
        iret

        .org    1024
