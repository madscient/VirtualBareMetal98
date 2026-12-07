/*
 * 試験用の IPL (WRAPIPL.BIN)。ゲストの番地が 1MB で折り返すかを見る (tests/run_dos_tests.py の wrap、design.md §3)。
 * PC-9801VM の V30 には A20 が無く、FFFF:0010 以上は 0000:0000 からに当たる。
 * 0 番ページ (0000:0700) と 8 番ページ (0000:8000) に印を置き、FFFF:0710・FFFF:8010 から読んで 0000:0600 に記録する。
 * 読めた値が印と一致したページだけ、FFFF 側から 1 バイト書いて 0000 側で読み返す。折り返していないときに書くと
 * ホストのメモリ (HMA) を壊すので、書かない。記録したら割り込みを禁止して止まる。1024 バイトの生のバイナリ。
 *
 * 0000:0600〜0603 = FFFF:0710 から読んだ 4 バイト (印は A5 5A C3 3C)、0604〜0607 = FFFF:8010 から (印は 11 22 33 44)、
 * 0608 = FFFF:0714 に 96h を書いて 0000:0704 から読んだ値、0609 = FFFF:8014 に 69h を書いて 0000:8004 から読んだ値
 * (書かなかったほうは EEh のまま)
 */
        .arch   i386
        .intel_syntax noprefix
        .code16
        .text
        .global start
start:
        cli
        xor     ax, ax
        mov     ss, ax
        mov     sp, 0x7C00
        mov     ds, ax
        mov     ax, 0xFFFF
        mov     es, ax
        mov     dword ptr ds:[0x0700], 0x3CC35AA5
        mov     byte ptr ds:[0x0704], 0
        mov     dword ptr ds:[0x8000], 0x44332211
        mov     byte ptr ds:[0x8004], 0
        mov     eax, es:[0x0710]
        mov     ds:[0x0600], eax
        mov     eax, es:[0x8010]
        mov     ds:[0x0604], eax
        mov     word ptr ds:[0x0608], 0xEEEE
        cmp     dword ptr ds:[0x0600], 0x3CC35AA5
        jne     1f
        mov     byte ptr es:[0x0714], 0x96
        mov     al, ds:[0x0704]
        mov     ds:[0x0608], al
1:      cmp     dword ptr ds:[0x0604], 0x44332211
        jne     2f
        mov     byte ptr es:[0x8014], 0x69
        mov     al, ds:[0x8004]
        mov     ds:[0x0609], al
2:      hlt
        .org    1024
