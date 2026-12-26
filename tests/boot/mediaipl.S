/*
 * 媒体の入れ替えが、FDC の割り込みとしてゲストに届くかを見る IPL (試験 media)。
 * 2HD (1024 バイト/セクタ) でも 2DD (512 バイト/セクタ) でも起動するので、コードと記録を 512 バイトに収める。
 *   1. INT 12h・13h にハンドラを掛ける。元のハンドラを pushf + far call で呼んだあと、ベクタの番号と、BIOS ワーク
 *      エリアの結果領域の ST0 (1MB インタフェースの 0564h・056Ch、640KB インタフェースの 05D8h・05DAh) を記録する
 *   2. VSYNC を WAIT1 回数える。この間に試験が VM メニューからドライブの中身を変える
 *   3. INT 1Bh (センス) を 1 回呼んで、さらに VSYNC を WAIT2 回数える
 *   4. 元の INT 13h のハンドラを直接呼ぶ (実物の FDC の割り込みが来たときと同じ道。戻ってくるか)
 *   5. 記録を含む自分自身を R=2 に書き、割り込み禁止で HLT する
 * OWN を定義して組むと (MEDIAOWN.BIN)、1 のハンドラは元のハンドラを呼ばず、自分で FDC のポートに割り込みの理由を
 * 尋ねる (SENSE INTERRUPT STATUS。市販ソフトのハンドラと同じ手順。design.md §12)。記録は、ベクタの番号、ST0、
 * 結果のバイト数、「もう理由は無い」(80h) を受け取ったか。待ちは全部、回数で打ち切る
 * mode (試験がイメージに書き込むときに変える) の bit 0 が 1 なら、2 の間だけ IRQ10・11 を閉じておく。起動時から
 * 閉じている環境 (DOSBox-X) があるので、先に開けて INT 1Bh を 1 回呼び、開いている所を VBM98 に見せてから閉じる
 */
#define WAIT1   150
#define WAIT2   60
#define REC_MAX 8
        .arch   i386
        .intel_syntax noprefix
        .code16
        .text
        .global start
start:
        jmp     short main
mode:   .byte   0

main:
        cli
        xor     bx, bx
        mov     ss, bx
        mov     sp, 0x7C00
        mov     es, bx
        push    cs
        pop     ds
        cld
        mov     [rec_al], al
        mov     eax, es:[0x12 * 4]
        mov     [old12], eax
        mov     eax, es:[0x13 * 4]
        mov     [old13], eax
        mov     word ptr es:[0x12 * 4], offset new12
        mov     es:[0x12 * 4 + 2], cs
        mov     word ptr es:[0x13 * 4], offset new13
        mov     es:[0x13 * 4 + 2], cs
        in      al, 0x0A
        mov     [rec_imr], al
        in      al, 0xC8
        mov     [rec_c8], al
        test    byte ptr [mode], 1
        jz      1f
        and     al, 0xF3
        out     0x0A, al
        mov     ah, 0x04
        mov     al, [rec_al]
        int     0x1B
        in      al, 0x0A
        or      al, 0x0C
        out     0x0A, al
1:      sti

        mov     cx, WAIT1
        call    frames
        mov     al, [rec_n]
        mov     [rec_half], al
        test    byte ptr [mode], 1
        jz      1f
        in      al, 0x0A
        and     al, 0xF3
        out     0x0A, al
1:      mov     ah, 0x04
        mov     al, [rec_al]
        int     0x1B
        mov     cx, WAIT2
        call    frames

        pushf
        call    dword ptr [old13]
        mov     byte ptr [rec_back], 1
        in      al, 0xC8                /* 渡し終えたあとは、実物のポートが見えているはず */
        mov     [rec_c8 + 1], al

        /* 記録を書く: 2HD は N=3、2DD は N=2 */
        push    ds
        pop     es
        xor     bp, bp
        mov     al, [rec_al]
        mov     cx, 0x0300
        mov     bx, 1024
        test    al, 0x80
        jnz     1f
        mov     cx, 0x0200
        mov     bx, 512
1:      mov     dx, 2
        mov     ah, 0x55
        int     0x1B
        cli
        hlt

/* VSYNC (ポート 60h の bit 5) の立ち上がりを CX 回待つ。壊す: AL, CX */
frames:
1:      in      al, 0x60
        test    al, 0x20
        jnz     1b
2:      in      al, 0x60
        test    al, 0x20
        jz      2b
        loop    1b
        ret

#ifdef OWN
new12:
        push    dx
        push    ax
        mov     dx, 0xC8
        mov     al, 0x12
        jmp     1f
new13:
        push    dx
        push    ax
        mov     dx, 0x90
        mov     al, 0x13
1:      push    bx
        push    cx
        push    ds
        push    cs
        pop     ds
        mov     bl, [rec_n]
        inc     byte ptr [rec_n]
        and     bx, REC_MAX - 1
        imul    bx, bx, 5
        mov     [rec_ev + bx], al
        mov     al, 0x20
        out     0x08, al
        out     0x00, al
        call    ask                     /* AL = 理由 (ST0) */
        mov     [rec_ev + bx + 1], al
        jc      4f
3:      inc     byte ptr [rec_ev + bx + 2]      /* 結果のバイト数 */
        mov     ah, 0xD0
        call    wait
        jc      5f
        add     dx, 2
        in      al, dx
        sub     dx, 2
        cmp     byte ptr [rec_ev + bx + 2], 9
        jb      3b
5:      call    ask
        jc      4f
        cmp     al, 0x80
        jne     4f
        inc     byte ptr [rec_ev + bx + 3]
4:      add     dx, 4
        mov     al, 8
        out     dx, al
        pop     ds
        pop     cx
        pop     bx
        pop     ax
        pop     dx
        iret

/* 理由を尋ねて最初の 1 バイトを読む。出口: AL = 結果、CF = 1 なら FDC が応じない (AL は最後に見た状態) */
ask:
        mov     ah, 0x80
        call    wait
        jc      1f
        add     dx, 2
        mov     al, 8
        out     dx, al
        sub     dx, 2
        mov     ah, 0xD0
        call    wait
        jc      1f
        add     dx, 2
        in      al, dx
        sub     dx, 2
        clc
1:      ret

/* 状態のポート (DX) の RQM・DIO・CB が AH になるのを待つ。出口: CF = 1 ならならなかった。AL = 最後の値。壊す: CX */
wait:
        mov     cx, 0x1000
1:      in      al, dx
        push    ax
        and     al, 0xD0
        cmp     al, ah
        pop     ax
        je      2f
        loop    1b
        stc
        ret
2:      clc
        ret
#else
new12:
        pushf
        call    dword ptr cs:[old12]
        push    ax
        mov     al, 0x12
        jmp     1f
new13:
        pushf
        call    dword ptr cs:[old13]
        push    ax
        mov     al, 0x13
1:      push    bx
        push    ds
        push    es
        push    cs
        pop     ds
        xor     bx, bx
        mov     es, bx
        mov     bl, [rec_n]
        inc     byte ptr [rec_n]
        cmp     bl, REC_MAX
        jae     2f
        imul    bx, bx, 5
        mov     [rec_ev + bx], al
        mov     al, es:[0x564]
        mov     [rec_ev + bx + 1], al
        mov     al, es:[0x56C]
        mov     [rec_ev + bx + 2], al
        mov     al, es:[0x5D8]
        mov     [rec_ev + bx + 3], al
        mov     al, es:[0x5DA]
        mov     [rec_ev + bx + 4], al
2:      pop     es
        pop     ds
        pop     bx
        pop     ax
        iret
#endif

old12:          .long   0
old13:          .long   0

        .org    0x1C0
rec_marker:     .ascii  "VBM98FDC"
rec_al:         .byte   0
rec_imr:        .byte   0
rec_half:       .byte   0
rec_back:       .byte   0
rec_n:          .byte   0
rec_ev:         .fill   REC_MAX * 5, 1, 0
rec_c8:         .byte   0, 0
        .org    512
