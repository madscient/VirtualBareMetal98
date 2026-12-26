/* VBM98 のうち ring 0 で呼ばれる部分。制約は src/mon/mon_r0.c の先頭を参照 */
#include "vbm.h"

/* PC-98 の割り込みコントローラ (記憶による。design.md §12) */
#define PIC_M_CMD 0x00
#define PIC_M_IMR 0x02
#define PIC_S_CMD 0x08
#define PIC_EOI   0x20
#define IRQ_FIRST 0x08
#define IRQ_SLAVE 0x10
#define IRQ_LAST  0x17

u16 vec_hits[HOOK_VEC_MAX];
u8 fdc_given;
u16 fdc_rom[2][2];
u16 fdc_passed;
u8 fdc_ask, fdc_pend, fdc_st0, fdc_left;
u16 fdc_port;
static u8 fdc_res[2];       /* 後ろから順に読ませる */
u16 irq_hits[16];
struct evlog evlog[EVLOG_SIZE];
u16 evlog_n;
u32 stop_after_irqs;
static u32 irq_count;
static u8 in_halt_wake;
struct iolog iolog[IOLOG_SIZE];
u16 iolog_n;

static void log_io(u8 dir, u16 port, u8 size, u16 val)
{
    struct iolog *e = &iolog[iolog_n % IOLOG_SIZE];

    e->port = port;
    e->val = val;
    e->dir = dir;
    e->size = size;
    e->tick = (u16)irq_count;
    e->seq = evlog_n;
    iolog_n++;
}

static void log_ev(u8 vec, u8 kind, const struct mon_vframe *f, u16 ax)
{
    struct evlog *e = &evlog[evlog_n % EVLOG_SIZE];

    e->vec = vec;
    e->kind = kind;
    e->cs = (u16)f->cs;
    e->ip = (u16)f->eip;
    e->ax = ax;
    evlog_n++;
}

static void eoi(u8 vec)
{
    if (vec >= IRQ_SLAVE)
        mon_out8(PIC_S_CMD, PIC_EOI);
    mon_out8(PIC_M_CMD, PIC_EOI);
}

/* IRET と同じに、ゲストのスタックから戻り先と FLAGS を取ってフレームに戻す */
static void pop_iret(struct mon_vframe *f)
{
    u16 ss = (u16)f->ss;
    u16 sp = (u16)f->esp;

    f->eip = mon_peek16(mon_lin(ss, sp));
    f->cs = mon_peek16(mon_lin(ss, (u16)(sp + 2)));
    f->eflags = (f->eflags & 0xFFFF0000UL) | mon_peek16(mon_lin(ss, (u16)(sp + 4)));
    f->esp = (f->esp & 0xFFFF0000UL) | (u16)(sp + 6);
}

/* キーボード (8251: データ 41h・状態 43h) と PC-98 のスキャンコード */
#define KBD_DATA  0x41
#define KBD_STAT  0x43
#define KBD_RXRDY 0x02
#define SC_BREAK  0x80
#define SC_GRPH   0x73
#define SC_STOP   0x60
#define SC_DEL    0x39
#define SC_HELP   0x3F
#define SC_PAD0   0x4E
#define SC_PAD1   0x4A
#define SC_COPY   0x61

static u8 kbd_mod, kbd_grph;    /* 押されている修飾キー (kbd_mod_sc と GRPH) */
u8 kbd_mod_sc = HOTKEY_MOD_CTRL;
static u8 prog_i, prog_k;
u8 kbd_pending;                 /* ゲストがまだ読んでいないスキャンコードがある (ホストの注入でも使う。vbm.h) */
u8 kbd_code;
u8 kbd_stop_alt, kbd_shot_alt;
u8 kbd_hot;
u16 hot_wait, hot_isr;
static u8 hot_real;             /* 待っているのは実物のキーで押したホットキー (抜けるときに kbd_hot に入れる) */
static u8 hot_sel[2];           /* ゲストが選んでいる、8259 の読み出しの対象 (OCW3 の値。マスタ、スレーブ) */
static u8 hot_trap, hot_was[2]; /* ポート 00h と 08h をトラップしてあるか。する前の状態 (マスタ、スレーブ) */
/* 0 = なし、1 = 次のハードウェア割り込みで戻り先を差し替える (vbm.h)、2 = 差し替えてあって、戻ってくるのを待っている */
u8 kbd_feed_wait;
u8 kbd_wr_last[2][KBD_WR_KEEP];
u16 kbd_wr_n[2];
u8 kbd_rx_last[KBD_WR_KEEP];
u16 kbd_rx_n;
u8 kbd_cmd = KBD_CMD_READY;
u8 kbd_cmd_mode;
u16 kbd_ack_n;
u8 kbd_rel_bytes, kbd_rel_left, kbd_rel_stat;
u16 kbd_rel_frames;
static u16 feed_ip, feed_cs;    /* 差し替えたハンドラの、本来の戻り先 */
u8 prog_on;
u8 dev_tick, guest_imr0;
u32 dev_shot_at[2], dev_menu_at, dev_log_every;
static u32 log_count;           /* 心拍までの刻みの数え上げ */
static u8 dev_shot_i;           /* 次に使う dev_shot_at の添字 */
u8 vid_pal[4];
u8 vid_color16, vid_anapal[16 * 3];
u8 vid_gdisp, vid_tdisp;
u8 vid_glr = VID_GLR_NONE;
u8 vid_mode68;
struct vid_text vid_text;
u8 vid_vsync;
static u8 glr_wait;             /* グラフィック GDC に CSRFORM が書かれ、最初のパラメータを待っている */
static u8 glr_was;              /* 待つ前に、ポート A0h をトラップしていたか */
u8 shot_wait, shot_max, shot_clean;
static u8 vid_anaidx;           /* アナログパレットで次に書かれる番号 (A8h) */
u8 dip_on, dip_sw[3];
u8 dip_gdc25;
u8 v30_on;
u16 hook_seg = HOOK_SEG_FALLBACK;
u16 iotrap_guest[IOTRAP_MAX], iotrap_host[IOTRAP_MAX];
u8 iotrap_n;

/* -iotrap: ゲストのポート番号をホストのポート番号に読み替える。表にないものはそのまま */
static u16 iotrap_map(u16 port)
{
    u8 i;

    for (i = 0; i < iotrap_n; i++)
        if (iotrap_guest[i] == port)
            return iotrap_host[i];
    return port;
}

/*
 * DIP スイッチの読み出しポートの代行 (design.md §15。ビットの割り当ては参考実装から)。
 * 31h は SW2 の 8 ビットそのもの。33h は bit 3 だけが SW1-1 (ON で 1)、他は RS-232C とカレンダ時計の実物。
 * 42h は bit 4 が SW1-3、bit 3 が SW1-8 (どちらも OFF で 1)、bit 1 が SW3-8 (OFF = V30 で 1)、他は実物
 */
static u16 dip_port(u16 port, u16 real)
{
    if (port == 0x31)
        return dip_sw[1];
    if (port == 0x33)
        return (u16)((real & 0xFFF7) | ((dip_sw[0] & 0x01) ? 0 : 0x08));
    if (port == 0x42)
        return (u16)((real & 0xFFE5) | ((dip_sw[0] & 0x04) ? 0x10 : 0) |
                     ((dip_sw[0] & 0x80) ? 0x08 : 0) | ((dip_sw[2] & 0x80) ? 0x02 : 0));
    return real;
}

/* 進み具合の表示 (vbm.h) の 1 桁を進める。ゲストから見えるテキスト VRAM に直接書く */
static void prog_spin(u8 col, u8 *n)
{
    u32 at = 0xA0000UL + (u16)(col * 2);

    *n = (u8)((*n + 1) % 10);
    mon_poke16(at, (u16)(0x30 + *n));
    mon_poke16(at + 0x2000, 0x00E1);
}

static void kbd_rx_note(u8 sc)
{
    kbd_rx_last[kbd_rx_n & (KBD_WR_KEEP - 1)] = sc;
    kbd_rx_n++;
}

/*
 * ゲストのハンドラへ渡さずにここで読み捨てたスキャンコードの後始末。実機の BIOS のキーボード割り込みは、1 つ受ける
 * たびに 8251 のコマンドのポートへ 16h を書く。読むだけでこれを書かないでいると、キーボードが送信を止めたままに
 * なる (design.md §12。実機の報告: PC-9821Ap2)。ゲストが最後に書いたコマンド (vbm.h の kbd_cmd) を書き直す。
 * 8251 が内部リセットのあとでモード指定を待っている間は書かない (書いた値がモード指定として取られる)
 */
static void kbd_ack(void)
{
    if (kbd_cmd_mode)
        return;
    mon_out8(KBD_STAT, kbd_cmd);
    if (kbd_ack_n != 0xFFFF)
        kbd_ack_n++;
}

/*
 * 受信の割り込みが来てから、データのポートを読むまでの間を空ける。キーボードへの RDY# (送ってよい) は、8251 の
 * RxRDY に従う: 受信したデータを本体が読むまでが「待て」で、読むと「送ってよい」に戻る (design.md §12。資料)。
 * 受信の直後に読むと「待て」の時間が数 µs しかなく、実機でそのあとキーボードが止まった。キーボードがこの短い
 * 「待て」を見落とすのだと見ている (推測)。グラフィック GDC の状態のポートを読んで時間をつぶす (どの機種にもあり、
 * 読んでも状態が変わらない。1 回 0.5〜3µs と見て、0.1〜0.8ms。未計測)。待たせている間は次の符号が来ないので、
 * 長くても取りこぼさない
 */
#define KBD_READ_DELAY 256

static void kbd_read_delay(void)
{
    u16 i;

    for (i = 0; i < KBD_READ_DELAY; i++)
        mon_in8(0xA0);
}

/*
 * ホットキーを拾ったら、修飾キー (CTRL か SHIFT)・GRPH・そのキーが全部離されるまでここで待つ (離した符号をここで読み捨てる)。
 * 待たずにホストへ戻ると、押した符号はゲストに、離した符号だけがホストに届く。ホストの BIOS によっては、押して
 * いないキーが離されるとシフト状態が反転したままになる (実機の報告: PC-9801RA2。design.md §9)。
 * 離した符号は、キーボード割り込みとして受けてから読む: 割り込みマスクをキーボード (IR1) だけ開けた形にして、
 * 割り込みを一瞬ずつ許可する (mon_irq_window)。状態のポートを見張って受信の直後に読む形 (ポーリング) にすると、
 * 実機でそのあとキーボードが止まった (design.md §12。PC-9821Ap2)。割り込みで受けて読んだ符号 (ホットキーのキー
 * 自体) のあとは止まっていないので、同じ受け方にそろえる。ほかの割り込みは、閉じている間は要求が残り、マスクを
 * 戻したあとで届く。
 * 押し続けられても固まらないよう、VSYNC (A0h の bit 5) を約 3 秒ぶん数えたら打ち切る。VSYNC が来ない場合に
 * 備えて回数でも打ち切る
 */
static void kbd_wait_release(u8 key)
{
    u8 down = 1, vs = 0, v, sc, k, bytes = 0, imr;
    u16 frames = 0, vec;
    u32 n = 0;

    imr = mon_in8(PIC_M_IMR);
    mon_out8(PIC_M_IMR, (u8)~0x02);
    while ((kbd_mod || kbd_grph || down) && frames < 170 && n < 3000000UL) {
        n++;
        vec = mon_irq_window();
        if (vec == IRQ_FIRST + 1) {
            kbd_read_delay();
            sc = mon_in8(KBD_DATA);
            if (bytes != 0xFF)
                bytes++;
            kbd_rx_note(sc);
            kbd_ack();
            eoi(IRQ_FIRST + 1);
            k = (u8)(sc & 0x7F);
            if (k == kbd_mod_sc)
                kbd_mod = (u8)!(sc & SC_BREAK);
            else if (k == SC_GRPH)
                kbd_grph = (u8)!(sc & SC_BREAK);
            else if (k == key)
                down = (u8)!(sc & SC_BREAK);
        }
        v = (u8)(mon_in8(0xA0) & 0x20);
        if (v && !vs)
            frames++;
        vs = v;
    }
    mon_out8(PIC_M_IMR, imr);
    kbd_rel_bytes = bytes;
    kbd_rel_frames = frames;
    kbd_rel_left = (u8)((kbd_mod ? 1 : 0) | (kbd_grph ? 2 : 0) | (down ? 4 : 0));
    kbd_rel_stat = mon_in8(KBD_STAT);
}

/*
 * スキャンコードを 1 つ見て、修飾キー (kbd_mod_sc) と GRPH の押下状態を追う。その 2 つを押したままホットキーのキーが押されたら
 * X_HOTKEY_* を、そうでなければ 0 を返す。ポートには触らないので、ホスト世界で控えたキー (vbm98.c の feed_keys) に
 * ついても同じものを呼ぶ (そこで押された修飾キーを見落とすと、ホットキーが効かなくなる)
 */
u16 kbd_note(u8 sc)
{
    u8 key = (u8)(sc & ~SC_BREAK);

    if (key == kbd_mod_sc)
        kbd_mod = (u8)!(sc & SC_BREAK);
    else if (key == SC_GRPH)
        kbd_grph = (u8)!(sc & SC_BREAK);
    else if (kbd_mod && kbd_grph && !(sc & SC_BREAK))
        return (key == SC_STOP || (kbd_stop_alt && key == kbd_stop_alt)) ? X_HOTKEY_STOP :
               (key == SC_COPY || (kbd_shot_alt && key == kbd_shot_alt)) ? X_HOTKEY_SHOT :
               key == SC_DEL ? X_HOTKEY_RESET : key == SC_HELP ? X_HOTKEY_MENU :
               key == SC_PAD0 ? X_HOTKEY_FDD0 : key == SC_PAD1 ? X_HOTKEY_FDD1 : 0;
    return 0;
}

/*
 * キーボード割り込み。ホットキーを見るためにスキャンコードをここで読んでしまうので、ゲストには
 * ポート 41h/43h のトラップで同じ値を見せる (mon_on_in)。ホットキーならゲストに渡さず、その X_HOTKEY_* を返す。
 * 0 を返したらゲストへ反射する
 */
static u16 kbd_irq(void)
{
    u8 sc = mon_in8(KBD_DATA);
    u16 x = kbd_note(sc);

    kbd_rx_note(sc);

    if (x) {
        kbd_ack();
        eoi(IRQ_FIRST + 1);
        kbd_wait_release((u8)(sc & ~SC_BREAK));
        return x;
    }
    kbd_code = sc;
    kbd_pending = 1;
    return 0;
}

/* 8259 の処理中の割り込み (ISR) を読み、読み出しの対象を sel に戻す */
static u8 pic_isr(u8 cmd, u8 sel)
{
    u8 v;

    mon_out8(cmd, 0x0B);
    v = mon_in8(cmd);
    mon_out8(cmd, sel);
    return v;
}

static void hot_end(void)
{
    hot_wait = 0;
    if (hot_trap) {
        mon_trap_port_r0(PIC_M_CMD, hot_was[0]);
        mon_trap_port_r0(PIC_S_CMD, hot_was[1]);
        hot_trap = 0;
    }
}

/*
 * ホットキー x で抜けてよいか。処理中の割り込みが無ければ x を返す。あれば 0 を返し、ゲストに続きを実行させて、
 * 割り込みのハンドラが EOI を出すのを待つ (vbm.h の hot_wait)。待つ間だけ、EOI のポート (マスタ 00h、スレーブ 08h) を
 * トラップする。待っている間にもう一度来たら、終わらないハンドラと見て、処理中のままでも x を返す (残りはホスト側が
 * 片付ける)。リセットは、ゲストが続きを実行しないので待たない。
 * 8259 の読み出しの対象は読み出せない。待ち始めは、起動時の値 (IRR。0Ah) と見ておく
 */
static u16 hot_leave(u16 x, u8 real)
{
    u8 m, s;

    if (x != X_HOTKEY_RESET && !hot_wait) {
        hot_sel[0] = hot_sel[1] = 0x0A;
        m = pic_isr(PIC_M_CMD, hot_sel[0]);
        s = pic_isr(PIC_S_CMD, hot_sel[1]);
        if (m | s) {
            hot_isr = (u16)(((u16)m << 8) | s);
            hot_wait = x;
            hot_real = real;
            if (!hot_trap) {
                hot_was[0] = mon_trap_port_r0(PIC_M_CMD, 1);
                hot_was[1] = mon_trap_port_r0(PIC_S_CMD, 1);
                hot_trap = 1;
            }
            return 0;
        }
    }
    hot_end();
    kbd_hot = real;
    return x;
}

/* EOI が出たあとに呼ぶ。待っているホットキーがあり、処理中の割り込みが無くなっていれば、それを返す */
static u16 hot_poll(void)
{
    u16 x = hot_wait;

    if (!x || pic_isr(PIC_M_CMD, hot_sel[0]) || pic_isr(PIC_S_CMD, hot_sel[1]))
        return 0;
    hot_end();
    kbd_hot = hot_real;
    return x;
}

/*
 * 開発用の時機 (-stopafter / -shotat / -menuat) を測る物差し。-tick のときはタイマ割り込み (IRQ0、約 10ms) の回数、
 * そうでなければ全部のハードウェア割り込みの回数。-tick で他の割り込みを数えないのは、マウスなどの割り込みを
 * 開けたまま起動するホスト (DOSBox-X の PC-98 など) で、同じ数でも経過時間が変わってしまうため
 */
static u32 tick_count;

static u32 dev_now(void)
{
    return dev_tick ? tick_count : irq_count;
}

/* 持ち越したスクリーンショットを待つ間、ゲストへ渡した割り込みを数える。待ちきったら 1 (vbm.h の shot_wait) */
static u8 shot_tick(void)
{
    if (!shot_wait)
        return 0;
    shot_max--;
    if (--shot_wait && shot_max)
        return 0;
    shot_wait = 0;
    return 1;
}

u16 mon_on_int(u8 vec, struct mon_vframe *f, struct mon_gregs *r)
{
    u16 x;

    (void)r;
    if (vec >= IRQ_FIRST && vec <= IRQ_LAST) {
        log_ev(vec, in_halt_wake ? EV_HALTWAKE : EV_IRQ, f, (u16)r->eax);
        in_halt_wake = 0;
        irq_count++;
        if (vec == IRQ_FIRST)
            tick_count++;
        if (irq_hits[vec - IRQ_FIRST] != 0xFFFF)
            irq_hits[vec - IRQ_FIRST]++;
        if (prog_on)
            prog_spin(vec == IRQ_FIRST + 1 ? PROG_COL_K : PROG_COL_I, vec == IRQ_FIRST + 1 ? &prog_k : &prog_i);
        if (stop_after_irqs && dev_now() >= stop_after_irqs) {
            /* 取り込んだ割り込みをゲストへは渡さずに止めるので、EOI だけ出しておく */
            eoi(vec);
            return X_STOP;
        }
        if (vec == IRQ_FIRST + 1) {
            x = kbd_irq();
            if (x)
                return hot_leave(x, 1);
        }
        if (vec == IRQ_FIRST && dev_tick && guest_imr0) {
            /* ゲストは IRQ0 を閉じているつもりなので渡さない。数えるだけ */
            eoi(vec);
            if (dev_shot_i < 2 && dev_shot_at[dev_shot_i] && dev_now() >= dev_shot_at[dev_shot_i]) {
                dev_shot_i++;
                return X_HOTKEY_SHOT;
            }
            if (dev_menu_at && dev_now() >= dev_menu_at) {
                dev_menu_at = 0;
                return hot_leave(X_HOTKEY_MENU, 0);
            }
            if (dev_log_every && ++log_count >= dev_log_every) {
                log_count = 0;
                return X_LOGTICK;
            }
            if (shot_tick())
                return X_HOTKEY_SHOT;
            return 0;
        }
    } else {
        log_ev(vec, EV_SOFT, f, (u16)r->eax);
    }
    if (vec == IRQ_FIRST + 2)
        vid_vsync = 0;
    mon_reflect(vec, f);
    /*
     * 控えたキーが渡せずに残っている: いま渡したハードウェア割り込みのハンドラの戻り先を、横取り印 (HOOK_FEED) に
     * 差し替える。ゲストのスタックの先頭には、反射が積んだ IP・CS・FLAGS がある。本来の戻り先は feed_ip・feed_cs に控える
     */
    if (kbd_feed_wait == 1 && vec >= IRQ_FIRST && vec <= IRQ_LAST) {
        u16 ss = (u16)f->ss, sp = (u16)f->esp;

        feed_ip = mon_peek16(mon_lin(ss, sp));
        feed_cs = mon_peek16(mon_lin(ss, (u16)(sp + 2)));
        mon_poke16(mon_lin(ss, sp), HOOK_FEED_OFF);
        mon_poke16(mon_lin(ss, (u16)(sp + 2)), HOOK_PAGE_SEG);
        kbd_feed_wait = 2;
    }
    /* 持ち越したスクリーンショットを待ちきった。反射は済んでいるので、戻ればハンドラが動く */
    if (shot_tick())
        return X_HOTKEY_SHOT;
    /* 開発用 (-shotat): ゲストが IRQ0 を開けていて渡す場合も、刻みが達したら撮る (上の渡さない場合と同じ) */
    if (vec == IRQ_FIRST && dev_shot_i < 2 && dev_shot_at[dev_shot_i] && dev_now() >= dev_shot_at[dev_shot_i]) {
        dev_shot_i++;
        return X_HOTKEY_SHOT;
    }
    if (dev_menu_at && vec >= IRQ_FIRST && vec <= IRQ_LAST && dev_now() >= dev_menu_at) {
        /* 開発用: 割り込みを渡した直後なので必ず処理中で、このハンドラが EOI を出した所でメニューへ抜ける */
        dev_menu_at = 0;
        return hot_leave(X_HOTKEY_MENU, 0);
    }
    return 0;
}

/* ゲストがベクタ vec に自前のハンドラを持つか (こちらが差し替えた横取り印や空のベクタでない) */
static int guest_handles(u8 vec)
{
    u16 seg = mon_peek16((u16)(vec * 4 + 2)), off = mon_peek16((u16)(vec * 4));

    return seg != HOOK_PAGE_SEG && (seg | off) != 0;
}

/*
 * 例外。-v30 では V30 固有の命令 (未定義命令例外か、エラーコード 0 の一般保護例外として届く) を代行する (§14)。
 * 代行できないゼロ除算と未定義命令は、ゲストが自前のハンドラを持っていれば INT 0 / INT 6 として反射する
 * (V30 のゼロ除算は戻り番地が命令の次なので、-v30 では命令の長さぶん IP を進める)。持っていなければ止めて報告する
 */
u8 fault_vec;
u16 fault_err;
u8 fault_code[FAULT_BYTES];

/* 開発用の報告 (vbm98.c の終了時の表示): 代行した V30 の命令と、ゲストへ反射した例外の数と、最初の 1 件の場所 */
u16 v30_emul_n;
u32 v30_emul_first;
u8 v30_emul_op[4];
u16 fault_refl_n[2];
u32 fault_refl_first[2];
u16 rdtsc_rom_n;

u16 mon_on_fault(u8 vec, u32 err, struct mon_vframe *f, struct mon_gregs *r)
{
    u16 len, i;
    u32 at = mon_lin((u16)f->cs, (u16)f->eip);
    u32 csip = ((u32)(u16)f->cs << 16) | (u16)f->eip;
    u32 tsc[2];

    /*
     * CR4 の TSD を立てている間は、ホストの BIOS がゲストの世界で RDTSC を実行しても一般保護例外になる。ゲストの
     * プログラムはメモリ (A0000h 未満) にしか置かれないので、A0000h 以上の 0F 31 は V30 の INS ではなく RDTSC として
     * 実行する。PC-98 の BIOS が RDTSC を使うかどうかは分かっていない (design.md §14)
     */
    if (mon_cr4_set && vec == 13 && err == 0 && at >= 0xA0000UL && mon_peek8(at) == 0x0F && mon_peek8(at + 1) == 0x31) {
        mon_rdtsc(tsc);
        r->eax = tsc[0];
        r->edx = tsc[1];
        f->eip = (f->eip & 0xFFFF0000UL) | (u16)((u16)f->eip + 2);
        if (rdtsc_rom_n != 0xFFFF)
            rdtsc_rom_n++;
        return 0;
    }
    if (v30_on && (vec == 6 || (vec == 13 && err == 0)) && mon_v30_emulate(f, r)) {
        if (!v30_emul_n) {
            v30_emul_first = csip;
            for (i = 0; i < 4; i++)
                v30_emul_op[i] = mon_peek8(at + i);
        }
        if (v30_emul_n != 0xFFFF)
            v30_emul_n++;
        return 0;
    }
    if ((vec == 0 || vec == 6) && guest_handles(vec)) {
        if (!fault_refl_n[vec ? 1 : 0])
            fault_refl_first[vec ? 1 : 0] = csip;
        if (fault_refl_n[vec ? 1 : 0] != 0xFFFF)
            fault_refl_n[vec ? 1 : 0]++;
        if (vec == 0 && v30_on && (len = mon_v30_div_len(f)) != 0)
            f->eip = (f->eip & 0xFFFF0000UL) | (u16)((u16)f->eip + len);
        mon_reflect(vec, f);
        return 0;
    }
    log_ev(vec, EV_FAULT_EV, f, (u16)r->eax);
    fault_vec = vec;
    fault_err = (u16)err;
    for (i = 0; i < FAULT_BYTES; i++)
        fault_code[i] = mon_peek8(mon_lin((u16)f->cs, (u16)((u16)f->eip - FAULT_BEFORE + i)));
    return X_FAULT;
}

/*
 * 仮想の DMA コントローラ (vbm.h、design.md §20)。ポートの割り当て (出典は design.md §12):
 *   01h + 4n: チャネル n の番地、03h + 4n: 長さ (どちらも下位・上位の順に 2 回)
 *   11h: 書き込みはコマンド、読み出しはステータス    13h: 要求レジスタ
 *   15h: マスクを 1 チャネルずつ (bit 2 が 1 で閉じる)   17h: モード (bit 1-0 がチャネル)
 *   19h: 上位・下位の切替を戻す   1Bh: 初期化 (全チャネルを閉じる)   1Dh: 全チャネルを開ける   1Fh: マスクを一括で
 *   27h・21h・23h・25h: チャネル 0・1・2・3 のバンク    29h: バンクの繰り上がりの設定
 *   0E05h + 2n: チャネル n の拡張バンク
 * 扱ったら 1 を返す。実物の番地・長さは読むと進んだ値を返すが、ここでは転送が起きないので書いた値のまま返す
 */
struct vdma vdma;
u8 vdma_opened;

static u8 dma_reg(u16 port, u8 **bank)
{
    static const u8 bank_ch[4] = { 1, 2, 3, 0 };

    if (port >= 0x21 && port <= 0x27 && (port & 1)) {
        *bank = &vdma.bank[bank_ch[(port - 0x21) >> 1]];
        return 1;
    }
    if (port >= 0x0E05 && port <= 0x0E0B && (port & 1)) {
        *bank = &vdma.xbank[(port - 0x0E05) >> 1];
        return 1;
    }
    return 0;
}

static u8 dma_out(u16 port, u8 v)
{
    u8 was = vdma.mask;
    u8 *bank;

    if (port >= 0x01 && port <= 0x0F && (port & 1)) {
        u8 ch = (u8)((port >> 2) & 3);
        u16 *reg = (port & 2) ? &vdma.count[ch] : &vdma.addr[ch];

        *reg = vdma.ff ? (u16)((*reg & 0x00FF) | ((u16)v << 8)) : (u16)((*reg & 0xFF00) | v);
        vdma.ff ^= 1;
        return 1;
    }
    if (dma_reg(port, &bank)) {
        *bank = v;
        return 1;
    }
    switch (port) {
    case 0x11: vdma.cmd = v; break;
    case 0x13: break;
    case 0x15:
        if (v & 4)
            vdma.mask |= (u8)(1 << (v & 3));
        else
            vdma.mask &= (u8)~(1 << (v & 3));
        break;
    case 0x17: vdma.mode[v & 3] = v; break;
    case 0x19: vdma.ff = 0; break;
    case 0x1B: vdma.mask = 0x0F; vdma.ff = 0; vdma.cmd = 0; vdma.stat = 0; break;
    case 0x1D: vdma.mask = 0; break;
    case 0x1F: vdma.mask = (u8)(v & 0x0F); break;
    case 0x29: vdma.bound[v & 3] = (u8)((v >> 2) & 3); break;
    default: return 0;
    }
    vdma_opened = (u8)(vdma_opened | (was & (vdma.mask ^ 0x0F)));
    return 1;
}

static u8 dma_in(u16 port, u16 *v)
{
    u8 *bank;

    if (port >= 0x01 && port <= 0x0F && (port & 1)) {
        u8 ch = (u8)((port >> 2) & 3);
        u16 reg = (port & 2) ? vdma.count[ch] : vdma.addr[ch];

        *v = vdma.ff ? (u16)(reg >> 8) : (u16)(reg & 0xFF);
        vdma.ff ^= 1;
        return 1;
    }
    if (port == 0x11) {
        *v = vdma.stat;
        vdma.stat &= 0xF0;
        return 1;
    }
    if ((port >= 0x13 && port <= 0x1F && (port & 1)) || port == 0x29 || dma_reg(port, &bank)) {
        *v = 0xFF;
        return 1;
    }
    return 0;
}

/* 状態: 結果があれば RQM・DIO・CB、なければ RQM だけ (コマンド待ち) */
static u8 fdc_in(u16 port, u16 *v)
{
    if (port == fdc_port) {
        *v = fdc_left ? 0xD0 : 0x80;
        return 1;
    }
    if (port != (u16)(fdc_port + 2))
        return 0;
    *v = 0xFF;
    if (fdc_left) {
        *v = fdc_res[--fdc_left];
        /* ハンドラが戻ったあとで尋ねてきたゲストには、「もう理由は無い」を読むまで答える */
        if (*v == 0x80 && !fdc_left && !fdc_given)
            fdc_ask = 0;
    }
    return 1;
}

static u8 fdc_out(u16 port, u8 v)
{
    if (port == (u16)(fdc_port + 2)) {
        if (v == 0x08 && fdc_pend) {
            fdc_pend = 0;
            fdc_res[1] = fdc_st0;
            fdc_res[0] = 0;         /* PCN。準備の変化のときの実物の値は未確認 */
            fdc_left = 2;
        } else {
            fdc_res[0] = 0x80;
            fdc_left = 1;
        }
        return 1;
    }
    return port == fdc_port || port == (u16)(fdc_port + 4);
}

/*
 * トラップしているポートはキーボード (41h/43h)、表示系と VSYNC 割り込みの許可 (64h) の写し、DIP スイッチ、-iotrap の読み替え元、
 * FDC (90h〜94h、C8h〜CCh。fdc_ask のとき以外は素通し)、トレース用 (-traceio)。読み替え (iotrap_map) を先に通し、
 * あとの処理は読み替えた先のポートで行う。
 * 記録に残すのはゲストが指したポート。32 ビットの I/O は下位 16 ビットだけ通す (32 ビットのシフトは
 * ring 0 の C で書けない)
 */
u16 mon_on_in(u16 port, u8 size, u32 *val)
{
    u16 v;
    u16 gport = port;

    port = iotrap_map(port);
    if (size == 1 && (dma_in(port, &v) || (fdc_ask && fdc_in(port, &v)))) {
        *val = v;
        log_io(0, gport, size, v);
        return 0;
    }
    if (port == KBD_DATA && size == 1) {
        /* 割り込みで読み取り済みのスキャンコードを渡す。なければ実機の値 */
        v = kbd_pending ? kbd_code : mon_in8(KBD_DATA);
        kbd_pending = 0;
        *val = v;
        log_io(0, gport, size, v);
        return 0;
    }
    v = mon_in8(port);
    if (dip_on && size == 1)
        v = dip_port(port, v);
    else if (dip_gdc25 && port == 0x31 && size == 1)
        v |= 0x80;
    if (port == KBD_STAT && size == 1 && kbd_pending)
        v |= KBD_RXRDY;
    if (port == 0x02 && dev_tick)
        v = (u16)((v & 0xFFFE) | guest_imr0);
    if (size >= 2)
        v |= (u16)(mon_in8((u16)(port + 1)) << 8);
    *val = v;
    log_io(0, gport, size, v);
    return 0;
}

u16 mon_on_out(u16 port, u8 size, u32 val)
{
    u16 v = (u16)val;

    log_io(1, port, size, v);
    port = iotrap_map(port);
    if (size == 1 && (dma_out(port, (u8)v) || (fdc_ask && fdc_out(port, (u8)v))))
        return 0;
    /*
     * 表示系の写し (スクリーンショットで色を当てるため。書き込みは実機へも通す)。6Ah は 00h/01h が 16 色
     * モードの切替。A8h〜AEh は 8 色モードではデジタルパレットのレジスタ、16 色モードでは A8h が番号、
     * AAh が G、ACh が R、AEh が B (design.md §12)
     */
    if (port == 0x6A && size == 1 && (v & 0xFE) == 0)
        vid_color16 = (u8)(v & 1);
    if (port >= 0xA8 && port <= 0xAE && !(port & 1) && size == 1) {
        if (!vid_color16)
            vid_pal[(port - 0xA8) >> 1] = (u8)v;
        else if (port == 0xA8)
            vid_anaidx = (u8)(v & 0x0F);
        else
            vid_anapal[vid_anaidx * 3 + (port == 0xAC ? 0 : port == 0xAA ? 1 : 2)] = (u8)(v & 0x0F);
    }
    if (port == 0x02 && dev_tick) {
        guest_imr0 = (u8)(v & 1);
        v = (u16)(v & 0xFFFE);
    }
    /*
     * グラフィック GDC のコマンド (A2h): 表示の ON/OFF を追う (design.md §9・§12)。START 6Bh、BCTRL の START 0Dh、
     * SYNC の表示 ON 0Fh で ON、BCTRL の STOP 0Ch、SYNC の表示 OFF 0Eh で OFF。書き込みは実機へも通す
     */
    /*
     * グラフィック GDC の CSRFORM (コマンド 4Bh) の最初のパラメータの下位 5 ビットが L/R (vbm.h の vid_glr)。
     * パラメータのポート A0h は描画でも頻繁に書かれるので、常にはトラップしない。CSRFORM のコマンドを見てから
     * 最初の 1 バイトが来るまでの間だけトラップする (別のコマンドが来たらやめる)
     */
    if (port == 0xA2 && size == 1) {
        if (glr_wait)
            mon_trap_port_r0(0xA0, glr_was);
        glr_wait = (u8)(v == 0x4B);
        if (glr_wait)
            glr_was = mon_trap_port_r0(0xA0, 1);
    } else if (port == 0xA0 && size == 1 && glr_wait) {
        vid_glr = (u8)(v & 0x1F);
        glr_wait = 0;
        mon_trap_port_r0(0xA0, glr_was);
    }
    /* モードフリップフロップ (68h)。上位 4 ビットが 0 の値だけが項目の設定 (参考実装の gdc_o68。design.md §12) */
    if (port == 0x68 && size == 1 && !(v & 0xF0)) {
        u8 bit = (u8)(1 << ((v >> 1) & 7));

        vid_mode68 = (u8)((v & 1) ? (vid_mode68 | bit) : (vid_mode68 & ~bit));
        vid_text.m68_seen |= bit;
    }
    /*
     * テキストの表示系の写し (vbm.h の vid_text)。CRTC (70h〜7Ah) は常にトラップする。テキスト GDC のパラメータの
     * ポート 60h は、カーソルを動かすたびに書かれるので常にはトラップしない。写す対象のコマンド (CSRFORM 4Bh、
     * PITCH 47h、PRAM 70h〜7Fh) を 62h で見てから、パラメータが揃うか次のコマンドが来るまでの間だけトラップする
     */
    if (port >= 0x70 && port <= 0x7A && !(port & 1) && size == 1) {
        u8 n = (u8)((port - 0x70) >> 1);

        vid_text.crtc[n] = (u8)v;
        vid_text.crtc_seen |= (u8)(1 << n);
    }
    if (port == 0x62 && size == 1) {
        if (vid_text.par_n)
            mon_trap_port_r0(0x60, vid_text.par_was);
        vid_text.par_cmd = (u8)v;
        vid_text.par_i = 0;
        vid_text.par_n = (u8)(v == 0x4B ? 3 : v == 0x47 ? 1 : (v & 0xF0) == 0x70 ? 16 - (v & 0x0F) : 0);
        if (vid_text.par_n)
            vid_text.par_was = mon_trap_port_r0(0x60, 1);
    } else if (port == 0x60 && size == 1 && vid_text.par_n) {
        if (vid_text.par_cmd == 0x4B) {
            vid_text.csrform[vid_text.par_i] = (u8)v;
            vid_text.csrform_seen |= (u8)(1 << vid_text.par_i);
        } else if (vid_text.par_cmd == 0x47) {
            vid_text.pitch = (u8)v;
            vid_text.pitch_seen = 1;
        } else {
            u8 k = (u8)((vid_text.par_cmd & 0x0F) + vid_text.par_i);

            vid_text.pram[k] = (u8)v;
            vid_text.pram_seen |= (u16)(1U << k);
        }
        if (++vid_text.par_i == vid_text.par_n) {
            vid_text.par_n = 0;
            mon_trap_port_r0(0x60, vid_text.par_was);
        }
    }
    if ((port == 0xA2 || port == 0x62) && size == 1) {
        u8 *disp = port == 0xA2 ? &vid_gdisp : &vid_tdisp;

        if (v == 0x0D || v == 0x0F || v == 0x6B)
            *disp = 1;
        else if (v == 0x0C || v == 0x0E)
            *disp = 0;
    }
    if (port == 0x64)
        vid_vsync = 1;
    /* 8251 のコマンドの写し (vbm.h の kbd_cmd)。内部リセット (bit 6) の次の 1 バイトはモード指定で、コマンドではない */
    if (port == KBD_STAT && size == 1) {
        if (kbd_cmd_mode)
            kbd_cmd_mode = 0;
        else if (v & 0x40)
            kbd_cmd_mode = 1;
        else
            kbd_cmd = (u8)v;
    }
    if ((port == KBD_STAT || port == KBD_DATA) && size == 1) {
        u8 w = (u8)(port == KBD_DATA);

        kbd_wr_last[w][kbd_wr_n[w] & (KBD_WR_KEEP - 1)] = (u8)v;
        kbd_wr_n[w]++;
    }
    mon_out8(port, (u8)v);
    if (size >= 2)
        mon_out8((u16)(port + 1), (u8)(v >> 8));
    /* 開発用: 割り込みマスクへの書き込みは直後に読み返して記録する (書いた値が残るかを見る) */
    if (port == 0x02 || port == 0x0A)
        log_io(2, port, 1, mon_in8(port));
    /*
     * ホットキーを待っている間の、8259 への書き込み (hot_leave)。ビット 4・3 が 0 のものが OCW2 (EOI)。抜けるときは IP が
     * 進まず、ゲストは再開後に同じ EOI をもう一度出すが、処理中の割り込みはもう無いので何も起きない。ICW1 (ビット 4) は
     * 読み出しの対象を IRR に戻す。そのあと ICW の残りが来るまでは、8259 に OCW3 を書いてはいけない
     */
    if (hot_trap && size == 1 && (port == PIC_M_CMD || port == PIC_S_CMD)) {
        if (!hot_wait)
            hot_end();
        else if (v & 0x10)
            hot_sel[port == PIC_S_CMD] = 0x0A;
        else if ((v & 0x0A) == 0x0A)
            hot_sel[port == PIC_S_CMD] = (u8)(0x08 | (v & 3));
        else if (!(v & 0x08))
            return hot_poll();
    }
    /*
     * 持ち越したスクリーンショット (vbm.h の shot_wait)。モードの bit 7 が 0 ならチャージャーは止まっていて、
     * プレーンの中身が読める。bit 7 が 1 で bit 6 も 1 (RMW) のときも GRCG だけなら読めるが、EGC の拡張モードでは
     * 読めないので、止まるまで待つ (design.md §12)。0 以外を返すと IP が進まず、ゲストは再開後に同じ OUT を
     * もう一度実行するが、止める値の書き直しなので害がない
     */
    if (port == 0x7C && shot_wait) {
        if (v & 0x80) {
            shot_wait = SHOT_WAIT;
        } else {
            shot_wait = 0;
            shot_clean = 1;
            return X_HOTKEY_SHOT;
        }
    }
    return 0;
}

u16 mon_on_hook(u8 id, struct mon_vframe *f, struct mon_gregs *r)
{
    u16 vec;

    (void)r;
    switch (id) {
    case HOOK_RESET:
        return X_RESET;
    case HOOK_INT1B:
        /* INT 1Bh 命令で来ている。呼び出し元へ戻る形にし、レジスタはそのままホストへ渡す。ステータスと CF はホストが書く */
        log_io(2, 0x02, 1, mon_in8(0x02));   /* 開発用: ホストへ戻る直前の割り込みマスク */
        pop_iret(f);
        return X_INT1B;
    case HOOK_KBD:
        /* ホストが注入したキー割り込みのハンドラが IRET で戻ってきた。フレームは IRET が片付けている */
        return X_KBD_DONE;
    case HOOK_FEED:
        /* 戻り先を差し替えておいたハンドラが IRET で戻ってきた。本来の戻り先に直して、ホストに控えたキーを渡させる */
        f->eip = (f->eip & 0xFFFF0000UL) | feed_ip;
        f->cs = feed_cs;
        kbd_feed_wait = 0;
        return X_KBD_FEED;
    case HOOK_VEC:
        /*
         * ホストの RAM を指していたので差し替えたベクタ。ゲストに相当する処理はないので、
         * ハードウェア割り込みなら EOI を出し、そのまま戻る
         */
        vec = (u16)(((u16)f->eip - HOOK_VEC_OFF) >> 2);
        if (vec == 0x12 || vec == 0x13) {
            const u16 *rom = fdc_rom[vec - 0x12];

            if (fdc_given) {
                /* 割り込みコントローラを通していないので、EOI は要らない。元の BIOS なら、ここで理由を受け取っている */
                fdc_pend = 0;
                pop_iret(f);
                return hot_poll();
            }
            if (rom[0] | rom[1]) {
                fdc_passed++;
                fdc_ask = 0;
                f->eip = (f->eip & 0xFFFF0000UL) | rom[0];
                f->cs = rom[1];
                return 0;
            }
        }
        if (vec < HOOK_VEC_MAX && vec_hits[vec] != 0xFFFF)
            vec_hits[vec]++;
        log_ev((u8)vec, EV_HOOKVEC, f, (u16)r->eax);
        if (vec >= IRQ_FIRST && vec <= IRQ_LAST)
            eoi((u8)vec);
        pop_iret(f);
        return hot_poll();
    default:
        return X_FAULT;
    }
}

void mon_on_halt_wake(void)
{
    in_halt_wake = 1;
}
