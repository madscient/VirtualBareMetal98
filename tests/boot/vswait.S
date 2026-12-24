/*
 * 試験用の常駐プログラム (VSWAIT.COM)。INT 18h の AH = 0Ah (CRT モードの設定) と 0Eh (表示領域の設定) を、VSYNC 割り込み
 * を 1 回使って待つ形にする。実機の BIOS がこの形で (design.md §12)、エミュレータの内蔵の BIOS は待たないので、ホストが
 * 画面を設定するとゲストの許可した VSYNC 割り込みが失われる、という実機の条件を作るのに使う
 * (tests/run_dos_tests.py の vsync)。VBM98 を走らせる前に 1 回実行する。
 *
 * 待ち方: ベクタ 0Ah を自分のハンドラに替え、IRQ2 を開け、割り込みを許可してから (保留されていた要求はここで受ける)
 * ポート 64h に書き、割り込みが来たらベクタとマスクを戻す。元のハンドラには渡さず、64h も書き直さない。
 *
 * 引数に R を付けて実行すると、常駐せずに、常駐しているほうが待った回数を「VSWAIT waits=<16 進 4 桁>」で出す
 * (常駐していなければ「VSWAIT not resident」)。
 * COM 形式 (100h から)。常駐部分は resident_end まで
 */
        .arch   i386
        .intel_syntax noprefix
        .code16
        .text
        .global start
start:
        jmp     main

old18:  .word   0, 0
old0a:  .word   0, 0
waits:  .word   0
came:   .byte   0

/* INT 18h。元のハンドラを済ませてから待つ。元のハンドラが返したレジスタは壊さない */
new18:
        cmp     ah, 0x0A
        je      1f
        cmp     ah, 0x0E
        je      1f
        jmp     dword ptr cs:[old18]
1:
        pushf
        call    dword ptr cs:[old18]
        push    ax
        push    ds
        push    es
        xor     ax, ax
        mov     es, ax
        push    cs
        pop     ds
        cli
        mov     ax, es:[0x0A * 4]
        mov     [old0a], ax
        mov     ax, es:[0x0A * 4 + 2]
        mov     [old0a + 2], ax
        mov     byte ptr [came], 0
        mov     word ptr es:[0x0A * 4], offset new0a
        mov     es:[0x0A * 4 + 2], cs
        in      al, 0x02
        push    ax
        and     al, 0xFB
        out     0x02, al
        sti
        nop
        out     0x64, al
2:      cmp     byte ptr [came], 0
        je      2b
        cli
        pop     ax
        out     0x02, al
        mov     ax, [old0a]
        mov     es:[0x0A * 4], ax
        mov     ax, [old0a + 2]
        mov     es:[0x0A * 4 + 2], ax
        inc     word ptr [waits]
        pop     es
        pop     ds
        pop     ax
        iret

/* 待っている間の VSYNC 割り込み。印を付けて EOI を出すだけ */
new0a:
        push    ax
        mov     byte ptr cs:[came], 1
        mov     al, 0x20
        out     0x00, al
        pop     ax
        iret

resident_end:

main:
        cld
        xor     ax, ax
        mov     es, ax
        mov     si, 0x81                /* コマンド行の最初の空白でない文字 */
1:      lodsb
        cmp     al, 0x20
        je      1b
        and     al, 0xDF
        cmp     al, 0x52                /* R */
        je      report
        mov     ax, es:[0x18 * 4]
        mov     [old18], ax
        mov     ax, es:[0x18 * 4 + 2]
        mov     [old18 + 2], ax
        cli
        mov     word ptr es:[0x18 * 4], offset new18
        mov     es:[0x18 * 4 + 2], cs
        sti
        mov     dx, offset resident_end
        int     0x27

report:
        mov     dx, offset msg_none
        cmp     word ptr es:[0x18 * 4], offset new18
        jne     3f
        mov     ax, es:[0x18 * 4 + 2]
        mov     es, ax
        mov     bx, es:[waits]
        mov     di, offset digits
        mov     cx, 4
2:      rol     bx, 4
        mov     al, bl
        and     al, 0x0F
        add     al, 0x30
        cmp     al, 0x3A
        jb      4f
        add     al, 7
4:      mov     [di], al
        inc     di
        loop    2b
        mov     dx, offset msg_waits
3:      mov     ah, 0x09
        int     0x21
        mov     ax, 0x4C00
        int     0x21

msg_none:       .ascii  "VSWAIT not resident\r\n$"
msg_waits:      .ascii  "VSWAIT waits="
digits:         .ascii  "0000\r\n$"
