/*
 * VBM98: 仮想 PC-98 モニタの本体。
 *
 * いまできること: イメージをドライブに入れ、その IPL をゲスト専用メモリの上で起動し、ゲストの INT 1Bh に
 * fdbios で応える。ホットキーで VM メニュー・ディスク交換・スクリーンショット・リセット・終了。-memsw と
 * -dipsw はゲストにだけ作用する (ホストのスイッチは読むだけ)。-iotrap でポート番号を読み替え、-sbrom で
 * サウンド BIOS の ROM を見せる。ゲストが割り込み禁止のまま HLT したら VM メニューを開き、リセット (ゲスト、
 * ホットキー、メニュー) はイメージから再起動し、想定外の例外を起こしたら MS-DOS に戻る。
 *
 * -v30 では V30 固有の命令を代行する (src/mon/v30_r0.c)。
 *
 * まだないもの: ホストの RAM を指すベクタの ROM エントリ探し (いまは「何もせずに戻る」印へ差し替える)、
 * PC-9801VM 相当の機種判別フラグ。コンソール (printf) の文言は ASCII。
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dos.h>
#include <i86.h>
#include "vbm.h"
#include "dimg.h"
#include "fdbios.h"
#include <libi86/string.h>
#include "dosio.h"
#include "imgcache.h"
#include "xms.h"
#include "shot.h"
#include "ui.h"
#include "menu.h"
#include "optval.h"
#include "log.h"

/* 版。GitHub のリリースのタグに合わせ、リリース後の master では末尾に + を付ける (動作報告で版を見分けるため。README) */
#define VBM98_VERSION   "0.1.27+"
#define GUEST_KB        640
#define DRIVES          2
#define RESET_LIN       0xFFFF0UL
#define RAM_TOP         0xA0000UL   /* これより下を指すベクタは、ゲストのメモリには中身がない */
#define PIC_M_IMR       0x02        /* マスタ PIC の割り込みマスク (PC-98) */
#define PIC_S_IMR       0x0A        /* スレーブ PIC の割り込みマスク */
#define WA_BOOT         0x0584      /* 起動装置の DA/UA */
#define WA_EXTMEM       0x0401      /* 拡張メモリ量 (16MB 未満、128KB 単位) */
#define WA_EXTMEM16     0x0594      /* 拡張メモリ量 (16MB 以上、1MB 単位の語) */
#define WA_SCSI_EQUIP   0x0482      /* SCSI の HDD の接続フラグ (bit n = ID n。実機の報告から。design.md §12) */
#define HOTKEY_MOD_NAME (kbd_mod_sc == HOTKEY_MOD_SHIFT ? "SHIFT" : "CTRL")

u8 pio_in8(u16 port);
void pio_out8(u16 port, u8 val);
u16 cpu_msw(void);
void kbd_tap_init(void);        /* kbdtap.S */
void kbd_tap_set(u8 on);
u8 kbd_tap_count(void);
u8 kbd_tap_take(u8 *dst);
u8 kbd_tap_lost(void);

static int v86;     /* EMM などの仮想86モニタの下で動いている (VCPI 経由で切替する) */

/*
 * EMM などの仮想86モニタの下で起動したかを見る (design.md §13、worklog の残作業 7)。CR0 の PE が立っていれば
 * 仮想86モード。VCPI (INT 67h AX=DE00h。ベクタが空なら EMS 自体がない) があればそれを使い、なければ止める。
 * 1 本のバイナリで起動時に判定する (spec.md 2026-10-07)。0 で続行、1 で止める
 */
static FARTEXT int __far check_v86(void)
{
    union REGS r;
    u32 vec67 = *(u32 __far *)MK_FP(0, 0x67 * 4);

    if (!(cpu_msw() & 1))
        return 0;
    r.x.ax = 0xDE00;
    if (vec67)
        int86(0x67, &r, &r);
    if (!vec67 || r.h.ah != 0) {
        /* 切り分けのため、INT 67h のベクタと応答も出す (ベクタが 0 なら EMS のドライバ自体がいない) */
        say("VBM98: running under a V86 monitor without VCPI (INT 67h at %04X:%04X, AX=DE00h -> AH=%02X). "
            "Boot without the EMM driver\n", (u16)(vec67 >> 16), (u16)vec67, vec67 ? r.h.ah : 0xFF);
        return 1;
    }
    say("VBM98: running under a V86 monitor (VCPI %u.%u)\n", r.h.bh, r.h.bl);
    v86 = 1;
    return 0;
}

/*
 * ホストの CPU の世代で、V30 の命令の代行が届く範囲が変わる (design.md §14)。TSC を持つ CPU では 0F 31 (V30 の
 * INS reg,reg) が RDTSC として実行されるので、-v30 on ならゲストの実行中だけ CR4 の TSD を立てて一般保護例外にする。
 * ファミリ 6 と 15 (Pentium Pro 以降) では 0F 18〜1F が無動作命令として実行され、届かない (§12)
 */
static FARTEXT NOINLINE void __far cpu_setup(int v30)
{
    u32 id[2];
    unsigned fam;

    if (!mon_cpuid1(id)) {
        say("VBM98: CPU: no CPUID\n");
        return;
    }
    fam = (unsigned)(id[0] >> 8) & 15;
    if (v30 && (id[1] & 0x10))
        mon_cr4_set = MON_CR4_TSD;
    say("VBM98: CPU: family %u, %s\n", fam, !(id[1] & 0x10) ? "no TSC"
        : mon_cr4_set ? "TSC; CR4.TSD is set while the guest runs" : "TSC; CR4 is left alone (-v30 off)");
    if (v30 && (fam == 6 || fam == 15))
        say("VBM98: warning: on this CPU, the V30 instructions TEST1/CLR1/SET1/NOT1 with an immediate bit number "
            "(0F 18-1F) run as no-ops and are not emulated\n");
}

struct opts {
    const char *fdd[DRIVES];
    u16 fdd_idx[DRIVES];            /* -fddN の ",<番号>" (D88 の中のディスク。1 から)。0 なら省略 */
    int v30;
    int have_dipsw, have_memsw;
    int trace;                  /* 開発用: INT 1Bh の呼び出しを 1 行ずつ出す */
    int have_imr;               /* 開発用: ゲストの割り込みマスクの初期値を指定する */
    const char *ss;             /* スクリーンショットのファイル名の先頭 (spec.md)。0 なら fdd0 の名前から */
    u8 dipsw[3], memsw[8], imr[2];
    u8 dipsw_hm[3], memsw_hm[8];    /* '*' の桁 (ホストの値を映す) のニブルの印 (optval.h) */
    const char *iotrap;             /* -iotrap の値: 一覧 ('=' を含む) か定義ファイル名。後のものが有効 */
    const char *sbrom;              /* -sbrom のファイル名 (0 なら無し) */
    const char *dump;               /* 開発用 (-dump): 終了時にゲストのメモリと VRAM を書き出すファイル (0 なら無し) */
    u32 sbrom_lin;                  /* サウンド BIOS を置く線形番地 (C8000h か CC000h) */
    u16 hookseg;                    /* 開発用 (-hookseg) */
    const char *log;                /* -log のファイル名 (0 なら無し) */
    u16 log_sec;                    /* -log の心拍の間隔 (秒)。0 なら心拍なし */
};

/*
 * テキスト VRAM (PC-98: 文字が A0000h、属性が A2000h、各 8KB)。退避・復元は面ごと全部を扱うが、
 * 消すのは見えている 80 桁 × 25 行 (4000 バイト) だけにする。属性面の末尾 A3FE0h〜A3FFFh は
 * メモリスイッチの置き場 (実機では電池で保持される) なので触らない。ゲストにはそのページの写しを見せる
 */
#define TVRAM_SEG   0xA000
#define TVRAM_ATTR  0x2000
#define TVRAM_BYTES 0x2000
#define TVRAM_SHOWN 4000
#define ATTR_NORMAL 0xE1

static u8 tvram_saved;      /* ホストのテキスト画面を XMS の控え (vbm.h の STASH_TVRAM) に写してある */
static int trace;
#define PEEK_MAX 4
static u32 peek_lin[PEEK_MAX];
static u16 npeek;
#define TRACEIO_MAX 16
static u16 trace_ports[TRACEIO_MAX];
static int ntrace_ports;
#define MENUKEYS_MAX 16
static u8 menukeys[MENUKEYS_MAX];   /* 開発用 (-menukeys): メニューのキー入力の代わり */
static int nmenukeys;

static struct fdb fb;
static dimg imgs[DRIVES];
static dos_file files[DRIVES];
static dimg_io ios[DRIVES];
static imgcache caches[DRIVES];     /* イメージの写し (拡張メモリ。design.md §8)。ios はこれを通してファイルに届く */
static u8 xms_ready;                /* ゲスト用メモリを確保し終えた。ここから先は、入れたイメージの写しを取る */
static u8 dev_nocache;              /* 開発用 (-nocache): 写しを取らない (置き場が取れなかったときと同じ経路を通す) */
static u8 dev_ankslow;              /* 開発用 (-ankslow): 起動時に ANK のフォントを控えない (確かめが一致しなかった機械と同じ経路) */
static u16 xms_handle;
static u32 guest_off;       /* ゲストの線形番地 0 に当たる、XMS ブロック内の位置 */
static struct mon_paging pg;
static u8 host_imr_m, host_imr_s;
static u8 dev_feed[KBD_TAP_MAX];    /* 開発用 (-feedkeys): ゲストへ渡すスキャンコード */
static u8 dev_feed_n, dev_feed_i;
static u8 dev_feed_ok;      /* ゲストから 1 回戻ったあとで渡し始める (最初に入る時点では、IPL がまだ何も置いていない) */
static u8 dev_nopage0;
static u8 dev_kbdprobe;
static u8 guest_imr_m, guest_imr_s;
/* 開発用: ホストへ戻るたびのゲストの割り込みマスクと、そのときの evlog_n */
#define IMRLOG_SIZE 24
static struct { u8 m, s; u16 seq; } imrlog[IMRLOG_SIZE];
static u16 imrlog_n;

/* ---------------------------------------------------------------- 引数 */

static FARTEXT int __far eq(const char *a, const char *b)
{
    for (; *a && *b; a++, b++) {
        char x = *a, y = *b;

        if (x >= 'A' && x <= 'Z')
            x = (char)(x + 32);
        if (y >= 'A' && y <= 'Z')
            y = (char)(y + 32);
        if (x != y)
            return 0;
    }
    return *a == *b;
}

/* 16 進 2 桁 × n バイト (開発用のオプション向け。'*' の印は捨てる)。成功で 0 */
static FARTEXT int __far hexbytes(const char *s, u8 *out, int n)
{
    u8 mask[8];

    return n > 8 || optval_hexmask(s, out, mask, n);
}

/* -sbrom <ファイル名>[,C8|CC]。アドレスは C8000h か CC000h (省略時)。ファイル名はコンマの前まで */
static char sbrom_name[80];

static FARTEXT int __far parse_sbrom(const char *v, struct opts *o)
{
    const char *c = strchr(v, ',');
    size_t len = c ? (size_t)(c - v) : strlen(v);

    if (len == 0 || len >= sizeof sbrom_name)
        return 1;
    memcpy(sbrom_name, v, len);
    sbrom_name[len] = 0;
    if (!c || eq(c + 1, "cc"))
        o->sbrom_lin = 0xCC000UL;
    else if (eq(c + 1, "c8"))
        o->sbrom_lin = 0xC8000UL;
    else
        return 1;
    o->sbrom = sbrom_name;
    return 0;
}

static FARTEXT int __far parse_one(int argc, char **argv, struct opts *o);

/*
 * プロファイル @<ファイル> (spec.md): コマンド行と同じ書き方の項目を空白・改行で区切って並べたテキスト。'#' から行末は
 * コメント。中身はその位置に展開したのと同じ扱い (後に書いたものが有効)。オプションの値は中身を指したままにするので、
 * 置き場は静的に持つ。プロファイルの中の @ は受け付けない (入れ子の置き場を増やさない)
 */
#define PROFILE_MAX  1023
#define PROFILE_ARGS 32
static char prof_text[PROFILE_MAX + 1];
static char *prof_argv[PROFILE_ARGS + 1];
static u8 in_profile;

static FARTEXT int __far load_profile(const char *name, struct opts *o)
{
    unsigned got, err;
    int h, n, rc;

    if (in_profile) {
        say("VBM98: profile %s: @ inside a profile is not allowed\n", name);
        return 1;
    }
    if (_dos_open(name, 0, &h) != 0) {
        say("VBM98: cannot open profile %s\n", name);
        return 1;
    }
    err = _dos_read(h, (void __far *)prof_text, PROFILE_MAX + 1, &got);
    _dos_close(h);
    if (err != 0 || got > PROFILE_MAX) {
        say("VBM98: profile %s: cannot read, or longer than %u bytes\n", name, PROFILE_MAX);
        return 1;
    }
    prof_text[got] = 0;
    n = optval_split(prof_text, prof_argv + 1, PROFILE_ARGS);
    if (n < 0) {
        say("VBM98: profile %s: more than %u items\n", name, PROFILE_ARGS);
        return 1;
    }
    prof_argv[0] = prof_text;   /* 0 番はプログラム名の位置。見ない */
    in_profile = 1;
    rc = parse_one(n + 1, prof_argv, o);
    in_profile = 0;
    return rc;
}

static FARTEXT int __far parse_args(int argc, char **argv, struct opts *o)
{
    memset(o, 0, sizeof *o);
    o->v30 = 1;
    return parse_one(argc, argv, o);
}

static FARTEXT int __far parse_one(int argc, char **argv, struct opts *o)
{
    int i;

    for (i = 1; i < argc; i++) {
        const char *a = argv[i];
        const char *v = i + 1 < argc ? argv[i + 1] : 0;

        if (a[0] == '@') {
            if (load_profile(a + 1, o))
                return 1;
        } else if ((eq(a, "-fdd0") || eq(a, "-fdd1")) && v) {
            /* <ファイル>[,<番号>]。番号は D88 のファイルに連なるディスクのうちどれか (1 から。spec.md) */
            char *end;
            long idx = 0;

            for (end = (char *)v; *end && *end != ','; end++)
                ;
            if (*end == ',') {
                *end = 0;
                idx = strtol(end + 1, &end, 10);
                if (*end || idx < 1 || idx > 0xFFFFL) {
                    say("VBM98: bad disk number: %s\n", a);
                    return 1;
                }
            }
            o->fdd[a[4] - '0'] = v;
            o->fdd_idx[a[4] - '0'] = (u16)idx;
            i++;
        } else if (eq(a, "-v30") && v && (eq(v, "on") || eq(v, "off"))) {
            o->v30 = eq(v, "on");
            i++;
        } else if (eq(a, "-hotkey") && v && (eq(v, "ctrl") || eq(v, "shift"))) {
            kbd_mod_sc = eq(v, "shift") ? HOTKEY_MOD_SHIFT : HOTKEY_MOD_CTRL;
            i++;
        } else if (eq(a, "-dipsw") && v && !optval_hexmask(v, o->dipsw, o->dipsw_hm, 3)) {
            o->have_dipsw = 1;
            i++;
        } else if (eq(a, "-memsw") && v && !optval_hexmask(v, o->memsw, o->memsw_hm, 8)) {
            o->have_memsw = 1;
            i++;
        } else if (eq(a, "-iotrap") && v) {
            o->iotrap = v;
            i++;
        } else if (eq(a, "-sbrom") && v && !parse_sbrom(v, o)) {
            i++;
        } else if (eq(a, "-trace")) {
            o->trace = 1;
        } else if (eq(a, "-dump") && v) {
            o->dump = v;
            i++;
        } else if (eq(a, "-imr") && v && !hexbytes(v, o->imr, 2)) {
            o->have_imr = 1;
            i++;
        } else if (eq(a, "-stopkey") && v && !hexbytes(v, &kbd_stop_alt, 1)) {
            i++;
        } else if (eq(a, "-feedkeys") && v) {
            /* 開発用: ゲストへ渡すスキャンコードの列 (16 進、コンマ区切り)。ホスト世界で控えたキーと同じ道で渡す (feed_keys) */
            const char *p = v;
            char *end;

            while (*p && dev_feed_n < KBD_TAP_MAX) {
                dev_feed[dev_feed_n++] = (u8)strtol(p, &end, 16);
                if (end == p)
                    break;
                p = *end == ',' ? end + 1 : end;
            }
            i++;
        } else if (eq(a, "-nopage0")) {
            /* 開発用: ゲストの 0 番ページを実メモリの 0 番ページに置かない (design.md §3 の入れ替えを外して切り分ける) */
            dev_nopage0 = 1;
        } else if (eq(a, "-kbdprobe")) {
            dev_kbdprobe = 1;
        } else if (eq(a, "-nocache")) {
            dev_nocache = 1;
        } else if (eq(a, "-ankslow")) {
            dev_ankslow = 1;
        } else if (eq(a, "-tick")) {
            dev_tick = 1;
        } else if (eq(a, "-progress")) {
            prog_on = 1;
        } else if (eq(a, "-rmfix") && v) {
            /* 開発用: リアルモードへ戻るときに元へ戻すもの (mon.h の MON_RMFIX_*) を 16 進で選ぶ。00 で何も戻さない */
            mon_rmfix = (u8)strtol(v, 0, 16);
            i++;
        } else if (eq(a, "-ss") && v) {
            o->ss = v;
            i++;
        } else if (eq(a, "-shotkey") && v && !hexbytes(v, &kbd_shot_alt, 1)) {
            i++;
        } else if (eq(a, "-shotat") && v) {
            /* 刻みの数。コンマ区切りで 2 つまで (試験で 8 色と 16 色を 1 回の起動で撮る) */
            char *end;

            dev_shot_at[0] = (u32)strtol(v, &end, 10);
            dev_shot_at[1] = *end == ',' ? (u32)strtol(end + 1, 0, 10) : 0;
            i++;
        } else if (eq(a, "-menuat") && v) {
            dev_menu_at = (u32)atol(v);
            i++;
        } else if (eq(a, "-menukeys") && v) {
            /* 開発用: メニューのキー入力の代わりに使うスキャンコードの列 (16 進、コンマ区切り) */
            const char *p = v;
            char *end;

            while (*p && nmenukeys < MENUKEYS_MAX) {
                menukeys[nmenukeys++] = (u8)strtol(p, &end, 16);
                if (end == p)
                    break;
                p = *end == ',' ? end + 1 : end;
            }
            ui_set_keys(menukeys, nmenukeys);
            i++;
        } else if (eq(a, "-stopafter") && v) {
            stop_after_irqs = (u32)atol(v);
            i++;
        } else if (eq(a, "-peek") && v && npeek < PEEK_MAX) {
            peek_lin[npeek++] = (u32)strtol(v, 0, 16);
            i++;
        } else if (eq(a, "-traceio") && v) {
            /* コンマ区切り。DOS のコマンド行は 126 文字までなので 1 引数にまとめる */
            const char *p = v;
            char *end;

            while (*p && ntrace_ports < TRACEIO_MAX) {
                trace_ports[ntrace_ports++] = (u16)strtol(p, &end, 16);
                if (end == p)
                    break;
                p = *end == ',' ? end + 1 : end;
            }
            i++;
        } else if (eq(a, "-hookseg") && v) {
            /* 開発用: 横取り印のページのセグメント (16 進 4 桁。F700 で従来の BASIC ROM の末尾) */
            o->hookseg = (u16)strtol(v, 0, 16);
            i++;
        } else if (eq(a, "-log") && v) {
            /* <ファイル名>[,<秒>]。秒があれば、その間隔でゲストの様子をログに書く心拍を入れる (-tick を使う) */
            char *end;

            o->log = v;
            for (end = (char *)v; *end && *end != ','; end++)
                ;
            if (*end == ',') {
                *end = 0;
                o->log_sec = (u16)atol(end + 1);
            }
            i++;
        } else {
            say("VBM98: bad argument: %s\n", a);
            return 1;
        }
    }
    return 0;
}

/*
 * -iotrap: "<guest>=<host>,..." の一覧か、1 行に "<guest> <host>" を並べた定義ファイル (spec.md)。
 * '=' を含めば一覧、含まなければファイル名とみなす。表は ring 0 側 (vbm.h) に直接入れる
 */
static char iotrap_buf[2048];   /* 定義ファイルの中身 (64 個の表なら十分。stdio の fopen を使わないのはコードの大きさのため) */

static FARTEXT int __far iotrap_setup(const char *v)
{
    int handle, lineno = 0;
    unsigned got;
    char *line, *p;

    if (strchr(v, '=')) {
        if (optval_iotrap_list(v, iotrap_guest, iotrap_host, &iotrap_n, IOTRAP_MAX)) {
            say("VBM98: bad -iotrap list: %s\n", v);
            return 1;
        }
        return 0;
    }
    if (_dos_open(v, 0, &handle) != 0) {
        say("VBM98: cannot open the -iotrap file: %s\n", v);
        return 1;
    }
    if (_dos_read(handle, (void __far *)iotrap_buf, sizeof iotrap_buf - 1, &got) != 0 || got >= sizeof iotrap_buf - 1) {
        say("VBM98: cannot read the -iotrap file (or it is larger than %u bytes): %s\n", (unsigned)(sizeof iotrap_buf - 2), v);
        _dos_close(handle);
        return 1;
    }
    _dos_close(handle);
    iotrap_buf[got] = 0;
    for (line = iotrap_buf; *line; line = p) {
        for (p = line; *p && *p != '\n'; p++)
            ;
        if (*p)
            *p++ = 0;
        lineno++;
        if (optval_iotrap_line(line, iotrap_guest, iotrap_host, &iotrap_n, IOTRAP_MAX)) {
            say("VBM98: bad -iotrap line %d in %s: %s\n", lineno, v, line);
            return 1;
        }
    }
    return 0;
}

/* ---------------------------------------------------------------- ゲストのメモリ */

static u32 lin(u16 seg, u16 off)
{
    return ((u32)seg << 4) + off;
}

/*
 * ゲストのメモリとの写し。640KB より下は XMS ブロック内の guest_off + 番地 (長さは偶数に丸める。XMS の制約)。
 * A0000h 以上 (VRAM・ROM) はゲストにも実物が見えている (design.md §3) ので、同じ番地の実メモリと直接写す。
 * INT 1Bh の転送先に VRAM を指定するソフトがある (design.md §12)。1MB 以上 (A20 の折り返し) は扱わない
 */
static void phys_copy(u32 lin, u16 seg, u16 off, u16 len, int to_phys)
{
    u16 n;

    while (len && lin < 0x100000UL) {
        n = (u16)(len > 0x8000 ? 0x8000 : len);
        if (to_phys)
            _fmemcpy(MK_FP((u16)(lin >> 4), (u16)(lin & 15)), MK_FP(seg, off), n);
        else
            _fmemcpy(MK_FP(seg, off), MK_FP((u16)(lin >> 4), (u16)(lin & 15)), n);
        lin += n;
        off = (u16)(off + n);
        len = (u16)(len - n);
    }
}

static int g_write(u32 glin, u16 seg, u16 off, u16 len)
{
    u16 n = (u16)(glin >= RAM_TOP ? 0 : glin + len > RAM_TOP ? RAM_TOP - glin : len);

    if (n && xms_move(xms_handle, guest_off + glin, 0, xms_far(seg, off), (u16)((n + 1) & ~1U)))
        return 1;
    phys_copy(glin + n, seg, (u16)(off + n), (u16)(len - n), 1);
    return 0;
}

static int g_read(u32 glin, u16 seg, u16 off, u16 len)
{
    u16 n = (u16)(glin >= RAM_TOP ? 0 : glin + len > RAM_TOP ? RAM_TOP - glin : len);

    if (n && xms_move(0, xms_far(seg, off), xms_handle, guest_off + glin, (u16)((n + 1) & ~1U)))
        return 1;
    phys_copy(glin + n, seg, (u16)(off + n), (u16)(len - n), 0);
    return 0;
}

/* ホスト側の控え (vbm.h)。ゲストの 640KB のすぐ後ろに置く。長さは偶数であること (XMS の制約。呼ぶ側が守る) */
int stash_write(u32 off, u16 seg, u16 soff, u16 len)
{
    return xms_move(xms_handle, guest_off + GUEST_KB * 1024UL + off, 0, xms_far(seg, soff), len);
}

/*
 * 控えから seg:soff へ戻す (len は 8000h まで)。戻す先はテキスト VRAM なので、XMS ドライバに直接写させず、転送バッファの
 * 前半に受けてから、ふつうのメモリの書き込みで置く。XMS の転送で VRAM に書くと、NP21/W は表示を描き直さない
 * (VRAM の中身は戻るのに、画面には前の絵が残る。design.md §12)
 */
int stash_read(u32 off, u16 seg, u16 soff, u16 len)
{
    if (xms_move(0, xms_far(xfer_seg(), 0), xms_handle, guest_off + GUEST_KB * 1024UL + off, len))
        return 1;
    _fmemcpy(MK_FP(seg, soff), MK_FP(xfer_seg(), 0), len);
    return 0;
}

static u8 word_buf[2];
static u8 ivtbuf[HOOK_VEC_MAX * 4];

static void g_rmw8(u32 glin, u8 val, u8 mask)
{
    u32 base = glin & ~1UL;
    u16 i = (u16)(glin & 1);

    g_read(base, mon_data_seg(), (u16)(unsigned)word_buf, 2);
    word_buf[i] = (u8)((word_buf[i] & ~mask) | (val & mask));
    g_write(base, mon_data_seg(), (u16)(unsigned)word_buf, 2);
}

static u32 alloc_pages(u16 npages)
{
    unsigned seg;

    if (_dos_allocmem((unsigned)(npages + 1) * 0x100, &seg) != 0)
        return 0;
    return (((u32)seg << 4) + 0xFFF) & ~0xFFFUL;
}

static u8 __far *page_ptr(u32 phys)
{
    return MK_FP((u16)(phys >> 4), 0);
}

/* ---------------------------------------------------------------- ドライブ */

static char drive_name[DRIVES][64];
/* 入れたときに正規化したパス。同じファイルが 2 つのドライブに入っているかを見る (入れたあとでカレントディレクトリが変わる) */
#define TRUE_PATH_MAX 128
static char drive_true[DRIVES][TRUE_PATH_MAX];

/* DOS にパスを正規化させる (INT 21h AH=60h。出力は 128 バイトまで)。できなければ渡された名前のまま */
static FARTEXT void __far true_path(const char *path, char *out)
{
    union REGS r;
    struct SREGS s;

    segread(&s);
    s.es = s.ds;
    r.h.ah = 0x60;
    r.x.si = (unsigned)path;
    r.x.di = (unsigned)out;
    intdosx(&r, &r, &s);
    if (r.x.cflag) {
        strncpy(out, path, TRUE_PATH_MAX - 1);
        out[TRUE_PATH_MAX - 1] = 0;
    }
}

/*
 * ドライブ unit のイメージを丸ごと拡張メモリへ読み込む (design.md §8)。以後の読み出しはファイルに触れない。
 * 置き場が取れなければ、ファイルから必要なセクタだけを読む経路のまま動かす。
 * 同じファイルが別のドライブにも入っているときは、どちらも写しを持たない (写しを別々に持つと、片方からの
 * 書き込みがもう片方の写しに入らない)
 */
static FARTEXT void __far hold_image(int unit, void (*note)(const char *, ...))
{
    unsigned long kb = (unsigned long)((imgs[unit].fsize + 1023) >> 10);
    int i;

    for (i = 0; i < DRIVES; i++)
        if (i != unit && fb.img[i] && eq(drive_true[i], drive_true[unit])) {
            imgcache_drop(&caches[i]);
            note("VBM98: drive %d: the same file is in drive %d; both are read from the file as needed\n", unit, i);
            return;
        }
    if (dev_nocache) {
        note("VBM98: drive %d: -nocache; the image is read from the file as needed\n", unit);
        return;
    }
    if (imgcache_reserve(&caches[unit], imgs[unit].fsize)) {
        note("VBM98: drive %d: no room in extended memory for the image (%lu KB); it is read from the file as needed\n",
             unit, kb);
        return;
    }
    note("VBM98: drive %d: reading the image into memory (%lu KB)\n", unit, kb);
    if (imgcache_fill(&caches[unit]))
        note("VBM98: drive %d: could not read the whole image; it is read from the file as needed\n", unit);
}

/* ---- メニューから呼ぶ仮想マシンの操作 (vbm.h) ---- */

FARTEXT void __far vm_eject(int unit)
{
    if (fb.img[unit]) {
        imgcache_drop(&caches[unit]);
        dosio_close(&files[unit]);
        fb.img[unit] = 0;
    }
    drive_name[unit][0] = 0;
}

/* D88 のディスク名を表示できる形にする (ASCII の外は '?')。名前の文字コードは決まっていない */
static FARTEXT void __far clean_name(char *s)
{
    for (; *s; s++)
        if ((u8)*s < 0x20 || (u8)*s >= 0x7F)
            *s = '?';
}

/*
 * 新しいイメージが開けてから前のを閉じる (開けなければ前のが残る)。index は D88 のファイルに連なるディスクの番号
 * (1 から。0 は 1 と同じ)。D88 でないファイルに 2 以上を指定したら誤り
 */
FARTEXT int __far vm_mount(int unit, const char *path, u16 index, int quiet)
{
    /* メニューから入れるとき (quiet) は、メニューの画面に重ならないようログにだけ書く */
    void (*note)(const char *, ...) = quiet ? log_line : say;
    static const char *const fmt_names[] = { "?", "RAW", "FDI", "NFD r0", "NFD r1", "FDD", "D88", "HDB" };
    dos_file f;
    char dname[DIMG_D88_NAME];
    u32 size, off, len;
    u16 count = 0;
    int rc;
    size_t k;

    if (index == 0)
        index = 1;
    if (dosio_open(&f, path, 1, &size) && dosio_open(&f, path, 0, &size)) {
        note("VBM98: cannot open %s\n", path);
        return 1;
    }
    vm_eject(unit);
    files[unit] = f;
    dosio_bind(&caches[unit].lower, &files[unit]);
    imgcache_bind(&ios[unit], &caches[unit]);
    /* D88 なら、連なるディスクのうち index 番目だけをここから上に見せる (写しもその範囲だけになる) */
    rc = dimg_d88_find(&ios[unit], size, (u16)(index - 1), &off, &len, dname, &count);
    if (rc == DIMG_OK) {
        dosio_window(&files[unit], off, len);
        size = len;
        clean_name(dname);
    } else if (rc == DIMG_E_PARAM || index > 1) {
        note("VBM98: %s: disk %u was asked for, but the file holds %u\n", path, index, count ? count : 1);
        dosio_close(&files[unit]);
        return 1;
    }
    rc = dimg_mount(&imgs[unit], &ios[unit], size);
    if (rc) {
        note("VBM98: %s: not a supported disk image (%d)\n", path, rc);
        dosio_close(&files[unit]);
        return 1;
    }
    fb.img[unit] = &imgs[unit];
    /* 複数ディスクのファイルは、どれを入れたかが名前から分かるように ",<番号>" を付ける */
    k = strlen(path);
    if (k > sizeof drive_name[unit] - 8)
        k = sizeof drive_name[unit] - 8;
    memcpy(drive_name[unit], path, k);
    drive_name[unit][k] = 0;
    if (count > 1)
        sprintf(drive_name[unit] + k, ",%u", index);
    if (count)
        note("VBM98: drive %d: %s (%s, disk %u of %u \"%s\", %u cylinders%s)\n", unit, path,
             fmt_names[imgs[unit].fmt], index, count, dname, imgs[unit].cyls,
             imgs[unit].readonly ? ", write protected" : "");
    else
        note("VBM98: drive %d: %s (%s, %u cylinders%s)\n", unit, path, fmt_names[imgs[unit].fmt],
             imgs[unit].cyls, imgs[unit].readonly ? ", write protected" : "");
    true_path(path, drive_true[unit]);
    if (xms_ready)
        hold_image(unit, note);
    return 0;
}

/*
 * 実物では媒体を入れ替えると FDC が準備の変化の割り込みを上げ、BIOS がその ST0 を結果領域に書く。取り出しと
 * 挿入で 1 回ずつで、ST0 は準備でなくなったとき C8h (NR も立つ)、準備ができたとき C0h に、ユニット番号を足した値。
 * ゲームのディスクに入っている DOS のメディアチェックには、この ST0 だけを見るものと、割り込みのハンドラで C8h を
 * 見て控えるものがあり、どちらも、変わっていなければ INT 1Bh を呼ばずに前の媒体の内容を使い続ける (design.md §12)。
 * 割り込みはゲストが受けられるときに feed_keys が渡す。ST0 だけは、それを待たずにここで最後の値にしておく
 */
#define MEDIA_GONE  1       /* 準備でなくなった */
#define MEDIA_READY 2       /* 準備ができた */
static u8 media_due[2];     /* ユニットごとの、まだ渡していない割り込み。MEDIA_GONE、MEDIA_READY の順に渡す */
static u16 media_given;     /* 渡した回数 */
static u8 guest_if640;      /* ゲストのドライブは 640KB インタフェースにつながっている (boot_equip が起動時に決める) */

/*
 * BIOS ワークエリアの結果領域に ST0 を書く。640KB インタフェースの番地 (シークとリキャリブレートの結果、ユニットごとに
 * ST0 と PCN) は資料と参考実装による。準備の変化がここに入ることは参考実装だけで、実機では未確認 (design.md §12)
 */
static FARTEXT void __far media_st0(int unit, u8 st0)
{
    g_rmw8(guest_if640 ? 0x05D8UL + (u32)unit * 2 : (u32)FDB_WA_RESULT + (u32)unit * 8, st0, 0xFF);
}

FARTEXT void __far vm_media_changed(int unit, int had)
{
    u8 here = (u8)(fb.img[unit] != 0);
    u8 st0 = (u8)((here ? 0xC0 : 0xC8) | unit);

    if (had)
        media_due[unit] |= MEDIA_GONE;
    if (here)
        media_due[unit] |= MEDIA_READY;
    else
        media_due[unit] &= (u8)~MEDIA_READY;
    media_st0(unit, st0);
    log_line("VBM98: drive %d: ST0 %02X put in the guest's disk BIOS result area (the media changed)\n", unit, st0);
}

/*
 * 次に渡す割り込みを 1 つ取り出し、その ST0 を書いて、FDC に理由を尋ねられたときの答えを用意する (vbm.h の fdc_ask)。
 * media_due のどれかが立っているときに呼ぶ
 */
static FARTEXT NOINLINE void __far media_take(void)
{
    int unit = media_due[0] ? 0 : 1;
    u8 what = (u8)(media_due[unit] & MEDIA_GONE ? MEDIA_GONE : MEDIA_READY);
    u8 st0 = (u8)((what == MEDIA_GONE ? 0xC8 : 0xC0) | unit);

    media_due[unit] &= (u8)~what;
    media_st0(unit, st0);
    fdc_port = guest_if640 ? 0xC8 : 0x90;
    fdc_st0 = st0;
    fdc_left = 0;
    fdc_pend = 1;
    fdc_ask = 1;
    fdc_given = 1;
    media_given++;
    log_line("VBM98: drive %d: INT %02Xh given to the guest with ST0 %02X\n", unit, guest_if640 ? 0x12 : 0x13, st0);
}

FARTEXT int __far vm_blank(int unit, const char *path, u8 kind)
{
    static const u32 sizes[] = { 1261568UL, 655360UL, 1474560UL };
    union REGS r;
    unsigned rc, put;
    u32 left;
    u16 n;
    int h;

    /* 同名の有無は、開けるかどうかで見る (「作るだけ」の呼び出しが既存のファイルに返す誤りの番号は DOS の実装で違う) */
    if (_dos_open(path, 0, &h) == 0) {
        _dos_close(h);
        log_line("VBM98: %s: already exists; not created\n", path);
        return 1;
    }
    rc = _dos_creatnew(path, _A_NORMAL, &h);
    if (rc != 0) {
        log_line("VBM98: %s: cannot create (DOS error %u)\n", path, rc);
        return 2;
    }
    /* 転送バッファの前半はメニューの間は空いている (写しの読み込みと同じ使い方) */
    _fmemset(MK_FP(xfer_seg(), 0), 0xE5, 0x8000);
    for (left = sizes[kind]; left; left -= n) {
        n = (u16)(left < 0x8000UL ? left : 0x8000UL);
        if (_dos_write(h, MK_FP(xfer_seg(), 0), n, &put) != 0 || put != n) {
            _dos_close(h);
            r.h.ah = 0x41;
            r.x.dx = (unsigned)path;
            intdos(&r, &r);
            log_line("VBM98: %s: cannot write; removed\n", path);
            return 2;
        }
    }
    _dos_close(h);
    log_line("VBM98: drive %d: created %s (%lu KB, filled with E5h)\n", unit, path, (unsigned long)(sizes[kind] >> 10));
    return vm_mount(unit, path, 0, 1) ? 2 : 0;
}

FARTEXT u16 __far vm_disk_list(const char *path, char *names, u16 max)
{
    dos_file f;
    dimg_io io;
    u32 size, off, len;
    u16 count = 0, i;

    if (dosio_open(&f, path, 0, &size))
        return 0;
    dosio_bind(&io, &f);
    for (i = 0; i < max; i++) {
        if (dimg_d88_find(&io, size, i, &off, &len, names + i * DIMG_D88_NAME, &count) != DIMG_OK)
            break;
        clean_name(names + i * DIMG_D88_NAME);
    }
    dosio_close(&f);
    return count ? count : 1;
}

FARTEXT const char * __far vm_drive_name(int unit)
{
    return drive_name[unit];
}

/*
 * 起動装置の DA/UA と、ゲストに見せる装備情報 (0000:055Ch の 2 バイト)。参考実装の起動手順に合わせ、2HD と 1.44MB は
 * 1MB インタフェース (下位バイトの bit 0〜1 = ドライブ 0・1)、2DD と 2D は 640KB インタフェース (上位バイトの bit 4〜5)
 * として起動する。両方のインタフェースを同時に見せることはしない (参考実装も起動時に片方だけにする)
 */
static FARTEXT u8 __far boot_dua(void)
{
    switch (imgs[0].media) {
    case DIMG_MEDIA_144: return 0x30;
    case DIMG_MEDIA_2DD: return 0x70;
    case DIMG_MEDIA_2D:  return 0x50;
    default:             return 0x90;
    }
}

static FARTEXT void __far boot_equip(u8 *equip)
{
    guest_if640 = (u8)(imgs[0].media == DIMG_MEDIA_2DD || imgs[0].media == DIMG_MEDIA_2D);
    equip[0] = (u8)(guest_if640 ? 0x00 : 0x03);
    equip[1] = (u8)(guest_if640 ? 0x30 : 0x00);
}

/* ---------------------------------------------------------------- INT 1Bh */

static void service_int1b(struct mon_guest *g)
{
    struct fdb_in in;
    struct fdb_out out;
    u32 buf = lin(g->es, (u16)g->ebp);
    u8 dir, i;

    in.ah = (u8)(g->eax >> 8);
    in.al = (u8)g->eax;
    in.ch = (u8)(g->ecx >> 8);
    in.cl = (u8)g->ecx;
    in.dh = (u8)(g->edx >> 8);
    in.dl = (u8)g->edx;
    in.bx = (u16)g->ebx;
    in.es = g->es;
    in.bp = (u16)g->ebp;
    dir = fdb_direction(in.ah);
    vm_prog('a');
    if (dir == FDB_FROM_GUEST && in.bx)
        g_read(buf, xfer_seg(), 0, in.bx);
    vm_prog('r');
    fdb_call(&fb, &in, &out);
    vm_prog('w');
    if (dir == FDB_TO_GUEST && out.xfer)
        g_write(buf, xfer_seg(), 0, out.xfer);
    for (i = 0; i < out.nwa; i++)
        g_rmw8(out.wa[i].addr, out.wa[i].val, out.wa[i].mask);
    if (out.result_valid)
        g_write((u32)FDB_WA_RESULT + (u32)(in.al & 3) * 8, mon_data_seg(), (u16)(unsigned)out.result, 8);

    g->eax = (g->eax & 0xFFFF00FFUL) | ((u32)out.ah << 8);
    g->ecx = (g->ecx & 0xFFFF0000UL) | ((u32)out.ch << 8) | out.cl;
    g->edx = (g->edx & 0xFFFF0000UL) | ((u32)out.dh << 8) | out.dl;
    if (out.ah >= 0x20)
        g->eflags |= 1;
    else
        g->eflags &= ~1UL;
    if (trace)
        say("1B %02X%02X C%u H%u R%u N%u BX=%04X %04X:%04X -> %02X%s\n", in.ah, in.al, in.cl, in.dh, in.dl, in.ch,
               in.bx, in.es, in.bp, out.ah, out.ah >= 0x20 ? " *" : "");
    vm_prog('s');
}

/*
 * ホストのテキスト画面を控える。戻るときに screen_host で元に戻す。置き場はデータセグメントでなく XMS (vbm.h の
 * stash_write): データセグメントはスタックと同居していて、16KB の控えを置くとそのぶんスタックが減る。VRAM と XMS の
 * あいだを XMS ドライバが直接写すので、手元のバッファは要らない
 */
static FARTEXT void __far screen_save(void)
{
    tvram_saved = (u8)(stash_write(STASH_TVRAM, TVRAM_SEG, 0, TVRAM_BYTES) == 0 &&
                       stash_write(STASH_TVRAM + TVRAM_BYTES, TVRAM_SEG, TVRAM_ATTR, TVRAM_BYTES) == 0);
    if (!tvram_saved)
        say("VBM98: cannot save the host screen to extended memory; it will not be restored\n");
}

/* 起動時とリセット時の画面はテキストが消えた状態にする (見えている範囲だけ) */
static FARTEXT void __far screen_clear(void)
{
    u8 __far *code = MK_FP(TVRAM_SEG, 0);
    u8 __far *attr = MK_FP(TVRAM_SEG, TVRAM_ATTR);
    u16 i;

    for (i = 0; i < TVRAM_SHOWN; i += 2) {
        code[i] = 0x20;
        code[i + 1] = 0x00;
        attr[i] = ATTR_NORMAL;
        attr[i + 1] = 0x00;
    }
}

static FARTEXT void __far screen_host(void)
{
    if (!tvram_saved)
        return;
    stash_read(STASH_TVRAM, TVRAM_SEG, 0, TVRAM_BYTES);
    stash_read(STASH_TVRAM + TVRAM_BYTES, TVRAM_SEG, TVRAM_ATTR, TVRAM_BYTES);
}

/*
 * メモリスイッチ 1〜8 は属性面の末尾 A3FE2h から 4 バイトおき (NP2 系の bios/biosmem.h の MEMB_MSW1〜8 と
 * 同じ。design.md §15)。実物には触らず、ゲストにはそのページ (A3000h〜) の写しを見せる (setup_guest)。
 * -memsw の値はその写しに書く
 */
#define MEMSW_OFF      0x3FE2
#define MEMSW_PAGE_LIN 0xA3000UL
#define MEMSW_PAGE_SEG 0xA300
static u32 mswpage;         /* ゲストに見せるメモリスイッチのページ (物理番地) */
static u8 eff_memsw[8];     /* -memsw の値に '*' の桁のホストの値を合わせたもの。リセット時にも書く */
static int have_memsw;

static FARTEXT void __far memsw_guest(const u8 *sw)
{
    u8 __far *base = MK_FP((u16)(mswpage >> 4), 0xFE0);
    u8 buf[32];
    u8 i;

    _fmemcpy(buf, base, 32);
    for (i = 0; i < 8; i++)
        buf[2 + i * 4] = sw[i];
    _fmemcpy(base, buf, 32);
}

/* base (A3FE0h にあたる 32 バイト) からメモリスイッチ 1〜8 を読む */
static FARTEXT void __far read_memsw(const u8 __far *base, u8 *sw)
{
    u8 buf[32];
    u8 i;

    _fmemcpy(buf, base, 32);
    for (i = 0; i < 8; i++)
        sw[i] = buf[2 + i * 4];
}

/* メモリスイッチ 1〜8 を表示する。-memsw の値を組むときの元にする */
static FARTEXT void __far print_memsw(const char *label, const u8 __far *base)
{
    u8 sw[8];
    u8 i;

    read_memsw(base, sw);
    say("VBM98: %s memsw 1-8:", label);
    for (i = 0; i < 8; i++)
        say(" %02X", sw[i]);
    say("\n");
}

/* ---------------------------------------------------------------- 表示系 */

/*
 * BIOS ワークエリアのうち表示系の状態 (番地は NP2 系の BIOS 実装 bios/biosmem.h と一致。design.md §16)
 *   053Ch CRT_STS_FLAG  INT 18h AH=0Ah で設定した CRT モード (bit 7 は 24kHz の印)
 *   054Ch PRXCRT        bit 7: グラフィック表示中
 *   054Dh PRXDUPD       bit 2: いまのグラフィック GDC のクロック (1 = 5MHz。5MHz なのは 640×400 のときだけ。
 *                       資料 memsys.txt の 054Dh の項)
 */
#define WA_CRT_MODE 0x053C
#define WA_PRXCRT   0x054C
#define WA_PRXDUPD  0x054D
/* DIP スイッチから ITF が導く値の置き場 (同じく biosmem.h と一致。design.md §15) */
#define WA_SYS_TYPE   0x0480   /* CPU の種別: 00h = V30、01h = 80286、03h = 80386 以上 */
#define WA_BIOS_FLAG1 0x0501   /* bit 6: V30 */

static u8 host_crt_mode, host_prxcrt, host_prxdupd;

static FARTEXT u8 __far wa_peek(u16 off)
{
    return *(u8 __far *)MK_FP(0, off);
}

/*
 * -dipsw のとき、ITF が DIP スイッチから導いて BIOS ワークエリアに書く値を、ホストから写したあとでゲストの
 * 値に直す (式は参考実装 bios_reinitbyswitch から。design.md §15)。桁数・行数 (053Ch) は video_guest が
 * INT 18h で設定するのでここでは触らない。SW3-8 が ON のときの CPU 種別はホストの値のまま (80386 以上)
 */
static FARTEXT void __far dipsw_workarea(void)
{
    g_rmw8(WA_PRXCRT, (u8)(((dip_sw[0] & 0x01) ? 0 : 0x40) | ((dip_sw[0] & 0x80) ? 0 : 0x01)), 0x41);
    g_rmw8(WA_PRXDUPD, (u8)((dip_sw[1] & 0x80) ? 0 : 0x20), 0x20);
    g_rmw8(WA_BIOS_FLAG1, (u8)((dip_sw[2] & 0x80) ? 0x40 : 0), 0x40);
    if (dip_sw[2] & 0x80)
        g_rmw8(WA_SYS_TYPE, 0x00, 0xFF);
}

/*
 * ホストの DIP スイッチのうちポートから読める範囲を、-dipsw と同じ並び (bit n-1 = SW n、1 = OFF) に組む。
 * '*' の桁に映す元。SW2 は 31h から全部読めるが、SW1 は 1・3・8、SW3 は 8 しか読めず、他のビットは 0 にする
 * (ゲストが読める値と、ここから導くワークエリアの値には、読めるビットしか関わらない。design.md §15)
 */
static FARTEXT void __far host_dipsw(u8 *sw)
{
    u8 p33 = pio_in8(0x33), p42 = pio_in8(0x42);

    sw[0] = (u8)(((p33 & 0x08) ? 0 : 0x01) | ((p42 & 0x10) ? 0x04 : 0) | ((p42 & 0x08) ? 0x80 : 0));
    sw[1] = pio_in8(0x31);
    sw[2] = (u8)((p42 & 0x02) ? 0x80 : 0);
}

static FARTEXT void __far int18(u8 ah, u8 al, u8 ch)
{
    union REGS r;

    memset(&r, 0, sizeof r);
    r.h.ah = ah;
    r.h.al = al;
    r.h.ch = ch;
    int86(0x18, &r, &r);
}

/*
 * GDC (テキストは状態とパラメータが 60h・コマンドが 62h、グラフィックは A0h・A2h) にコマンドかパラメータを 1 バイト書く。
 * FIFO が満杯なら空くのを待つ (上限つき)
 */
static void gdc_wait(u16 stat_port)
{
    u16 n = 10000;

    while ((pio_in8(stat_port) & 0x02) && --n)
        ;
}

static void gdc_cmd(u16 stat_port, u8 cmd)
{
    gdc_wait(stat_port);
    pio_out8((u16)(stat_port + 2), cmd);
}

static void gdc_par(u16 stat_port, u8 val)
{
    gdc_wait(stat_port);
    pio_out8(stat_port, val);
}

/*
 * BIOS に CRT モード (行数・桁数・属性の種類) を設定させ、BIOS がそのとき書き直さないレジスタのうち、ゲストが
 * 書いたもの (vbm.h の vid_text) を既定に戻す: PITCH は 80、表示領域は VRAM の先頭から 1 つ (AH=0Eh)、スムーズ
 * スクロールのライン数 (CRTC の SSL) は 0。ゲストが書いていないものには触らない (ホストから引き継いだままなので、
 * 既定の値をこちらで決めなくて済む)。AH=0Ah が設定する範囲と PITCH の既定は参考実装から (design.md §12)
 */
static FARTEXT void __far text_mode(u8 mode)
{
    int18(0x0A, mode, 0);
    if (vid_text.pitch_seen) {
        gdc_cmd(0x60, 0x47);
        gdc_par(0x60, 80);
    }
    if (vid_text.pram_seen)
        int18(0x0E, 0, 0);
    if (vid_text.crtc_seen & 0x08)
        pio_out8(0x76, 0x00);
}

/* ゲストの書き込みの写しを「何も書かれていない」に戻す。パラメータの途中だったら、60h のトラップも元に戻す */
static FARTEXT void __far text_forget(void)
{
    if (vid_text.par_n)
        mon_trap_port(0x60, vid_text.par_was);
    memset(&vid_text, 0, sizeof vid_text);
}

/*
 * 表示系を電源投入直後 (BIOS が IPL を呼ぶ時点) の状態にする。ホストの BIOS に設定させるので、
 * あとで写す BIOS ワークエリアもその状態になる。初期値は NP2 系の BIOS 実装のリセット処理から:
 *   CRT モード = 04h (簡易グラフィック属性) + SW2-3 が OFF なら 20 行 (bit 1) + SW2-4 が OFF なら 40 桁 (bit 0)
 *   (bios_screeninit)。-dipsw がなければ、ホストの BIOS が起動時に同じ式で決めた現在値の下位 2 ビットを使う。
 *   グラフィックは 640×200 (上)・カラー・ページ 0・表示 OFF・8 色、デジタルパレットは恒等、GRCG は OFF
 */
/* ホストの表示状態を控える (一度だけ。リセット時の video_guest では控え直さない)。終了時に video_host が戻す */
static FARTEXT void __far video_save(void)
{
    host_crt_mode = wa_peek(WA_CRT_MODE);
    host_prxcrt = wa_peek(WA_PRXCRT);
    host_prxdupd = wa_peek(WA_PRXDUPD);
}

static FARTEXT void __far video_guest(void)
{
    u8 crt_lo;

    if (dip_on)
        crt_lo = (u8)(((dip_sw[1] & 0x04) >> 1) | ((dip_sw[1] & 0x08) >> 3));
    else
        crt_lo = (u8)(host_crt_mode & 0x03);
    int18(0x41, 0, 0);
    vid_gdisp = 0;
    vid_vsync = 0;
    int18(0x42, 0, 0x80);
    vid_glr = VID_GLR_NONE;
    text_mode((u8)(0x04 | crt_lo));
    text_forget();
    /* BIOS が 68h に書く項目のうち、モードの値から決まるもの (参考実装の bios0x18_0a): 項目 0 (簡易グラフィック属性) = ON、
       項目 2 (40 桁) = モードの bit 1、項目 5 (KAC) = モードの bit 3 (OFF)。項目 3 (文字フォント) はモードの設定では
       変わらないので、起動時にホストの状態から決めた値 (vm_setup) か、ゲストが書いた値のまま */
    vid_mode68 = (u8)((vid_mode68 & 0x08) | 0x01 | ((crt_lo & 0x02) ? 0x04 : 0));
    int18(0x0C, 0, 0);
    vid_tdisp = 1;
    int18(0x12, 0, 0);
    pio_out8(0x6A, 0x00);
    pio_out8(0x7C, 0x00);
    /* デジタルパレットの対応は A8h = #3/#7, AAh = #1/#5, ACh = #2/#6, AEh = #0/#4 (上位ニブルが若い番号) */
    vid_pal[0] = 0x37;
    vid_pal[1] = 0x15;
    vid_pal[2] = 0x26;
    vid_pal[3] = 0x04;
    pio_out8(0xA8, vid_pal[0]);
    pio_out8(0xAA, vid_pal[1]);
    pio_out8(0xAC, vid_pal[2]);
    pio_out8(0xAE, vid_pal[3]);
    /*
     * アナログパレット (16 色モード用) も電源投入時の値にする。値は NP2 の ITF が書くもの (G, R, B の
     * 順のニブル。design.md §12)。16 色モードに切り替えて書き、8 色モードに戻す。VM にはない機能なので、
     * ハードウェアになければ書いても何も起きない
     */
    {
        static const u16 defanapal[16] = {
            0x000, 0x007, 0x070, 0x077, 0x700, 0x707, 0x770, 0x777,
            0x444, 0x00F, 0x0F0, 0x0FF, 0xF00, 0xF0F, 0xFF0, 0xFFF,
        };
        u8 n;

        pio_out8(0x6A, 0x01);
        for (n = 0; n < 16; n++) {
            vid_anapal[n * 3 + 0] = (u8)((defanapal[n] >> 4) & 0x0F);
            vid_anapal[n * 3 + 1] = (u8)((defanapal[n] >> 8) & 0x0F);
            vid_anapal[n * 3 + 2] = (u8)(defanapal[n] & 0x0F);
            pio_out8(0xA8, n);
            pio_out8(0xAA, vid_anapal[n * 3 + 1]);
            pio_out8(0xAC, vid_anapal[n * 3 + 0]);
            pio_out8(0xAE, vid_anapal[n * 3 + 2]);
        }
        pio_out8(0x6A, 0x00);
        vid_color16 = 0;
    }
}

/* スクリーンショットのファイル名の先頭。-ss の値か、ドライブ 0 のイメージのファイル名の先頭 4 文字 (spec.md) */
static char shot_base[5];

static FARTEXT void __far set_shot_base(const char *path)
{
    const char *p, *name = path;
    u8 i;

    for (p = path; *p; p++)
        if (*p == '\\' || *p == '/' || *p == ':')
            name = p + 1;
    for (i = 0; i < 4 && name[i] && name[i] != '.'; i++)
        shot_base[i] = name[i];
    shot_base[i] = 0;
}

/*
 * 表示系をホストの状態に戻す。16 色モードとパレットは読み出せないので戻さない (8 色・恒等のまま。
 * MS-DOS のテキスト画面には影響しない)。カーソルは MS-DOS のプロンプトが期待する表示状態にする
 */
static FARTEXT void __far video_host(void)
{
    /*
     * グラフィックチャージャーを止める。ゲストが描画の途中で離れると、有効なまま DOS に戻る。そのままだと、
     * チャージャーを使わないソフトが VRAM を読み書きしても、プレーンの中身に届かない (design.md §12)
     */
    pio_out8(0x7C, 0x00);
    /* 054Dh の bit 5 (5MHz を使う) をゲスト用に落としていたら戻す (guest_memory)。BIOS に戻させる前に */
    *(u8 __far *)MK_FP(0, WA_PRXDUPD) = (u8)((*(u8 __far *)MK_FP(0, WA_PRXDUPD) & ~0x20) | (host_prxdupd & 0x20));
    text_mode((u8)(host_crt_mode & 0x0F));
    /*
     * グラフィック GDC をホストのクロックの設定 (クロック・SYNC・PITCH) に戻すのは BIOS にさせる。AH=42h は、054Dh の
     * bit 2 (いまのクロック) が望む状態と食い違うときだけ切り替えるので、ゲストが 5MHz にしたまま終わっても、bit 2 が
     * 2.5MHz を示していれば何もしない (実機の ROM を入れた NP21/W で確認。参考実装 bios18.c も同じ判断)。そこで
     * 「5MHz を使える (bit 5)」と「いまはホストと反対のクロック (bit 2)」を見せてから呼び、切り替えを起こさせる。
     * 済んだら bit 5 と bit 2 をホストの値に戻す (design.md §16)
     */
    *(u8 __far *)MK_FP(0, WA_PRXDUPD) =
        (u8)((*(u8 __far *)MK_FP(0, WA_PRXDUPD) & ~0x24) | 0x20 | ((host_prxdupd & 0x04) ^ 0x04));
    int18(0x42, 0, (u8)((host_prxdupd & 0x04) ? 0xC0 : 0x80));
    /*
     * クロックだけは、BIOS が切り替えなかった場合に備えて直接も書く (6Ah ← 82h・84h で 2.5MHz、83h・85h で 5MHz。
     * 資料 io_disp.txt の 6Ah の項)。ワークエリアの bit 2・5 もホストの値にそろえる
     */
    pio_out8(0x6A, (u8)((host_prxdupd & 0x04) ? 0x83 : 0x82));
    pio_out8(0x6A, (u8)((host_prxdupd & 0x04) ? 0x85 : 0x84));
    *(u8 __far *)MK_FP(0, WA_PRXDUPD) = (u8)((*(u8 __far *)MK_FP(0, WA_PRXDUPD) & ~0x24) | (host_prxdupd & 0x24));
    int18((u8)((host_prxcrt & 0x80) ? 0x40 : 0x41), 0, 0);
    int18(0x0C, 0, 0);
    int18(0x11, 0, 0);
}

/* ---------------------------------------------------------------- 起動 */

static const char *sbrom_path;
static u32 sbrom_lin;

/*
 * -sbrom: サウンド BIOS の ROM イメージをゲストの C8000h か CC000h に見せる (spec.md)。ファイルを転送バッファに
 * 読み、ページに写して、ゲスト向けの写像を差し替える。大きさは 16KB が普通で、32KB まで受け付ける
 * (4KB 単位に切り上げ、余りは FFh)。実物の同じ番地は、差し替えたページのぶんだけ見えなくなる
 */
static FARTEXT int __far sbrom_setup(const char *path, u32 lin)
{
    dos_file f;
    dimg_io io;
    u32 size, phys;
    u16 npages, i;

    if (dosio_open(&f, path, 0, &size)) {
        say("VBM98: cannot open the sound BIOS file: %s\n", path);
        return 1;
    }
    if (size == 0 || size > 0x8000UL) {
        say("VBM98: -sbrom: %s is %lu bytes; 1 to 32768 expected\n", path, (unsigned long)size);
        dosio_close(&f);
        return 1;
    }
    npages = (u16)((size + 0xFFF) >> 12);
    /* dosio_open は大きさを測るために末尾へシークしたままなので、位置を指して読む経路 (xread) を使う */
    dosio_bind(&io, &f);
    io.xfill(io.ctx, 0, 0xFF, (u16)(npages << 12));
    if (io.xread(io.ctx, 0, 0, (u16)size)) {
        say("VBM98: cannot read the sound BIOS file: %s\n", path);
        dosio_close(&f);
        return 1;
    }
    dosio_close(&f);
    phys = alloc_pages(npages);
    if (!phys)
        return 1;
    for (i = 0; i < npages; i++) {
        _fmemcpy(page_ptr(phys + ((u32)i << 12)), MK_FP((u16)(xfer_seg() + (i << 8)), 0), 0x1000);
        monmem_map(lin + ((u32)i << 12), phys + ((u32)i << 12));
    }
    say("VBM98: sound BIOS %s at %05lX (%u KB)\n", path, (unsigned long)lin, (unsigned)(size >> 10));
    return 0;
}

/*
 * ゲストのメモリの初期内容 (起動時とリセット時)。割り込みベクタ表と BIOS ワークエリアはホストのものを写し、
 * INT 1Bh のベクタを横取り印の HLT へ向け、装備情報 (FDD 2 台だけ、HDD なし)・起動装置・DIP スイッチ由来の
 * 値を直す。ホストの RAM を指すベクタの横取り印は first のときだけ登録する (リセットでは番地が同じ)。
 * 残りの RAM には触らない (実機のリセットでも RAM は残る)
 */
u32 rom_trace(u16 vec, u16 ax, u16 *info);  /* romtrace.S */
void rom_trace_moved(u16 lo, u16 hi);
int rom_writable(u16 seg, u16 off);

/*
 * ROM の入口を突き止める割り込み: タイマ・キーボード・VSYNC (ROM の BIOS が自分でハンドラを持つハードウェア割り込み) と、
 * BIOS のサービス (18h キーボード / CRT、19h RS-232C、1Ah プリンタ、1Ch カレンダ / タイマ)。
 * 1Bh は自前で処理する。1Fh は入れない (拡張メモリを使う機能があり、ゲストには拡張メモリを見せないため)。
 * ほかのハードウェア割り込みは、使うゲストが自分でハンドラを置く
 */
static const u8 rom_traced[] = { 0x08, 0x09, 0x0A, 0x18, 0x19, 0x1A, 0x1C };
/*
 * 追跡のときにハンドラへ渡す AX。ROM には無い機能番号 FF00h を使うが、INT 18h ではそれでは足りない: 常駐物が AH=FFh を
 * 自分の拡張機能の番号にしていて、ROM を呼ばずに戻る (30 行 BIOS。AX=FF00h はその機能の 1 つ。design.md §12)。
 * INT 18h は、ROM では読むだけで害のない機能 (0Bh = CRT モードのセンス、01h = キーバッファのセンス) から順に試し、
 * 最後に FF00h を試す。常駐物がどの機能を自分で処理するかは常駐物ごとに違うので、1 つに決めない
 */
static const u16 probe_ax[] = { 0x0B00, 0x0100, 0xFF00 };
#define PROBE_AX_N (sizeof probe_ax / sizeof probe_ax[0])
static u32 rom_ent[HOOK_VEC_MAX];   /* 突き止めた入口 (上位がセグメント)。0 なら無し */
/*
 * ホストのハンドラが受け持っている IRQ (マスタ・スレーブの割り込みマスクのビット)。ゲストの割り込みマスクの初期値で
 * 閉じておく (design.md §6 の規則 3)。開けたまま「EOI を出して戻る」印で受けると、装置側の要求が片付かないまま消え、
 * 立ち上がりで反応する割り込みコントローラには、以後その IRQ が来なくなる (ホストのディスクが止まる)。
 * 閉じておけば保留され、ホストに戻ってマスクを戻したときにホストのハンドラへ届く
 */
static u8 held_imr_m, held_imr_s;
static u8 rom_form[HOOK_VEC_MAX];   /* その入り方: 'a' far jmp の鎖、'b' pushf + far call、'c' MS-DOS の INT 1Ah (romtrace.S) */

/*
 * seg:off を指すベクタを、ゲストにそのまま渡してよいか (ゲストからも同じ中身で見える、本体の ROM か)。
 * E8000h 未満と 100000h 以上 (HMA) は渡さない: ホストの RAM、UMB、拡張 ROM。拡張 ROM (ディスクのボードの BIOS など) は
 * ゲストからも同じ中身で見えるが、ホストの装置のものとして扱う (design.md §6)。E8000h 以上は本体の ROM なので渡す。
 * ただし EMM ドライバが別のメモリを写しているページは、書けるならホストの RAM: MS-DOS 6.2 の EMM386.EXE は
 * /HIGHSCAN で BASIC ROM の領域も UMB にし、そこに常駐物が入る (design.md §12)。ゲストにはそのページの実物が見える。
 * 書けなければ ROM の写しとみなして渡す (guest_memory が起動時に知らせる)
 */
static FARTEXT int __far in_rom(u16 seg, u16 off)
{
    u32 l = lin(seg, off);

    if (l < 0xE8000UL || l >= 0x100000UL)
        return 0;
    return monmem_host_same(l) || !rom_writable(seg, off);
}

static FARTEXT int __far guest_memory(int first)
{
    static const u8 zero2[2] = { 0, 0 };
    u16 i, off, k;
    u8 vec[4];
    u8 ent[4];

    if (xms_move(xms_handle, guest_off, 0, xms_far(0, 0), 0x600))
        return 1;
    vec[0] = vec[1] = 0;
    vec[2] = (u8)HOOK_PAGE_SEG;
    vec[3] = (u8)(HOOK_PAGE_SEG >> 8);
    g_write(0x1B * 4, mon_data_seg(), (u16)(unsigned)vec, 4);
    /*
     * ゲストには拡張メモリがない (spec.md)。0401h が 16MB 未満の量 (128KB 単位)、0594h の語が 16MB 以上の量 (1MB 単位)。
     * ホストの XMS ドライバが 0 にしていることが多いが、それに頼らない (番地は参考実装の bios.c から。design.md §12)
     */
    g_rmw8(WA_EXTMEM, 0, 0xFF);
    g_write(WA_EXTMEM16, mon_data_seg(), (u16)(unsigned)zero2, 2);
    /*
     * ゲストには HDD がない (spec.md)。SCSI の HDD の接続フラグ (0482h) はホストのものが写っていて、ゲストの OS が
     * その HDD を探しに行っていた (実機の報告: SCSI の HDD から起動したホストで、FreeDOS(98) のゲストが進まない。
     * 報告者が 0482h を 0 にすると進むことを確かめた。design.md §6)。SASI の分は 055Dh の下位ビットで、boot_equip が 0 にする
     */
    g_rmw8(WA_SCSI_EQUIP, 0, 0xFF);
    if (dip_on)
        dipsw_workarea();
    else if (dip_gdc25)
        g_rmw8(WA_PRXDUPD, 0, 0x20);    /* 054Dh の bit 5 = SW2-8 ON (5MHz を使う)。dipsw_workarea と同じ式 */
    /*
     * ホスト側の 054Dh の bit 5 も、ゲストに見せる SW2-8 に合わせる (ゲストが動いている間だけ。video_host が戻す)。
     * エミュレータの内蔵 BIOS (NP21/W の ROM なし、DOSBox-X) は INT 18h をホストの物理メモリのワークエリアで判断する
     * ので、ゲスト側だけ変えると、ゲストの INT 18h AH=42h が 5MHz・PITCH 80 へ切り替えてしまい、2.5MHz 前提で動く
     * ゲストと食い違う (design.md §12)。実機の ROM はゲストのメモリを見るので、この書き込みは効かないが害もない
     */
    if (dip_on || dip_gdc25) {
        u8 b5 = (u8)(dip_on && !(dip_sw[1] & 0x80) ? 0x20 : 0);

        *(u8 __far *)MK_FP(0, WA_PRXDUPD) = (u8)((*(u8 __far *)MK_FP(0, WA_PRXDUPD) & ~0x20) | b5);
    }

    /*
     * ホストの RAM (MS-DOS や常駐物) を指すベクタは、ゲストのメモリには中身がない (design.md §6)。
     * ROM の BIOS が自分で面倒を見る割り込み (rom_traced) は、ROM 側の入口を突き止めてそれをゲストに渡す
     * (規則 2。入口は最初の 1 回だけ調べて覚えておく)。突き止められないものと、それ以外のベクタは横取り印へ向け、
     * 来たら (ハードウェア割り込みなら EOI を出して) 何もせずに戻す (規則 3)
     */
    /* far ポインタでベクタ表を読む書き方は gcc-ia16 6.3 の内部エラーを起こしたので、XMS の転送で手元に写す */
    if (xms_move(0, xms_far(mon_data_seg(), (u16)(unsigned)ivtbuf), 0, xms_far(0, 0), HOOK_VEC_MAX * 4))
        return 1;
    if (first) {
        u32 moved = 0;

        for (i = 0; i < 24; i++)
            if (!monmem_host_same(0xE8000UL + (u32)i * 0x1000UL))
                moved |= 1UL << i;
        rom_trace_moved((u16)moved, (u16)(moved >> 16));
        for (i = 0; i < sizeof rom_traced; i++) {
            const u8 *e = ivtbuf + rom_traced[i] * 4;
            u16 rej[4];

            if (in_rom((u16)(e[2] | (e[3] << 8)), (u16)(e[0] | (e[1] << 8))))
                continue;
            for (k = 0; k < PROBE_AX_N && !rom_ent[rom_traced[i]]; k++) {
                u16 ax = probe_ax[rom_traced[i] == 0x18 ? k : PROBE_AX_N - 1];

                rom_ent[rom_traced[i]] = rom_trace(rom_traced[i], ax, rej);
                rom_form[rom_traced[i]] = (u8)rej[3];
                /* 入口として使えない入り方で ROM に入った所。実機の報告から、未知の横取りの形を知るための材料 */
                if (rej[1])
                    say("VBM98: INT %02Xh (AX=%04X) enters the ROM at %04X:%04X with %u bytes pushed, not usable as its entry\n",
                        rom_traced[i], ax, rej[1], rej[0], rej[2]);
                if (rom_traced[i] != 0x18)
                    break;
            }
        }
        say("VBM98: vectors into host RAM, redirected:");
    }
    held_imr_m = held_imr_s = 0;
    for (i = 0; i < HOOK_VEC_MAX; i++) {
        const u8 *e = ivtbuf + i * 4;
        u16 vseg = (u16)(e[2] | (e[3] << 8)), voff = (u16)(e[0] | (e[1] << 8));
        int rom, fdc = i == 0x12 || i == 0x13;

        if (i == 0x1B)
            continue;
        rom = in_rom(vseg, voff);
        /* FDC の割り込みは ROM を指していても印にし、実物の割り込みだけを ROM へ進める (vbm.h の fdc_rom) */
        if (fdc) {
            fdc_rom[i - 0x12][0] = rom ? voff : 0;
            fdc_rom[i - 0x12][1] = rom ? vseg : 0;
        } else if (rom) {
            continue;
        }
        if (rom_ent[i]) {
            ent[0] = (u8)rom_ent[i];
            ent[1] = (u8)(rom_ent[i] >> 8);
            ent[2] = (u8)(rom_ent[i] >> 16);
            ent[3] = (u8)(rom_ent[i] >> 24);
            g_write((u32)i * 4, mon_data_seg(), (u16)(unsigned)ent, 4);
            continue;
        }
        /*
         * 印で受ける IRQ は閉じる。キーボード (IR1) は閉じない: モニタがホットキーをこの割り込みで拾う。
         * マスタの IR7 も閉じない: スレーブの中継で、閉じるとスレーブ側の割り込みが全部止まる
         */
        if (i >= 0x08 && i <= 0x0F && i != 0x09 && i != 0x0F)
            held_imr_m |= (u8)(1 << (i - 0x08));
        else if (i >= 0x10 && i <= 0x17 && !rom)
            held_imr_s |= (u8)(1 << (i - 0x10));
        off = (u16)(HOOK_VEC_OFF + i * 4);
        ent[0] = (u8)off;
        ent[1] = (u8)(off >> 8);
        ent[2] = (u8)HOOK_PAGE_SEG;
        ent[3] = (u8)(HOOK_PAGE_SEG >> 8);
        g_write((u32)i * 4, mon_data_seg(), (u16)(unsigned)ent, 4);
        if (first) {
            mon_hook_add(HOOK_PAGE_LIN + off, HOOK_VEC);
            if (!rom)
                say(" %02X", i);
        }
    }
    if (first) {
        say("\nVBM98: vectors into host RAM, traced to their ROM entries:");
        for (i = 0; i < HOOK_VEC_MAX; i++)
            if (rom_ent[i])
                say(" %02X=%04X:%04X(%c)", i, (u16)(rom_ent[i] >> 16), (u16)rom_ent[i], rom_form[i]);
        say("\n");
        /*
         * ROM の BIOS の割り込みなのに入口を突き止められなかったもの。ゲストでは何もしない印になるので、
         * 18h ならキー入力も画面の制御も効かなくなる。黙って起動すると、原因が分からないまま操作できなくなる
         */
        for (i = 0; i < sizeof rom_traced; i++) {
            const u8 *e = ivtbuf + rom_traced[i] * 4;

            if (!rom_ent[rom_traced[i]] && !in_rom((u16)(e[2] | (e[3] << 8)), (u16)(e[0] | (e[1] << 8))))
                say("VBM98: warning: INT %02Xh is hooked in the host and its ROM entry was not found; "
                    "in the guest it does nothing%s\n", rom_traced[i],
                    rom_traced[i] == 0x18 ? " (the BIOS for the keyboard and the screen)" :
                    rom_traced[i] == 0x09 ? " (the keyboard interrupt)" : "");
        }
        /*
         * E8000h 以上で、EMM ドライバが写し替えたページを指しているのに、書けないので ROM の写しとみなして渡した
         * ベクタ (in_rom)。本体の ROM の写しを同じ番地に置いているだけなら害はない。そうでなければ、ゲストには
         * その番地の実物が見えるので、呼ばれると無関係な所へ飛ぶ。どちらなのかは見分けていない (design.md §6)
         * ので、実機の報告で分かるように出す
         */
        {
            u8 any = 0;

            for (i = 0; i < HOOK_VEC_MAX; i++) {
                const u8 *e = ivtbuf + i * 4;
                u16 vseg = (u16)(e[2] | (e[3] << 8)), voff = (u16)(e[0] | (e[1] << 8));

                if (i == 0x1B || monmem_host_same(lin(vseg, voff)) || !in_rom(vseg, voff))
                    continue;
                say("%s %02X=%04X:%04X", any ? "" : "VBM98: note: vectors into read-only memory the EMM driver "
                    "remapped, passed to the guest unchanged:", i, vseg, voff);
                any = 1;
            }
            if (any)
                say("\n");
        }
    }

    /*
     * 20h 以上のベクタ。ホストの DOS や常駐物、以前に動いたソフトの残り物が入っている。本体の ROM を指すものと
     * 0000:0000 (未設定) はそのまま渡し、ほか (ホストの RAM、拡張 ROM。in_rom) は IRET 1 バイトへ向ける (規則 3)。
     * RAM を指すものをそのまま渡すと、ゲストがその割り込みを出したときに、中身のないゲストの RAM へ飛ぶ。
     * 拡張 ROM (サウンド BIOS など) を指すものも渡していない (design.md §6)
     */
    ent[0] = (u8)HOOK_IRET_OFF;
    ent[1] = (u8)(HOOK_IRET_OFF >> 8);
    ent[2] = (u8)HOOK_PAGE_SEG;
    ent[3] = (u8)(HOOK_PAGE_SEG >> 8);
    off = 0;
    for (i = HOOK_VEC_MAX; i < 256; i++) {
        const u8 *e = ivtbuf + (i % HOOK_VEC_MAX) * 4;
        u16 vseg, voff;

        if (i % HOOK_VEC_MAX == 0 &&
            xms_move(0, xms_far(mon_data_seg(), (u16)(unsigned)ivtbuf), 0, xms_far(0, (u16)(i * 4)), HOOK_VEC_MAX * 4))
            return 1;
        vseg = (u16)(e[2] | (e[3] << 8));
        voff = (u16)(e[0] | (e[1] << 8));
        if ((vseg | voff) == 0 || in_rom(vseg, voff))
            continue;
        g_write((u32)i * 4, mon_data_seg(), (u16)(unsigned)ent, 4);
        off++;
    }
    if (first)
        say("VBM98: vectors 20-FF into host RAM, pointed at an IRET: %u\n", off);
    return 0;
}

/*
 * 横取り印のページを置く番地を決める (vbm.h、design.md §5)。C0000h〜DFFFFh (拡張 ROM の領域) を 4KB ずつ見て、
 * ホストに何も載っていない (全部 FFh に読める) ページのうち、いちばん上を使う。-sbrom を置く範囲は避ける。
 * なければ BASIC ROM 領域の末尾 (F7000h) にする。あわせて、領域の様子を 1 行で表示する (動作報告の材料)
 */
#define UPPER_FIRST 0xC000
#define UPPER_LAST  0xDF00
static u16 force_hook_seg;      /* 開発用 (-hookseg): 探した結果を使わず、このセグメントに置く (0 なら探す) */

static FARTEXT int __far page_is_empty(u16 seg)
{
    const u8 __far *p = MK_FP(seg, 0);

    /* 先頭が FFh で、1 バイトずらした自分自身と一致すれば全部 FFh。far ポインタを添字で回さない (CLAUDE.md の規約) */
    return *p == 0xFF && _fmemcmp(MK_FP(seg, 0), MK_FP(seg, 1), 0xFFF) == 0;
}

static FARTEXT u16 __far pick_hook_seg(void)
{
    char map[33];
    u16 seg, found = 0;
    u8 i = 0;

    for (seg = UPPER_FIRST; seg <= UPPER_LAST; seg += 0x100) {
        u32 l = (u32)seg << 4;
        int empty = page_is_empty(seg);

        map[i++] = empty ? '.' : '#';
        if (empty && !(sbrom_path && l >= sbrom_lin && l < sbrom_lin + 0x8000UL))
            found = seg;
    }
    map[i] = 0;
    say("VBM98: upper memory C0000-DFFFF, 4KB each (. = empty): %s\n", map);
    return found ? found : HOOK_SEG_FALLBACK;
}

/*
 * EMM の下で、上位メモリ (A0000h〜FFFFFh) のうちサーバが別のメモリを写している範囲を表示する (動作報告の材料)。
 * そこでホストに見えているのはホストの RAM (UMB や EMS のページ枠) で、ゲストには実物 (ROM か空き) が見える
 */
static FARTEXT void __far show_remapped(void)
{
    u32 l, from = 0;
    u8 any = 0;

    say("VBM98: upper memory remapped by the EMM driver:");
    for (l = RAM_TOP; l <= 0x100000UL; l += 0x1000UL) {
        if (l < 0x100000UL && !monmem_host_same(l)) {
            if (!from)
                from = l;
        } else if (from) {
            say(" %05lX-%05lX", (unsigned long)from, (unsigned long)(l - 1));
            from = 0;
            any = 1;
        }
    }
    say("%s\n", any ? "" : " none");
}

/*
 * ゲストの器を作る (一度だけ): ゲスト用メモリの確保、横取り印とリセットベクタのページ、メモリスイッチの
 * ページの写し、サウンド BIOS、ページ表、モニタの初期化。中身は guest_memory が入れる
 */
static FARTEXT int __far setup_guest(u32 tables)
{
    u32 lock, phys, hookpage, rompage, page0save;
    const u8 __far *rom;
    u8 __far *p;
    u16 i;

    if (xms_init()) {
        say("VBM98: no XMS driver\n");
        return 1;
    }
    /* ゲストの 640KB + 4KB 境界に揃えるぶん + ホスト側の控え (vbm.h の STASH_KB) */
    if (xms_alloc(GUEST_KB + 4 + STASH_KB, &xms_handle) || xms_lock(xms_handle, &lock)) {
        say("VBM98: cannot allocate %u KB of extended memory\n", GUEST_KB + 4 + STASH_KB);
        return 1;
    }
    phys = (lock + 0xFFF) & ~0xFFFUL;
    guest_off = phys - lock;
    xms_a20(1);
    /*
     * ゲストの RAM を 0 で埋める (電源投入後の姿。design.md §6)。XMS で確保した領域には前の内容が残っている。
     * リセットでは消さない (§10)
     */
    _fmemset(MK_FP(xfer_seg(), 0), 0, 0x8000);
    for (i = 0; i < GUEST_KB / 32; i++)
        if (g_write((u32)i * 0x8000UL, xfer_seg(), 0, 0x8000)) {
            say("VBM98: cannot clear the guest memory\n");
            return 1;
        }

    hookpage = alloc_pages(1);
    rompage = alloc_pages(1);
    if (!hookpage || !rompage)
        return 1;
    p = page_ptr(hookpage);
    for (i = 0; i < 0x1000; i++)
        p[i] = 0xF4;
    p[HOOK_IRET_OFF] = 0xCF;
    rom = page_ptr(RESET_LIN & ~0xFFFUL);
    p = page_ptr(rompage);
    for (i = 0; i < 0x1000; i++)
        p[i] = rom[i];
    p[RESET_LIN & 0xFFF] = 0xF4;

    hook_seg = pick_hook_seg();
    if (force_hook_seg)
        hook_seg = force_hook_seg;
    say("VBM98: hook page at %04X0%s\n", hook_seg,
        hook_seg != HOOK_SEG_FALLBACK ? "" : force_hook_seg ? " (the last 4KB of the BASIC ROM is hidden from the guest)" :
        " (no empty page found; the last 4KB of the BASIC ROM is hidden from the guest)");
    monmem_build(&pg, tables, phys);
    monmem_map(HOOK_PAGE_LIN, hookpage);
    monmem_map(RESET_LIN & ~0xFFFUL, rompage);
    /*
     * メモリスイッチのあるページ (A3000h〜A3FFFh。80 桁 × 25 行の属性は A2F9Fh までなので表示には使われない)
     * はゲスト専用の写しに差し替える。NP21/W は実物の領域への書き込みを無視するし、実機では電池で保持される
     * 値を汚さずに済む。ゲストが書いた値は終了時に捨てる (design.md §15)
     */
    mswpage = alloc_pages(1);
    if (!mswpage)
        return 1;
    _fmemcpy(page_ptr(mswpage), MK_FP(MEMSW_PAGE_SEG, 0), 0x1000);
    monmem_map(MEMSW_PAGE_LIN, mswpage);
    if (sbrom_path && sbrom_setup(sbrom_path, sbrom_lin))
        return 1;
    mon_init(&pg);
    /* EMM の下では、ホスト向けの 0 番ページ表の先頭 1MB をサーバに埋めさせ、切替を VCPI 経由にする (mon.h) */
    if (v86 && mon_vcpi_setup(pg.pde0_host & ~0xFFFUL)) {
        say("VBM98: VCPI setup (AX=DE01h) failed\n");
        return 1;
    }
    if (v86)
        show_remapped();
    /*
     * ゲストの 0 番ページは、ゲストが動いている間だけ実メモリの 0 番ページに置く (design.md §3)。置き場はゲスト用
     * メモリの先頭のまま (ホスト世界にいる間の中身はそこにある) で、ホストの中身の控えに 1 ページ使う
     */
    if (!dev_nopage0) {
        page0save = alloc_pages(1);
        if (!page0save)
            return 1;
        monmem_page0(phys, page0save);
        mon_page0_on = 1;
    }
    mon_hook_add(HOOK_PAGE_LIN, HOOK_INT1B);
    mon_hook_add(RESET_LIN, HOOK_RESET);
    mon_hook_add(HOOK_PAGE_LIN + HOOK_KBD_OFF, HOOK_KBD);
    mon_hook_add(HOOK_PAGE_LIN + HOOK_FEED_OFF, HOOK_FEED);
    return guest_memory(1);
}

/*
 * IPL を読んで置く。1024 バイト/セクタの 2HD・2DD は 1FC0:0000 に 1024 バイト、
 * それ以外 (128 バイト/セクタ、1.44MB) は 1FE0:0000 に 512 バイト (参考実装の起動手順に合わせた)。
 * 進入時のレジスタは AL = 起動装置の DA/UA、ほかは 0、SS:SP = 0000:7C00 (推測)
 */
static FARTEXT int __far load_ipl(struct mon_guest *g)
{
    const dimg_track *t;
    struct fdb_in in;
    struct fdb_out out;
    u16 seg, bytes;
    u8 n;
    u8 equip[2];

    /*
     * 装備情報と起動装置はドライブ 0 のイメージの種別で決まる。ワークエリアのほかの項目 (guest_memory) と一緒に
     * 書かないのは、-fdd0 を付けずに起動したときは、その時点でまだイメージが選ばれていないため
     */
    boot_equip(equip);
    g_write(FDB_WA_EQUIP, mon_data_seg(), (u16)(unsigned)equip, 2);
    g_rmw8(WA_BOOT, boot_dua(), 0xFF);
    if (dimg_get_track(&imgs[0], 0, 0, &t) || !t->nsect) {
        say("VBM98: drive 0 has no track 0\n");
        return 1;
    }
    n = t->sect[0].n;
    if (n == 0 || imgs[0].media == DIMG_MEDIA_144) {
        seg = 0x1FE0;
        bytes = 512;
    } else {
        seg = 0x1FC0;
        bytes = 1024;
    }
    memset(&in, 0, sizeof in);
    in.ah = 0x56;
    in.al = boot_dua();
    in.ch = n;
    in.dl = 1;
    in.bx = bytes;
    in.es = seg;
    fdb_call(&fb, &in, &out);
    if (out.ah != 0 || out.xfer != bytes) {
        u8 i;

        say("VBM98: cannot read the IPL (status %02X)\n", out.ah);
        /* 切り分けの材料。IPL のセクタの ID (H か N が合わない、収録時のステータスが異常) はイメージを見ないと分からない */
        if (!dimg_get_track(&imgs[0], 0, 0, &t)) {
            say("VBM98: track 0 has %u sector IDs; those with R=1 (C/H/N/recorded status):", t->nsect);
            for (i = 0; i < t->nsect; i++)
                if (t->sect[i].r == 1)
                    say(" %02X/%02X/%02X/%02X", t->sect[i].c, t->sect[i].h, t->sect[i].n, t->sect[i].status);
            say("\n");
        }
        return 1;
    }
    if (fb.cmiss)
        say("VBM98: drive 0: the ID of the IPL sector has a cylinder number other than 0 (matched without it)\n");
    g_write(lin(seg, 0), xfer_seg(), 0, bytes);

    memset(g, 0, sizeof *g);
    g->cs = seg;
    g->ip = 0;
    g->eax = boot_dua();
    g->esp = 0x7C00;
    g->eflags = EFL_IF;
    return 0;
}

/*
 * ここから先の表示を、ホストの画面を戻したあとでもう一度出す (log.h の say_keep)。置き場は転送バッファの後ろ半分
 * (前半分は log_hold が使う)。ゲストが動いている間は転送バッファをディスクの読み書きとスクリーンショットに使うので、
 * 呼ぶのはゲストを動かす前と、終了が決まったあとだけ
 */
static FARTEXT void __far keep_on(void)
{
    say_keep(xfer_seg(), 0x8000, 0x7FFF);
}

/*
 * メニューの結果を残す。終了は表示にも出す (理由の分からない終了を作らない)。再開はゲストの画面を汚さないよう、
 * ログにだけ書く。リセットは reset_vm が表示する
 */
static FARTEXT void __far note_menu(const char *why, int mrc)
{
    if (mrc == MENU_EXIT) {
        keep_on();
        say("VBM98: exit from the VM menu (%s)\n", why);
    }
    else if (mrc == MENU_RESUME)
        log_line("VBM98: VM menu (%s): resumed\n", why);
}

/* 仮想の DMA コントローラを電源投入時の状態にする: 全チャネルを閉じ、ほかは 0 */
static FARTEXT void __far dma_reset(void)
{
    memset(&vdma, 0, sizeof vdma);
    vdma.mask = 0x0F;
    vdma_opened = 0;
}

/*
 * ゲストが DMA のチャネルを開けたら、その設定を記録に残す。いまは転送を代行していない (design.md §20) ので、
 * DMA を使うソフトは動かない。どのソフトがどう使うかを知る材料にする。ゲストの画面を汚さないようログにだけ書き、
 * 回数は終了時に表示する
 */
static u16 dma_opens;

static FARTEXT void __far dma_note(void)
{
    u8 ch, opened = vdma_opened;

    vdma_opened = 0;
    for (ch = 0; ch < 4; ch++)
        if (opened & (1 << ch)) {
            if (dma_opens != 0xFFFF)
                dma_opens++;
            log_line("VBM98: guest opened DMA channel %u: mode %02X, address %02X%02X%04X, count %04X (no transfer is performed)\n",
                     ch, vdma.mode[ch], vdma.xbank[ch], vdma.bank[ch], vdma.addr[ch], vdma.count[ch]);
        }
}

static FARTEXT void __far print_hits(void)
{
    u16 v;

    say("VBM98: redirected vector hits:");
    for (v = 0; v < HOOK_VEC_MAX; v++)
        if (vec_hits[v])
            say(" %02X=%u", v, vec_hits[v]);
    say("\n");
    if (media_given || fdc_passed)
        say("VBM98: FDC interrupts: given to the guest for media changes: %u; from the hardware, passed to the ROM: %u\n",
            media_given, fdc_passed);
    if (fb.cmiss)
        say("VBM98: sectors matched without the cylinder number in their ID: %u\n", fb.cmiss);
    if (dma_opens)
        say("VBM98: DMA channels opened by the guest (DMA is not transferred yet): %u\n", dma_opens);
    /* 実機の報告で、どの CPU がこうなのかを知るための材料 (mon.h) */
    if (mon_errhi_seen)
        say("VBM98: this CPU leaves the upper half of exception error codes non-zero (%04X)\n", mon_errhi_seen);
}

/* ---------------------------------------------------------------- メニューからの再開 */

/*
 * メニューのあいだに離された修飾キー (CTRL か SHIFT) と GRPH の break コードをゲストに届ける (design.md §9)。
 * ゲストのキーボード割り込みのハンドラを、IRET の戻り先を横取り印 (HOOK_KBD) にして呼ぶ。
 * ハンドラが 41h を読むとモニタが kbd_code を返す。IRET で横取り印に来たら (X_KBD_DONE) 次を
 * 注入するか、控えておいた本来の CS:IP に戻す。FLAGS は注入時に積んだ元の値を IRET が戻している
 */
static u8 inject_queue[KBD_TAP_MAX + 2];
static u8 inject_n, inject_i;
static u8 inject_busy;      /* 注入したハンドラがまだ戻っていない (resume_cs:resume_ip が生きている) */
static u16 resume_cs, resume_ip;
static u8 resume_due;       /* メニューのあいだに離された修飾キーと GRPH の符号を、まだ待ち行列に入れていない */
/* ホスト世界で控えたキーの行き先 (止めたときの表示に出す): ゲストへ渡した数、あふれて捨てた数、見送ったホットキーの数 */
static u16 tap_fed, tap_dropped, tap_hot;

static u8 pic_read(u8 cmd_port, u8 ocw3);

static u8 fdc_irq_seen;     /* ゲストのマスクで FDC の割り込みが開いているのを見た */

/*
 * 媒体の入れ替えの割り込みを、いまゲストに渡せるか。スレーブに処理中の割り込みがあれば待つ (理由は feed_keys の EOI と
 * 同じ)。ゲストが閉じていれば、実物の割り込みコントローラと同じく、開くまで待つ。ただし、起動時から閉じているのは
 * ゲストではなくホストの都合 (ホストの DOS がそうしているか、guest_memory の held_imr_s) で、ゲストは知らないので、
 * 一度開いているのを見るまでは開いているものとして扱う
 */
static int media_ready(void)
{
    u8 shut = (u8)((guest_imr_m & 0x80) | (guest_imr_s & (guest_if640 ? 0x04 : 0x08)));

    if (!shut)
        fdc_irq_seen = 1;
    return (media_due[0] | media_due[1]) && !(shut && fdc_irq_seen) && !pic_read(0x08, 0x0B);
}

/* 次の 1 つを渡す。media (media_ready の結果) が真なら媒体の入れ替え (INT 12h・13h)、偽なら待ち行列のキー (INT 09h) */
static void inject_next(struct mon_guest *g, int media)
{
    u8 frame[6], vec[4], v = 0x09;
    u16 sp = (u16)g->esp;

    resume_cs = g->cs;
    resume_ip = g->ip;
    frame[0] = (u8)HOOK_KBD_OFF;
    frame[1] = (u8)(HOOK_KBD_OFF >> 8);
    frame[2] = (u8)HOOK_PAGE_SEG;
    frame[3] = (u8)(HOOK_PAGE_SEG >> 8);
    frame[4] = (u8)g->eflags;
    frame[5] = (u8)(g->eflags >> 8);
    sp = (u16)(sp - 6);
    g_write(lin(g->ss, sp), mon_data_seg(), (u16)(unsigned)frame, 6);
    g->esp = (g->esp & 0xFFFF0000UL) | sp;
    if (media) {
        v = (u8)(guest_if640 ? 0x12 : 0x13);
        media_take();
    } else {
        kbd_code = inject_queue[inject_i++];
        kbd_pending = 1;
    }
    g_read((u32)v * 4, mon_data_seg(), (u16)(unsigned)vec, 4);
    g->ip = (u16)(vec[0] | (vec[1] << 8));
    g->cs = (u16)(vec[2] | (vec[3] << 8));
    g->eflags &= ~(u32)(EFL_IF | EFL_TF);
    inject_busy = 1;
}

static void kbd_done(struct mon_guest *g)
{
    int media = media_ready();

    g->cs = resume_cs;
    g->ip = resume_ip;
    fdc_given = 0;
    if (!fdc_pend && !fdc_left)
        fdc_ask = 0;
    if (media || inject_i < inject_n)
        inject_next(g, media);
    else
        inject_busy = 0;
}

/*
 * ホスト世界にいる間に控えたキー (kbdtap.S) を、ゲストのキーボード割り込みのハンドラへ順に渡す (design.md §7)。
 * メニューのあいだに離された修飾キーと GRPH の符号 (resume_due) と、媒体の入れ替えの割り込み (media_due) も、
 * その前に同じ条件で渡す。
 * ゲストへ入る前に毎回呼ぶ。渡せるのは、ゲストが割り込みを受けられ (IF=1)、処理中の割り込みが無いときだけ:
 * ハンドラが出す EOI は、処理中のもののうち優先順位のいちばん高い 1 つを片付けるので、別の割り込みの処理の途中で
 * 渡すと、その割り込みを片付けてしまう。渡せないときは控えたまま次の機会を待つ。
 * 修飾キーの状態はここでも追う (kbd_note)。ホスト世界にいる間に押し終えたホットキーは、ゲストへ渡さずに捨てる
 */
static void feed_keys(struct mon_guest *g)
{
    static u8 codes[KBD_TAP_MAX];
    u8 i, n;
    int media;

    if (inject_busy)
        return;
    media = media_ready();
    if (!media && (!resume_due && !kbd_tap_count() && (dev_feed_i == dev_feed_n || !dev_feed_ok)))
        return;
    _disable();
    if (!(g->eflags & EFL_IF) || pic_read(0x00, 0x0B)) {
        _enable();
        /*
         * いまは渡せない。このあとゲストがホスト世界へ戻ってこないと渡す機会がないので、ring 0 側に、次にゲストへ
         * 渡すハードウェア割り込みのハンドラが戻った所で抜けさせる (vbm.h の kbd_feed_wait)
         */
        if (!kbd_feed_wait)
            kbd_feed_wait = 1;
        return;
    }
    n = kbd_tap_take(codes);
    tap_dropped += kbd_tap_lost();
    _enable();
    while (dev_feed_ok && dev_feed_i < dev_feed_n && n < KBD_TAP_MAX)
        codes[n++] = dev_feed[dev_feed_i++];
    inject_n = inject_i = 0;
    if (resume_due) {
        resume_due = 0;
        inject_queue[inject_n++] = (u8)(kbd_mod_sc | 0x80);     /* 修飾キーの break (make + 80h) */
        inject_queue[inject_n++] = 0xF3;                        /* GRPH の break */
    }
    for (i = 0; i < n; i++) {
        if (kbd_note(codes[i])) {
            tap_hot++;
        } else {
            inject_queue[inject_n++] = codes[i];
            tap_fed++;
        }
    }
    if (media || inject_n)
        inject_next(g, media);
}

/* ---------------------------------------------------------------- リセット */

static u8 init_imr_m, init_imr_s;   /* ゲストの割り込みマスクの起動時の値 (リセットで戻す) */

/*
 * グラフィック VRAM を消す (起動時とリセット時。design.md §16)。消さないと、前に動かしていたソフトの絵が、次のソフトが
 * 描き直すまで残る。実機では、電源投入とリセットボタンのあとは消えている (ITF が消す。利用者の知識で、確かめてはいない)。
 * B・R・G の 3 プレーンを、ページ 0 と 1 の両方 (描画ページのポート A6h で切り替える)。16 色用の第 4 プレーン
 * (E0000h〜E7FFFh) は、あると分かっているときだけ: ワークエリア 054Ch の bit 2 (拡張 G-VRAM あり。design.md §12 の資料) が
 * 立っていて、EMM ドライバがそこに別のメモリを写していないとき (写されていれば、そこはホストの常駐物のメモリ)。
 * グラフィックチャージャーを止めたあと (video_guest の 7Ch ← 00h) に呼ぶ。有効なままだと、書いた値がプレーンに届かない
 */
static FARTEXT void __far gvram_clear(void)
{
    u8 page, e = (u8)((host_prxcrt & 0x04) != 0);
    u32 l;

    for (l = 0xE0000UL; e && l < 0xE8000UL; l += 0x1000UL)
        if (!monmem_host_same(l))
            e = 0;
    for (page = 0; page < 2; page++) {
        pio_out8(0xA6, page);
        _fmemset(MK_FP(0xA800, 0), 0, 0x8000);
        _fmemset(MK_FP(0xB000, 0), 0, 0x8000);
        _fmemset(MK_FP(0xB800, 0), 0, 0x8000);
        if (e) {
            /* 16 色モードの間に書く。8 色モードのままだと、DOSBox-X では第 4 プレーンに届かない (実機でどうかは未確認) */
            pio_out8(0x6A, 0x01);
            _fmemset(MK_FP(0xE000, 0), 0, 0x8000);
            pio_out8(0x6A, 0x00);
        }
    }
    pio_out8(0xA6, 0);
    log_line("VBM98: graphics VRAM cleared (planes B R G%s, pages 0 and 1)\n", e ? " E" : "; plane E left alone");
}

/*
 * 仮想マシンをイメージから再起動する (ゲストが FFFF0h へ飛んだ、CTRL+GRPH+DEL、メニュー。design.md §10)。
 * 表示系、ベクタ表とワークエリア、メモリスイッチの写し、キーボードの状態、割り込みマスクを起動時の状態に
 * 戻し、画面を消して、IPL を読み直す。ゲストの RAM の残りは消さない。ドライブ 0 が空なら選ばせる。
 * 0 で再開、1 で失敗、2 で取り消し
 */
/* 見送ったスクリーンショットがある (vbm.h の shot_wait。ring 0 側が数えているか、数え終えて戻ってきた) */
static u8 shot_held;

static FARTEXT int __far vm_reset(struct mon_guest *g)
{
    shot_held = 0;
    shot_wait = 0;
    mon_trap_port(0x7C, 0);
    video_guest();
    _fmemcpy(page_ptr(mswpage), MK_FP(MEMSW_PAGE_SEG, 0), 0x1000);
    if (have_memsw)
        memsw_guest(eff_memsw);
    if (guest_memory(0))
        return 1;
    screen_clear();
    gvram_clear();
    kbd_pending = 0;
    inject_n = inject_i = 0;
    inject_busy = 0;
    resume_due = 0;
    media_due[0] = media_due[1] = 0;
    fdc_given = fdc_ask = fdc_pend = fdc_left = 0;
    fdc_irq_seen = 0;
    kbd_feed_wait = 0;
    dma_reset();
    guest_imr_m = init_imr_m;
    guest_imr_s = init_imr_s;
    if (dev_tick)
        guest_imr0 = (u8)(guest_imr_m & 1);
    if (!fb.img[0] && !menu_pick_boot())
        return 2;
    return load_ipl(g) ? 1 : 0;
}

static FARTEXT void __far isr_settle(const char *what);

/* リセットの入口の共通処理。why は表示用 (guest / hotkey / menu) */
static FARTEXT void __far reset_vm(struct mon_guest *g, const char *why, int *running, int *code)
{
    int r;

    /* 起動し直せなかったときは、その理由を出して終わる */
    keep_on();
    say("VBM98: reset (%s)\n", why);
    isr_settle("the guest was reset");
    r = vm_reset(g);
    if (r) {
        *running = 0;
        if (r == 1)
            *code = 1;
    } else {
        say_keep(0, 0, 0);
    }
}

/* 進み具合の表示 (vbm.h)。ホスト側から。テキスト表示が消されていても見えるように、毎回 ON にする */
static u16 prog_enters, prog_rc;

static void prog_put(u8 col, char c)
{
    u16 __far *pc = MK_FP(TVRAM_SEG, col * 2);
    u16 __far *pa = MK_FP(TVRAM_SEG, TVRAM_ATTR + col * 2);

    *pc = (u8)c;
    *pa = 0xE1;
}

static void prog_hex(u8 col, u16 v)
{
    static const char hex[] = "0123456789ABCDEF";

    prog_put(col, hex[v >> 12]);
    prog_put((u8)(col + 1), hex[(v >> 8) & 15]);
    prog_put((u8)(col + 2), hex[(v >> 4) & 15]);
    prog_put((u8)(col + 3), hex[v & 15]);
}

void vm_prog(char phase)
{
    if (!prog_on)
        return;
    gdc_cmd(0x60, 0x0D);
    prog_put(PROG_COL, 'E');
    prog_hex(PROG_COL + 1, prog_enters);
    prog_put(PROG_COL + 6, 'X');
    prog_hex(PROG_COL + 7, prog_rc);
    prog_put(PROG_COL + 12, 'P');
    prog_put(PROG_COL + 13, phase);
    prog_put(PROG_COL_I - 1, 'I');
    prog_put(PROG_COL_K - 1, 'K');
}

/*
 * メニューのあいだグラフィック表示を消す (BCTRL の STOP)。VRAM とパレットには触らない (design.md §9)。
 * 閉じるときは、ゲストが表示 ON にしていた (vid_gdisp) なら BCTRL の START で戻す。テキスト表示はメニューが
 * INT 18h で ON にするので、ゲストが消していた (vid_tdisp = 0) なら閉じるときに STOP で消し直す
 */
/*
 * KAC (コードアクセス) モード (vbm.h の vid_mode68) も同じ時機で扱う。ON のままメニューを描くと、漢字が 1 バイトの
 * 文字として描かれて読めない (実機の報告: PC-9821Ap2 で、終了の確認が読めない画面になった。design.md §12)
 */
/*
 * テキスト画面の行数・桁数・表示領域も同じ時機で扱う (design.md §9)。メニューは 25 行・80 桁で描くので、開くときに
 * BIOS にそのモードを設定させる。閉じるときは 2 段で戻す:
 *   1. BIOS に、ゲストのワークエリアにあるモード (053Ch) を設定させる。ゲストが BIOS で設定した状態はこれで戻る
 *   2. ゲストがポートに直接書いたレジスタ (vbm.h の vid_text) を、その値で上から書き直す
 * 1 だけでは、BIOS を通さずに画面を作るゲストの設定が BIOS の既定値になる。2 だけでは、BIOS がポートを通さない
 * エミュレータで何も戻らず、ゲストが一度も書いていないレジスタの値も決められない。
 * カーソルを消すのにも BIOS (AH=12h) を使うが、これは CSRFORM の「1 行のライン数」もワークエリアの値で書き直す。
 * ホスト世界のワークエリアはホストのものなので、先にモードを設定させてワークエリアと画面を揃えておかないと、
 * ゲストの行数がホストの行数で上書きされて文字が崩れる
 */
#define MENU_CRT_MODE 0x04      /* 25 行・80 桁、簡易グラフィック属性 (電源投入時と同じ並び。design.md §16) */

static FARTEXT u8 __far guest_crt_mode(void)
{
    g_read(WA_CRT_MODE & ~1UL, mon_data_seg(), (u16)(unsigned)word_buf, 2);
    return word_buf[WA_CRT_MODE & 1];
}

static FARTEXT void __far text_note_bytes(const char *name, const u8 *p, u8 n, u16 seen)
{
    u8 i;

    if (!seen)
        return;
    log_line("; %s", name);
    for (i = 0; i < n; i++) {
        if (seen & (1U << i))
            log_line(" %02X", p[i]);
        else
            log_line(" --");
    }
}

/* ゲストの画面がメニューの画面と違うとき (モードが違うか、ゲストがポートに直接書いている)、何を戻すことになるかをログに残す */
static FARTEXT void __far text_note(u8 gmode)
{
    if ((gmode & 0x0F) == MENU_CRT_MODE && !vid_text.crtc_seen && !vid_text.csrform_seen && !vid_text.pitch_seen &&
        !vid_text.pram_seen && !(vid_text.m68_seen & 0x0D))
        return;
    log_line("VBM98: VM menu: guest CRT mode %02X", gmode);
    text_note_bytes("CRTC", vid_text.crtc, 6, vid_text.crtc_seen);
    text_note_bytes("CSRFORM", vid_text.csrform, 3, vid_text.csrform_seen);
    text_note_bytes("PITCH", &vid_text.pitch, 1, vid_text.pitch_seen);
    text_note_bytes("PRAM", vid_text.pram, 16, vid_text.pram_seen);
    if (vid_text.m68_seen & 0x0D)
        log_line("; mode flip-flop %02X (written %02X)", vid_mode68, vid_text.m68_seen);
    log_line(". The menu uses mode %02X; the guest's is put back when it closes\n", MENU_CRT_MODE);
}

/* ポートへの書き込みだけで済むぶん。例外で止まったときの表示 (stop_report) は BIOS を呼ばないので、これだけを使う */
static FARTEXT void __far gdisp_pause(void)
{
    gdc_cmd(0xA0, 0x0C);
    if (vid_mode68 & 0x20) {
        pio_out8(0x68, 0x0A);
        log_line("VBM98: the guest had the code access mode (port 68h) on; turned off while the menu is shown\n");
    }
}

FARTEXT void __far vm_screen_pause(void)
{
    text_note(guest_crt_mode());
    text_mode(MENU_CRT_MODE);
    gdisp_pause();
}

FARTEXT void __far vm_screen_resume(void)
{
    u8 i;

    int18(0x0A, (u8)(guest_crt_mode() & 0x0F), 0);
    int18(0x12, 0, 0);
    for (i = 0; i < 6; i++)
        if (vid_text.crtc_seen & (1U << i))
            pio_out8((u16)(0x70 + i * 2), vid_text.crtc[i]);
    /* 68h の項目のうち BIOS のモード設定が書き直すもの: 0 (属性の種類)、2 (40 桁)、3、5 (KAC) */
    for (i = 0; i < 6; i++)
        if ((0x2D & vid_text.m68_seen) & (1U << i))
            pio_out8(0x68, (u8)(i * 2 + ((vid_mode68 >> i) & 1)));
    if (vid_text.pitch_seen) {
        gdc_cmd(0x60, 0x47);
        gdc_par(0x60, vid_text.pitch);
    }
    /* PRAM は、書かれたバイトの並びごとに、その先頭の番号をコマンドに入れて書く */
    for (i = 0; i < 16; i++) {
        if (!(vid_text.pram_seen & (1U << i)))
            continue;
        if (i == 0 || !(vid_text.pram_seen & (1U << (i - 1))))
            gdc_cmd(0x60, (u8)(0x70 + i));
        gdc_par(0x60, vid_text.pram[i]);
    }
    if (vid_text.csrform_seen) {
        gdc_cmd(0x60, 0x4B);
        for (i = 0; i < 3 && (vid_text.csrform_seen & (1U << i)); i++)
            gdc_par(0x60, vid_text.csrform[i]);
    }
    if (vid_gdisp)
        gdc_cmd(0xA0, 0x0D);
    if (!vid_tdisp)
        gdc_cmd(0x60, 0x0C);
    /*
     * ゲストが、写しを取っているコマンドのパラメータを書いている途中だった。こちらが挟んだコマンドで列が切れて
     * いるので、同じコマンドと、そこまでに受け取ったパラメータを最後に書き直す。ゲストの続きがその後ろにつながる
     */
    if (vid_text.par_n) {
        const u8 *p = vid_text.par_cmd == 0x4B ? vid_text.csrform :
                      vid_text.par_cmd == 0x47 ? &vid_text.pitch : vid_text.pram + (vid_text.par_cmd & 0x0F);

        gdc_cmd(0x60, vid_text.par_cmd);
        for (i = 0; i < vid_text.par_i; i++)
            gdc_par(0x60, p[i]);
    }
    /*
     * ゲストの許可した VSYNC 割り込みがまだ届いていなければ、許可し直す (vbm.h の vid_vsync)。要求がもう上がっていれば、
     * ゲストへ戻ったときに届くので書かない (書くと 2 回になる)。許可していないゲストには、何もしない
     */
    if (vid_vsync) {
        _disable();
        if (!(pic_read(0x00, 0x0A) & 0x04))
            pio_out8(0x64, 0);
        _enable();
    }
}

/*
 * グラフィックのプレーンが、どれも同じ内容に読めるか (16 色モードでなければ B・R・G の 3 つ)。ゲストがグラフィック
 * チャージャーを有効にしている間は、モードによっては、どのプレーンの番地を読んでも同じ値 (色との比較の結果など) が
 * 返るので、こうなる (design.md §12)。そのまま撮ると 2 色の模様になる。白黒 2 色の絵や、何も描かれていない画面でも
 * こうなる
 */
static FARTEXT int __far planes_same(void)
{
    return _fmemcmp(MK_FP(0xA800, 0), MK_FP(0xB000, 0), 0x7D00) == 0 &&
           _fmemcmp(MK_FP(0xA800, 0), MK_FP(0xB800, 0), 0x7D00) == 0 &&
           (!vid_color16 || _fmemcmp(MK_FP(0xA800, 0), MK_FP(0xE000, 0), 0x7D00) == 0);
}

/* shot_take の how: そのまま撮る / プレーンが同じに読めたら撮らずに SHOT_HELD を返す / 同じに読めたらログに残して撮る */
enum { SHOT_PLAIN, SHOT_OR_HOLD, SHOT_AND_NOTE };
#define SHOT_HELD 2

static FARTEXT int __far shot_take(char *gname, u8 how)
{
    struct shot_info si;
    u8 disp, acc, gmode;
    int rc, same;

    /*
     * グラフィックが 400 ラインか (design.md §17)。ゲストが GDC に CSRFORM を書いていれば、その L/R が 0 のとき。
     * BIOS を通さずに GDC を設定するソフトは、BIOS ワークエリアを変えない。ただし標準解像度のディスプレイの設定
     * (PRXCRT の bit 6 が 0) では、BIOS は 200 ラインでも L/R を 0 にするので、400 ラインとは見なさない。
     * CSRFORM を見ていなければ (BIOS がポートを通さないエミュレータなど)、BIOS ワークエリアの PRXDUPD の bit 2
     */
    g_read(WA_PRXCRT & ~1UL, mon_data_seg(), (u16)(unsigned)word_buf, 2);
    si.base = shot_base;
    if (vid_glr != VID_GLR_NONE)
        si.lines400 = vid_glr == 0 && (word_buf[WA_PRXCRT & 1] & 0x40) != 0;
    else
        si.lines400 = (word_buf[WA_PRXDUPD & 1] & 0x04) != 0;
    si.pal = vid_pal;
    si.color16 = vid_color16;
    si.anapal = vid_anapal;
    /*
     * テキストの 1 行のライン数と、文字の上に空くライン数 (design.md §17)。ゲストがテキスト GDC に CSRFORM を書いて
     * いれば、その L/R + 1。書いていなければ (起動時のままか、BIOS がポートを通さないエミュレータ)、ゲストの
     * ワークエリアのモードの bit 0 (20 行) から。文字は 16 ラインなので、それより短い行 (200 ラインの画面など) は
     * 16 ラインとして描く。文字の上の空きは CRTC の PL (16 以上は負の数で、そのぶん上が空く) から。書かれて
     * いなければ、文字が行の中央に来る数 (BIOS が 20 行で設定する PL = 1Eh と同じ 2 ライン)
     */
    gmode = guest_crt_mode();
    si.text_pitch = (u8)((vid_text.csrform_seen & 1) ? (vid_text.csrform[0] & 0x1F) + 1 : (gmode & 0x01) ? 20 : 16);
    if (vid_text.crtc_seen & 1)
        si.text_top = (u8)((vid_text.crtc[0] & 0x10) ? 32 - (vid_text.crtc[0] & 0x1F) : 0);
    else
        si.text_top = (u8)(si.text_pitch >= 16 ? (si.text_pitch - 16) >> 1 : 0);
    /*
     * 16 ラインより短い行は 200 ラインの画面 (15kHz) の行と見て、PNG (400 ライン) では縦 2 倍にする (推測: 200 ラインの
     * 画面のテキスト GDC の設定は、実機の報告 1 件 (PC-9801RA2 の 15kHz のモード) の絵からの見立てで、ログは無い)
     */
    if (si.text_pitch < 16) {
        si.text_pitch = (u8)(si.text_pitch * 2);
        si.text_top = (u8)(si.text_top * 2);
    }
    if (si.text_pitch < 16)
        si.text_pitch = 16;
    si.text_small = (u8)!(vid_mode68 & 0x08);
    /*
     * 撮るのは表示しているページ。VRAM の窓に見えているのは描画ページなので、違っていれば撮る間だけ合わせる
     * (2 つのページを切り替えながら描くソフトでは、描きかけや作業用のページが窓に出ている)。
     * 表示ページはポート A4h、描画ページは A6h で、どちらも bit 0 がページ、読み出せる (design.md §12。未検証)。
     * 読んだ値が 0 か 1 でなければ、読み出せない機種と見て触らない
     */
    disp = pio_in8(0xA4);
    acc = pio_in8(0xA6);
    if ((disp & 0xFE) || (acc & 0xFE))
        disp = acc;
    if (disp != acc)
        pio_out8(0xA6, disp);
    same = how != SHOT_PLAIN && planes_same();
    if (same && how == SHOT_OR_HOLD) {
        rc = SHOT_HELD;
    } else {
        if (same)
            log_line("VBM98: screenshot: all bit planes read the same. If the picture is wrong, "
                     "the guest had its graphic charger on\n");
        rc = shot_save(&si, gname);
        /*
         * テキスト側の属性の内訳。実機の報告で、画面は普通に見えているのにテキストの絵が反転だらけになったことが
         * あり (design.md §17)、属性の読み出しがどうなっていたかを知る材料にする
         */
        if (!rc) {
            u8 k;

            log_line("VBM98: screenshot: text: %u rows of %u lines, glyphs %u lines down (guest CRT mode %02X)\n",
                     (unsigned)(400 / si.text_pitch), si.text_pitch, si.text_top, gmode);
            log_line("VBM98: screenshot: text attributes: %u of %u cells reversed, %u hidden, cell 0 attr %02X\n",
                     shot_rev_cells, (unsigned)(80 * (400 / si.text_pitch)), shot_hidden_cells, shot_attr0);
            /* ANK のパターンを控えから描いたか、その場で読んだか (design.md §12)。実機でまだ崩れるときの切り分けの材料 */
            log_line("VBM98: screenshot: text: ANK patterns: %u codes from the %s font, %u read now in vsync "
                     "(%u line retries, %u lines past the limit)\n", shot_ank_codes, si.text_small ? "6x8" : "7x13",
                     shot_ank_read, shot_ank_retries, shot_ank_missed);
            /* 色の写し (ポート 6Ah・A8h〜AEh への書き込みから)。絵の色が合わないときの切り分けの材料 */
            log_line("VBM98: screenshot: %s mode, mode flip-flop %02X, palette (GRB):", vid_color16 ? "16-color" : "8-color", vid_mode68);
            for (k = 0; k < 16; k++)
                log_line(" %X%X%X", vid_anapal[k * 3], vid_anapal[k * 3 + 1], vid_anapal[k * 3 + 2]);
            log_line(vid_color16 ? "\n" : "; digital %02X %02X %02X %02X\n", vid_pal[0], vid_pal[1], vid_pal[2], vid_pal[3]);
        }
    }
    if (disp != acc)
        pio_out8(0xA6, acc);
    return rc;
}

/* メニューから。ゲストは止まったままなので、見送って待つことはできない */
FARTEXT int __far vm_shot(char *gname)
{
    return shot_take(gname, SHOT_AND_NOTE);
}

/*
 * ホットキーから。プレーンが同じに読めたら撮るのを見送り、ゲストがチャージャーを止めるのを待つ (vbm.h の shot_wait)。
 * 見送ったあとでここへ来るのは、チャージャーが止まったとき、待ちきったとき、ホットキーがもう一度押されたとき
 */
static FARTEXT void __far shot_hotkey(void)
{
    int rc;

    if (shot_held) {
        shot_held = 0;
        shot_wait = 0;
        mon_trap_port(0x7C, 0);
        rc = shot_take(0, (u8)(shot_clean ? SHOT_PLAIN : SHOT_AND_NOTE));
    } else {
        rc = shot_take(0, SHOT_OR_HOLD);
        if (rc == SHOT_HELD) {
            shot_held = 1;
            shot_clean = 0;
            shot_wait = SHOT_WAIT;
            shot_max = SHOT_MAX;
            mon_trap_port(0x7C, 1);
            log_line("VBM98: screenshot put off: all bit planes read the same (graphic charger on, or a blank screen)\n");
            return;
        }
    }
    if (rc)
        say("VBM98: screenshot failed\n");
}

/* 8259 の IRR (ocw3 = 0Ah) / ISR (0Bh) を読む。読み出し選択は初期値の IRR に戻しておく */
static u8 pic_read(u8 cmd_port, u8 ocw3)
{
    u8 v;

    pio_out8(cmd_port, ocw3);
    v = pio_in8(cmd_port);
    pio_out8(cmd_port, 0x0A);
    return v;
}

/*
 * 割り込みコントローラに残っている、処理中の割り込みを片付ける。残っていると、それ以下の優先順位の割り込みがホストに
 * 届かない (スレーブ側の割り込みの処理中なら、スレーブ側の全部。ディスクの割り込みもそこにある)。ゲストがハンドラの
 * 続きを実行するなら、呼ばずに EOI を待つ (hot_wait): 先に片付けると、ハンドラの途中で同じ割り込みがもう一度入る。
 * EOI (20h) は、処理中のもののうち優先順位のいちばん高い 1 つを片付ける。片付けたものを、上位バイトがマスタ、
 * 下位バイトがスレーブの ISR の形で返す
 */
static FARTEXT u16 __far pic_clear(void)
{
    u8 m, s, i;

    _disable();
    m = pic_read(0x00, 0x0B);
    s = pic_read(0x08, 0x0B);
    for (i = 0; i < 8 && pic_read(0x08, 0x0B); i++)
        pio_out8(0x08, 0x20);
    for (i = 0; i < 8 && pic_read(0x00, 0x0B); i++)
        pio_out8(0x00, 0x20);
    _enable();
    return (u16)(((u16)m << 8) | s);
}

/* ゲストを離れて DOS に戻るとき */
static FARTEXT void __far pic_settle(void)
{
    u16 was = pic_clear();

    if (was)
        say("VBM98: interrupts were in service when the guest was left (master %02X, slave %02X); cleared, now %02X %02X\n",
            was >> 8, was & 0xFF, pic_read(0x00, 0x0B), pic_read(0x08, 0x0B));
}

/*
 * メニューなどを開く前と、リセットの前。どちらも、ホストの BIOS が割り込みを待つことがある (画面の設定は VSYNC 割り込み、
 * ディスクはスレーブ側の割り込み)。ホットキーは、ゲストの割り込みの処理が終わるのを待ってから戻ってくる (vbm.h の
 * hot_wait) ので、ここで処理中のものが残っているのは、割り込み禁止の HLT、リセット、待っても終わらないのでホットキーが
 * もう一度押されたとき。最後の場合だけは、閉じたあとでゲストが続きを実行する (同じ割り込みが重なって入ることがある)
 */
static FARTEXT void __far isr_settle(const char *what)
{
    u16 was = pic_clear();

    if (was)
        log_line("VBM98: %s with interrupts still in service (master %02X, slave %02X); cleared\n", what, was >> 8, was & 0xFF);
    else if (hot_isr && !hot_wait)
        log_line("VBM98: %s after waiting for the interrupt handlers of the guest (in service: master %02X, slave %02X)\n",
                 what, hot_isr >> 8, hot_isr & 0xFF);
    hot_wait = 0;
    hot_isr = 0;
}

/*
 * メニューのキー待ち (ui.c の ui_getkey) の間の、キーボードの割り込みまわりの様子をログに残す (design.md §19)。
 * キーを待ったまま固まった、という報告のログから、どこで止まっているかを見分ける: 割り込みが閉じている、処理中の
 * まま残っている、受信したまま読まれていない、ベクタの先が違う、BIOS は受け取っているのに待ちが終わらない。
 * 残すのは、待ち始め (polls = 0)、前に残した行から様子が変わったとき、何も変わらないまま回数が 4 倍になるごと
 * (行が増えていれば、止まっているのは CPU ではない)。1 回の待ちで KBD_WATCH_MAX 行まで。ログを取っていなければ
 * ポートにも触らない。
 * ワークエリアは 0524h から 23 バイトをそのまま出す: キーバッファの読み書きの位置と個数 (0524h・0526h・0528h)、
 * キー状態の表 (052Ah から 16 バイト)。出典は design.md §12。末尾の 053Ah はシフトキーの状態 (未検証: 記憶による)
 */
#define KBD_WATCH_MAX 16
#define KBD_WATCH_WA  0x0524
#define KBD_WATCH_LEN 23

struct kbd_seen {
    u8 pic[6];      /* マスタの IMR・IRR・ISR、スレーブの IMR・IRR・ISR */
    u8 stat;        /* キーボードの 8251 の状態 (ポート 43h。bit 1 が受信あり、bit 3〜5 がエラー) */
    u8 vec[4];      /* INT 09h のベクタ */
    u8 wa[KBD_WATCH_LEN];
};

static const char kbd_hex[] = "0123456789ABCDEF";
static u8 kbd_watch_lines;      /* いまの待ちで残した行数 */
static u8 kbd_probe_stage;      /* いまの待ちで -kbdprobe が済ませた段 */

/* ring 0 側の記録 (vbm.h の kbd_wr_last など。n 個めまで書かれた輪) を、古い順の 16 進にする。out は KBD_WR_KEEP * 3 + 1 バイト以上 */
static FARTEXT void __far kbd_ring_text(const u8 *ring, u16 n, char *out)
{
    u8 have = (u8)(n < KBD_WR_KEEP ? n : KBD_WR_KEEP), i, v;

    for (i = 0; i < have; i++) {
        v = ring[(n - have + i) & (KBD_WR_KEEP - 1)];
        *out++ = ' ';
        *out++ = kbd_hex[v >> 4];
        *out++ = kbd_hex[v & 15];
    }
    *out = 0;
}

/*
 * キー待ちに入る前にゲストの側で起きたことを、前に出した行から変わっていれば残す: ゲストがキーボードの 8251 に
 * 書いた値 (コマンドのポート 43h で受信を止めたり、キーボードに送信を待たせたりできる)、ring 0 がキーボードから
 * 受け取った直近のスキャンコード、ホットキーを離すのを待つ処理 (vbm_r0.c の kbd_wait_release) の終わり方
 * (その時点でもうキーボードが黙っていたかが分かる)
 */
static FARTEXT void __far kbd_guest_note(void)
{
    static u16 seen_n[3] = { 0xFFFF, 0xFFFF, 0xFFFF }, seen_ack = 0xFFFF;
    static char text[3][KBD_WR_KEEP * 3 + 1];

    if (seen_n[0] == kbd_wr_n[0] && seen_n[1] == kbd_wr_n[1] && seen_n[2] == kbd_rx_n && seen_ack == kbd_ack_n)
        return;
    seen_ack = kbd_ack_n;
    seen_n[0] = kbd_wr_n[0];
    seen_n[1] = kbd_wr_n[1];
    seen_n[2] = kbd_rx_n;
    kbd_ring_text(kbd_wr_last[0], kbd_wr_n[0], text[0]);
    kbd_ring_text(kbd_wr_last[1], kbd_wr_n[1], text[1]);
    kbd_ring_text(kbd_rx_last, kbd_rx_n, text[2]);
    log_line("VBM98: key wait: guest writes to port 43h: %u, last:%s; to port 41h: %u, last:%s. Scancodes received: %u, last:%s\n",
             kbd_wr_n[0], text[0], kbd_wr_n[1], text[1], kbd_rx_n, text[2]);
    log_line("VBM98: key wait: hotkey release wait: %u bytes read in %u frames, still down %X (1 CTRL or SHIFT, 2 GRPH, 4 the key), "
             "8251 %02X after it. Command rewritten by the monitor: %u times (%02X%s). "
             "Keys taken in the host world: %u passed, %u dropped\n",
             kbd_rel_bytes, kbd_rel_frames, kbd_rel_left, kbd_rel_stat, kbd_ack_n, kbd_cmd,
             kbd_cmd_mode ? ", 8251 waits for a mode byte" : "", tap_fed, tap_dropped);
}


/* ホスト世界で数 ms 置く (グラフィック GDC の状態のポートを読んで時間をつぶす。1 回 0.5〜3µs と見た。未計測) */
static FARTEXT void __far kbd_settle(void)
{
    u16 i;

    for (i = 0; i < 4000; i++)
        pio_in8(0xA0);
}

/* キーボードへの RDY# をいったん「待て」に固定し、数 ms 置いて、平常時の値へ戻す (vbm.h の KBD_CMD_*) */
static FARTEXT void __far kbd_rdy_pulse(void)
{
    pio_out8(0x43, KBD_CMD_HOLD);
    kbd_settle();
    pio_out8(0x43, KBD_CMD_READY);
}

/*
 * 開発用 (-kbdprobe): キーが来ないまま待ちが続いたら、キーボードを 3 段で立て直してみる。どの段のあとでキーが
 * 届くようになったかで、止まっていた所が分かる (design.md §19)。コマンドのビットの意味は資料から (design.md §12)。
 *   1 段目: RDY# を「待て」に固定して戻す。キーボードが「待て → 送ってよい」の変化を待って止まっているなら動き出す
 *   2 段目: RTY# を落として戻す (再送の要求)
 *   3 段目: BIOS にキーボードインタフェースを初期化させる (INT 18h AH=03h。キーボードのリセットを含む)。実機で、
 *           このあとはキーが届いている
 * 段の時機は、キーの有無を聞いた回数で決める (PC-9821Ap2 の EMM386 の下で 1 秒に約 1.7 万回と見て、5 秒あまりごと)
 */
#define KBD_PROBE_AT     0x18000UL
#define KBD_PROBE_STAGES 3

static FARTEXT void __far kbd_probe(u32 polls)
{
    if (!dev_kbdprobe || kbd_probe_stage >= KBD_PROBE_STAGES || polls < KBD_PROBE_AT * (kbd_probe_stage + 1UL))
        return;
    if (kbd_probe_stage == 0) {
        kbd_rdy_pulse();
        log_line("VBM98: key wait: -kbdprobe 1: wrote 36h, then 16h to port 43h (RDY# held, then released) after %lu polls\n",
                 (unsigned long)polls);
    } else if (kbd_probe_stage == 1) {
        pio_out8(0x43, KBD_CMD_RETRY);
        kbd_settle();
        pio_out8(0x43, KBD_CMD_READY);
        log_line("VBM98: key wait: -kbdprobe 2: wrote 14h, then 16h to port 43h (RTY# pulled low, then released) after %lu polls\n",
                 (unsigned long)polls);
    } else {
        int18(0x03, 0, 0);
        log_line("VBM98: key wait: -kbdprobe 3: called INT 18h AH=03h after %lu polls\n", (unsigned long)polls);
    }
    kbd_probe_stage++;
}

/*
 * ホスト世界でキーを待つ前に、キーボードの 8251 のコマンドをホストの BIOS が置く値にする。そのとき RDY# をいったん
 * 「待て」に固定してから戻す (kbd_rdy_pulse)。モニタが読み捨てた符号の「待て」をキーボードが見落として止まって
 * いても、はっきりした「待て → 送ってよい」を 1 回見せれば動き出す、という見込みの備え (未検証。止まらないように
 * する本筋は vbm_r0.c の kbd_wait_release の受け方)。ゲストがコマンドを別の値にしていた場合も、ここでホストの値になる。
 * 8251 がモード指定を待っている間は書かない (vbm.h の kbd_cmd_mode)
 */
FARTEXT void __far vm_kbd_host(void)
{
    if (!kbd_cmd_mode)
        kbd_rdy_pulse();
}

FARTEXT void __far vm_kbd_guest(void)
{
    if (!kbd_cmd_mode && kbd_cmd != KBD_CMD_READY)
        pio_out8(0x43, kbd_cmd);
}

FARTEXT void __far vm_kbd_got(u32 polls, u16 key)
{
    if (kbd_watch_lines > 1 || kbd_probe_stage)
        log_line("VBM98: key wait: key %04X arrived after %lu polls\n", key, (unsigned long)polls);
}

FARTEXT void __far vm_kbd_watch(u32 polls)
{
    static struct kbd_seen last;
    static char wa_hex[KBD_WATCH_LEN * 3 + 1];
    static u32 next;
    struct kbd_seen now, cmp;
    u8 i;

    if (!polls)
        kbd_probe_stage = 0;
    kbd_probe(polls);
    if (!log_is_open())
        return;
    if (!polls) {
        kbd_watch_lines = 0;
        next = 0x4000;
        kbd_guest_note();
    } else if (kbd_watch_lines >= KBD_WATCH_MAX) {
        return;
    }
    /* 読み出し選択 (OCW3) を書いてから読むまでの間に、同じことをするホストのハンドラを挟まない */
    _disable();
    now.pic[0] = pio_in8(PIC_M_IMR);
    now.pic[1] = pic_read(0x00, 0x0A);
    now.pic[2] = pic_read(0x00, 0x0B);
    now.pic[3] = pio_in8(PIC_S_IMR);
    now.pic[4] = pic_read(0x08, 0x0A);
    now.pic[5] = pic_read(0x08, 0x0B);
    now.stat = pio_in8(0x43);
    _fmemcpy(now.vec, MK_FP(0, 0x09 * 4), 4);
    _fmemcpy(now.wa, MK_FP(0, KBD_WATCH_WA), KBD_WATCH_LEN);
    _enable();
    /*
     * 変わったかどうかは、閉じてある割り込みの要求を除いて比べる。ゲストが動かしたままのタイマや VSYNC の要求は、
     * ホスト世界では閉じたまま立ったり消えたりし続けるので、そのまま比べると行数を使い切る
     */
    cmp = now;
    cmp.pic[1] &= (u8)~cmp.pic[0];
    cmp.pic[4] &= (u8)~cmp.pic[3];
    if (polls && polls < next && memcmp(&cmp, &last, sizeof cmp) == 0)
        return;
    while (polls >= next)
        next <<= 2;
    last = cmp;
    kbd_watch_lines++;
    for (i = 0; i < KBD_WATCH_LEN; i++) {
        wa_hex[i * 3] = ' ';
        wa_hex[i * 3 + 1] = kbd_hex[now.wa[i] >> 4];
        wa_hex[i * 3 + 2] = kbd_hex[now.wa[i] & 15];
    }
    log_line("VBM98: key wait, %lu polls: PIC %02X %02X %02X / %02X %02X %02X (IMR IRR ISR, master / slave), 8251 %02X, "
             "INT 09h %02X%02X:%02X%02X, work %04Xh:%s\n", (unsigned long)polls,
             now.pic[0], now.pic[1], now.pic[2], now.pic[3], now.pic[4], now.pic[5], now.stat,
             now.vec[3], now.vec[2], now.vec[1], now.vec[0], KBD_WATCH_WA, wa_hex);
}

/* 開発用: 止めたときのゲストの様子 */
static const char *const ev_kinds[] = { "irq", "int", "wake", "stub", "fault" };

/*
 * -log の心拍 (design.md §19): ゲストの位置と割り込みの回数、前回の心拍からのイベント (evlog。あふれたら最新の
 * EVLOG_SIZE 件) をログだけに書く。ゲストの画面には出さない。ハングしたとき、最後の心拍までの様子が残る
 */
static u16 log_ev_seen;

static FARTEXT void __far log_heartbeat(const struct mon_guest *g)
{
    u16 n, i;

    log_line("VBM98: tick: CS:IP=%04X:%04X SS:SP=%04X:%04X AX=%04X FL=%04X IMR=%02X %02X irq 08=%u 09=%u 0A=%u 14=%u\n",
             g->cs, g->ip, g->ss, (u16)g->esp, (u16)g->eax, (u16)g->eflags, guest_imr_m, guest_imr_s,
             irq_hits[0], irq_hits[1], irq_hits[2], irq_hits[12]);
    n = (u16)(evlog_n - log_ev_seen);
    if (n > EVLOG_SIZE)
        n = EVLOG_SIZE;
    for (i = 0; i < n; i++) {
        const struct evlog *e = &evlog[(evlog_n - n + i) % EVLOG_SIZE];

        log_line("%s%02X %s %04X:%04X ax=%04X", (i % 4) ? " | " : "\n  ", e->vec, ev_kinds[e->kind], e->cs, e->ip, e->ax);
    }
    if (n)
        log_line("\n");
    log_ev_seen = evlog_n;
}

static FARTEXT void __far dump_guest(const struct mon_guest *g, int fault)
{
    const char *const *kinds = ev_kinds;
    u8 code[FAULT_BYTES];
    char rx_text[KBD_WR_KEEP * 3 + 1];
    u32 at = lin(g->cs, g->ip);
    u16 i, n;
    u8 before = 1;

    say("VBM98: guest CS:IP=%04X:%04X SS:SP=%04X:%04X DS=%04X ES=%04X FL=%04X IMR=%02X %02X\n",
           g->cs, g->ip, g->ss, (u16)g->esp, g->ds, g->es, (u16)g->eflags, guest_imr_m, guest_imr_s);
    say("VBM98: AX=%04X BX=%04X CX=%04X DX=%04X SI=%04X DI=%04X BP=%04X\n",
           (u16)g->eax, (u16)g->ebx, (u16)g->ecx, (u16)g->edx, (u16)g->esi, (u16)g->edi, (u16)g->ebp);
    if (fault) {
        memcpy(code, fault_code, FAULT_BYTES);
    } else if (at >= FAULT_BEFORE && at + 16 <= GUEST_KB * 1024UL) {
        g_read(at - FAULT_BEFORE, mon_data_seg(), (u16)(unsigned)code, FAULT_BYTES);
    } else {
        /* ゲストの RAM の外 (ROM など)。ホストから見える内容で代える (ゲストにだけ別のものを見せているページでは違う) */
        _fmemcpy(code + FAULT_BEFORE, MK_FP(g->cs, g->ip), 16);
        before = 0;
    }
    if (before) {
        say("VBM98: code before CS:IP:");
        for (i = 0; i < FAULT_BEFORE; i++)
            say(" %02X", code[i]);
        say("\n");
    }
    say("VBM98: code at CS:IP:");
    for (i = 0; i < 16; i++)
        say(" %02X", code[FAULT_BEFORE + i]);
    say("\nVBM98: guest IVT 08-0F:");
    for (i = 0x08; i <= 0x0F; i++) {
        g_read((u32)i * 4, mon_data_seg(), (u16)(unsigned)code, 4);
        say(" %02X%02X:%02X%02X", code[3], code[2], code[1], code[0]);
    }
    say("\nVBM98: guest IVT 10-17:");
    for (i = 0x10; i <= 0x17; i++) {
        g_read((u32)i * 4, mon_data_seg(), (u16)(unsigned)code, 4);
        say(" %02X%02X:%02X%02X", code[3], code[2], code[1], code[0]);
    }
    for (n = 0; n < npeek; n++) {
        g_read(peek_lin[n], mon_data_seg(), (u16)(unsigned)code, 16);
        say("\nVBM98: guest %05lX:", (unsigned long)peek_lin[n]);
        for (i = 0; i < 16; i++)
            say(" %02X", code[i]);
    }
    say("\nVBM98: hardware interrupts seen (08-17):");
    for (i = 0; i < 16; i++)
        if (irq_hits[i])
            say(" %02X=%u", i + 8, irq_hits[i]);
    say("\nVBM98: keys taken in the host world: %u passed to the guest, %u dropped (queue full), %u hotkeys ignored",
        tap_fed, tap_dropped, tap_hot);
    kbd_ring_text(kbd_rx_last, kbd_rx_n, rx_text);
    say("\nVBM98: keyboard: %u scancodes received, command rewritten by the monitor %u times, last received:%s",
        kbd_rx_n, kbd_ack_n, rx_text);
    say("\nVBM98: V30 instructions emulated: %u", v30_emul_n);
    if (v30_emul_n)
        say(" (first at %04X:%04X: %02X %02X %02X %02X)", (unsigned)(v30_emul_first >> 16), (unsigned)(u16)v30_emul_first,
            v30_emul_op[0], v30_emul_op[1], v30_emul_op[2], v30_emul_op[3]);
    if (mon_cr4_set)
        say("; RDTSC in ROM: %u; CR4 %08lX before entering, %08lX while the guest runs", rdtsc_rom_n,
            (unsigned long)mon_cr4_host, (unsigned long)mon_cr4_run);
    say("; exceptions reflected to the guest: INT 0 x%u, INT 6 x%u", fault_refl_n[0], fault_refl_n[1]);
    for (i = 0; i < 2; i++)
        if (fault_refl_n[i])
            say(" (INT %u first at %04X:%04X)", i * 6, (unsigned)(fault_refl_first[i] >> 16), (unsigned)(u16)fault_refl_first[i]);
    say("\nVBM98: PIC master IRR=%02X ISR=%02X, slave IRR=%02X ISR=%02X; GDC status 60=%02X A0=%02X",
           pic_read(0x00, 0x0A), pic_read(0x00, 0x0B), pic_read(0x08, 0x0A), pic_read(0x08, 0x0B),
           pio_in8(0x60), pio_in8(0xA0));
    say("\nVBM98: guest IMR at each return to host (m s @seq), %u returns:", imrlog_n);
    n = imrlog_n < IMRLOG_SIZE ? imrlog_n : IMRLOG_SIZE;
    for (i = 0; i < n; i++)
        say(" %02X%02X@%u", imrlog[i].m, imrlog[i].s, imrlog[i].seq);
    say("\nVBM98: last events (vec kind cs:ip), oldest first:");
    n = evlog_n < EVLOG_SIZE ? evlog_n : EVLOG_SIZE;
    for (i = 0; i < n; i++) {
        const struct evlog *e = &evlog[(evlog_n - n + i) % EVLOG_SIZE];

        say("%s %02X %s %04X:%04X ax=%04X", (i % 3) ? " |" : "\n ", e->vec, kinds[e->kind], e->cs, e->ip, e->ax);
    }
    if (ntrace_ports) {
        say("\nVBM98: trapped I/O: %u total, last %u (oldest first):", iolog_n,
               iolog_n < IOLOG_SIZE ? iolog_n : IOLOG_SIZE);
        n = iolog_n < IOLOG_SIZE ? iolog_n : IOLOG_SIZE;
        for (i = 0; i < n; i++) {
            const struct iolog *e = &iolog[(iolog_n - n + i) % IOLOG_SIZE];

            say("%s %s %02X=%0*X @%u/%u", (i % 5) ? " |" : "\n ", e->dir == 0 ? "in " : e->dir == 1 ? "out" : "rb ",
                   e->port, e->size * 2, e->val, e->tick, e->seq);
        }
    }
    say("\n");
}

/* 世界の切替で入れ替えるハードウェアの状態。いまは割り込みマスクだけ */
/* -tick の時計: 8253 のカウンタ 0 を約 10ms (2.4576MHz / 6000h) の矩形波にする */
static void tick_arm(void)
{
    pio_out8(0x77, 0x36);
    pio_out8(0x71, 0x00);
    pio_out8(0x71, 0x60);
}

static void guest_hw(void)
{
    kbd_tap_set(0);
    /*
     * ホスト世界にいる間に、ホストの BIOS / DOS がカウンタ 0 を別のモードに設定し直すことがある (インターバル
     * タイマ)。そのままだと時計が止まるので、戻るたびに設定し直す (design.md §12)
     */
    if (dev_tick)
        tick_arm();
    pio_out8(PIC_M_IMR, dev_tick ? (u8)(guest_imr_m & 0xFE) : guest_imr_m);
    pio_out8(PIC_S_IMR, guest_imr_s);
}

/* ホストがキーボードを使わない戻り方か。その間に押されたキーは控えておき、ゲストへ渡す (feed_keys) */
static int taps(u16 rc)
{
    return rc == X_INT1B || rc == X_KBD_DONE || rc == X_KBD_FEED || rc == X_LOGTICK;
}

/* rc はゲストから戻った理由 */
static void host_hw(u16 rc)
{
    guest_imr_m = pio_in8(PIC_M_IMR);
    guest_imr_s = pio_in8(PIC_S_IMR);
    if (dev_tick)
        guest_imr_m = (u8)((guest_imr_m & 0xFE) | guest_imr0);
    pio_out8(PIC_M_IMR, host_imr_m);
    pio_out8(PIC_S_IMR, host_imr_s);
    if (taps(rc))
        kbd_tap_set(1);
    if (imrlog_n < IMRLOG_SIZE) {
        imrlog[imrlog_n].m = guest_imr_m;
        imrlog[imrlog_n].s = guest_imr_s;
        imrlog[imrlog_n].seq = evlog_n;
    }
    imrlog_n++;
}

/* 止まって終わる戻り値か (ゲストの例外、開発用の停止、モニタ内の例外) */
static int stops(u16 rc)
{
    switch (rc) {
    case X_INT1B: case MON_HALT: case X_RESET: case X_HOTKEY_RESET: case X_HOTKEY_STOP: case X_HOTKEY_MENU:
    case X_HOTKEY_FDD0: case X_HOTKEY_FDD1: case X_HOTKEY_SHOT: case X_LOGTICK: case X_KBD_DONE: case X_KBD_FEED:
        return 0;
    }
    return 1;
}

/*
 * 止まったときの内容を画面に出す。DOS も BIOS も通さず、テキスト VRAM に直接書く (say_sink)。呼ぶのはゲストから
 * 戻った直後、割り込みを許す前: 実機 (PC-9801BX) で、DOS を通した表示が例外の 1 行目の途中で止まり、何の例外かも
 * 読めなかった。止まる原因が DOS のコンソール出力にあっても、ホスト側で受ける割り込みにあっても、ここは通る。
 * ゲストの例外では、理由・レジスタ・命令バイトの行まではメモリの転送も使わない。そのあとの行はゲストのメモリを XMS ドライバ経由で読むので、
 * ドライバが割り込みを許すことはありうる (未確認)。
 * 画面は 1 行目から使い、0 行目は stop_wait の案内に空けておく。ログへは溜めておいて stop_wait で書く
 */
/*
 * 開発用 (-dump): ゲストの 640KB と、グラフィック VRAM のページ 0・1 を B R G E の順に 32KB ずつ書き出す。
 * 止まった場面のコード (実行時に展開されたもの) とデータ、プレーンの中身を外で調べるため。表示系を戻す前に呼ぶ
 */
static FARTEXT void __far dump_memory(const char *path)
{
    static const u16 plane_seg[4] = { 0xA800, 0xB000, 0xB800, 0xE000 };
    int h;
    unsigned put;
    u32 lin;
    u8 page, pl;

    if (_dos_creat(path, 0, &h) != 0) {
        say("VBM98: -dump: cannot create %s\n", path);
        return;
    }
    for (lin = 0; lin < 0xA0000UL; lin += 0x8000UL) {
        g_read(lin, xfer_seg(), 0, 0x8000);
        _dos_write(h, MK_FP(xfer_seg(), 0), 0x8000, &put);
    }
    pio_out8(0x7C, 0x00);   /* チャージャーが有効だとプレーンの中身が読めない */
    for (page = 0; page < 2; page++) {
        pio_out8(0xA6, page);
        for (pl = 0; pl < 4; pl++)
            _dos_write(h, MK_FP(plane_seg[pl], 0), 0x8000, &put);
    }
    pio_out8(0xA6, 0);
    _dos_close(h);
    say("VBM98: -dump: %s (RAM 640KB, then VRAM page 0 and 1 as B R G E, 32KB each)\n", path);
}

static FARTEXT void __far stop_report(u16 rc, const struct mon_guest *g)
{
    struct mon_panic pn;

    log_hold(xfer_seg(), 0x8000);
    keep_on();
    gdc_cmd(0x60, 0x0D);
    gdisp_pause();
    screen_clear();
    vm_prog('F');
    ui_tty_begin(1);
    say_sink(ui_tty_put);
    if (rc == X_FAULT) {
        say("VBM98: guest raised an unexpected exception %02X (error %04X) at %04X:%04X\n",
            fault_vec, fault_err, g->cs, g->ip);
        dump_guest(g, 1);
    } else if (rc == X_STOP) {
        say("VBM98: stopped after %lu hardware interrupts\n", (unsigned long)stop_after_irqs);
        dump_guest(g, 0);
    } else {
        mon_panic_get(&pn);
        say("VBM98: exception %02X inside the monitor at %04X:%08lX (code %04X)\n",
            pn.vec, pn.cs, (unsigned long)pn.eip, rc);
    }
    say_sink(0);
}

static void put_nowhere(const char *s, unsigned len)
{
    (void)s;
    (void)len;
}

/*
 * ゲストが割り込み禁止のまま止まったときの様子 (レジスタ、止まった所の前後の命令、スタック、直前の割り込み) を
 * ログに残す。ソフトが自分で終了したのか、おかしくなって止まったのかは、止まった番地だけでは見分けられない。
 * 画面はこのあとメニューが使うので出さない
 */
static FARTEXT void __far halt_note(const struct mon_guest *g)
{
    u32 sp = lin(g->ss, (u16)g->esp);
    u16 w[8];
    u8 i;

    if (!log_is_open())
        return;
    log_hold(xfer_seg(), 0x8000);
    say_sink(put_nowhere);
    dump_guest(g, 0);
    if (sp + sizeof w <= GUEST_KB * 1024UL) {
        g_read(sp, mon_data_seg(), (u16)(unsigned)w, sizeof w);
        say("VBM98: stack at SS:SP:");
        for (i = 0; i < 8; i++)
            say(" %04X", w[i]);
        say("\n");
    }
    say_sink(0);
    log_release();
}

/*
 * stop_report のあと、割り込みを許してから呼ぶ。処理中の割り込みを片付けてから (残っていると、ディスクやキーボードの
 * 割り込みが来ない)、ログをファイルへ書き (ここで固まっても画面には内容が残っている)、キーを待つ。待たずに進むと、
 * ホストの画面を戻すときに内容が消える。標準出力がファイルに向いているとき (画面を見ていない) と、開発用の停止では
 * 待たない
 */
static FARTEXT void __far stop_wait(u16 rc)
{
    say_sink(put_nowhere);
    pic_settle();
    say_sink(0);
    log_release();
    if (rc == X_STOP || !say_on_screen())
        return;
    ui_puts(0, 0, UI_YELLOW, "VBM98: stopped. Press any key to return to DOS.");
    vm_prog('W');
    if (menu_debug) {
        /* 開発用: 画面に直接書いたものを試験が読めるよう、ログに写す (画面には出さない) */
        say_sink(put_nowhere);
        ui_debug_dump(0, 80);
        ui_debug_dump(1, 72);
        say_sink(0);
    }
    vm_kbd_host();
    ui_flush_keys();
    ui_getkey();
}

/*
 * 起動の前半: 引数、ログ、ホストの検査、ドライブ、ゲストの器、トラップするポート、割り込みマスク、スイッチ。
 * 0 で続行。0 以外は、そのまま終了コードにする
 */
/*
 * ANK のフォントを起動時に控える (shot.c、design.md §12)。ホストの文字フォント (68h の FONT SEL) は読み出せず、BIOS
 * ワークエリアにも無いので、CRT の種類 (053Ch の bit 7。0 が 15kHz の標準ディスプレイ) から決める: 15kHz なら 6x8、
 * それ以外は 7x13 (推測。資料の 68h の項は 6x8 を「CRT 解像度 200 ライン時」、7x13 を「400 ライン時」とし、参考実装の
 * リセット処理も同じ値にしている)。ゲストの初期値もこれにする (vid_mode68 の bit 3。1 が 7x13)
 */
static FARTEXT void __far ank_fonts(void)
{
    u8 crt = wa_peek(WA_CRT_MODE), small = (u8)!(crt & 0x80);

    vid_mode68 = (u8)(small ? (vid_mode68 & ~0x08) : (vid_mode68 | 0x08));
    shot_font_init(small, (u8)((crt & 0x08) != 0), dev_ankslow);
    if (shot_font_how == SHOT_FONT_FILLED)
        say("VBM98: ANK fonts: read with the display off (%u codes matched the reads in vsync%s)\n",
            shot_probe_n, shot_probe_vsync ? "" : "; no vsync seen");
    else if (shot_font_how == SHOT_FONT_DIFFER)
        say("VBM98: ANK fonts: reads with the display off differed in %u of %u codes (%u line retries in vsync); "
            "read in vsync when a screenshot needs them\n", shot_probe_differ, shot_probe_n, shot_probe_retries);
    else if (shot_font_how == SHOT_FONT_NOFONT)
        say("VBM98: ANK fonts: the reads in vsync did not look like a font; read in vsync when a screenshot needs them\n");
    else
        say("VBM98: ANK fonts: -ankslow; read in vsync when a screenshot needs them\n");
}

static FARTEXT NOINLINE int __far vm_setup(int argc, char **argv, struct opts *o)
{
    u32 tables;
    int i;

    if (parse_args(argc, argv, o))
        return 2;
    if (o->log) {
        if (log_open(o->log)) {
            say("VBM98: cannot open the log file: %s\n", o->log);
            return 2;
        }
        if (o->log_sec) {
            dev_tick = 1;
            dev_log_every = (u32)o->log_sec * 100;
        }
    }
    say("VBM98 " VBM98_VERSION "\n");
    if (o->log)
        say("VBM98: log: %s (heartbeat %u s)\n", o->log, o->log_sec);
    say("VBM98: hotkeys: %s+GRPH+HELP (menu), +STOP (exit), +COPY (screenshot), +DEL (reset)\n", HOTKEY_MOD_NAME);
    if (check_v86())
        return 1;
    if (!v86) {
        /*
         * リアルモードから動かすときの、ホストの CPU の状態。ゲストから戻るたびにこの状態へ戻す (monasm.S)。
         * 常駐物がセグメントの限界を広げたままにしているか、FS・GS を使っているかが、実機の報告で分かるように出す
         */
        u16 st[3];

        mon_rm_state(st);
        say("VBM98: real mode; segment limits above 64KB:%s%s%s%s%s, FS=%04X GS=%04X, rmfix %02X\n",
            (st[0] & 1) ? " DS" : "", (st[0] & 2) ? " ES" : "", (st[0] & 4) ? " FS" : "", (st[0] & 8) ? " GS" : "",
            st[0] ? "" : " none", st[1], st[2], mon_rmfix);
    }
    v30_on = (u8)o->v30;
    cpu_setup(o->v30);
    if (o->have_dipsw) {
        u8 hsw[3];

        host_dipsw(hsw);
        for (i = 0; i < 3; i++)
            dip_sw[i] = optval_merge(o->dipsw[i], hsw[i], o->dipsw_hm[i]);
        dip_on = 1;
    } else {
        /*
         * 省略時はホストの値のまま、SW2-8 だけ OFF にする。ゲストは PC-9801VM 相当で、VM のグラフィック GDC は
         * 2.5MHz だけ。5MHz の設定のホストでは、2.5MHz を前提にしたソフトの表示が崩れる (design.md §15)。
         * ホストの設定どおりに見せたいときは -dipsw ****** と書く
         */
        dip_gdc25 = 1;
    }
    if (o->iotrap && iotrap_setup(o->iotrap))
        return 2;
    force_hook_seg = o->hookseg;
    sbrom_path = o->sbrom;
    sbrom_lin = o->sbrom_lin;
    trace = o->trace;
    menu_debug = o->trace;

    fdb_init(&fb, DRIVES);
    for (i = 0; i < DRIVES; i++)
        if (o->fdd[i] && vm_mount(i, o->fdd[i], o->fdd_idx[i], 0))
            return 1;
    if (xfer_alloc()) {
        say("VBM98: cannot allocate the transfer buffer\n");
        return 1;
    }
    tables = alloc_pages(MONMEM_TABLE_PAGES);
    if (!tables)
        return 1;
    /* setup_guest が BIOS ワークエリアを写すので、その前に表示系を電源投入時の状態にしておく */
    video_save();
    video_guest();
    if (setup_guest(tables)) {
        video_host();
        return 1;
    }
    /* ゲストのメモリを取った残りで、イメージの写しを取る。これより後に入れるイメージは vm_mount が取る */
    xms_ready = 1;
    for (i = 0; i < DRIVES; i++)
        if (fb.img[i])
            hold_image(i, say);
    ank_fonts();
    for (i = 0; i < ntrace_ports; i++)
        mon_trap_port(trace_ports[i], 1);
    /* キーボードはホットキーを見るためにモニタが先に読むので、ゲストにはトラップ経由で見せる (vbm_r0.c) */
    mon_trap_port(0x41, 1);
    mon_trap_port(0x43, 1);
    /* パレットと 16 色モードの写し (スクリーンショットの色) のため。書き込みは実機へも通る (vbm_r0.c) */
    mon_trap_port(0xA8, 1);
    mon_trap_port(0xAA, 1);
    mon_trap_port(0xAC, 1);
    mon_trap_port(0xAE, 1);
    mon_trap_port(0x6A, 1);
    /* GDC のコマンド (テキスト 62h、グラフィック A2h)。表示の ON/OFF を追い、メニューのあとに戻すのに使う (vbm_r0.c、§9) */
    mon_trap_port(0x62, 1);
    mon_trap_port(0xA2, 1);
    /* モードフリップフロップ (68h)。KAC モードを追い、メニューの間だけ OFF にする (vbm.h の vid_mode68) */
    mon_trap_port(0x68, 1);
    /* VSYNC 割り込みの許可 (64h)。メニューのあとに許可し直すのに使う (vbm.h の vid_vsync) */
    mon_trap_port(0x64, 1);
    /* CRTC (PL、BL、CL、SSL、SUR、SDR)。テキストの行の作りの写しを持ち、メニューのあとに戻す (vbm.h の vid_text) */
    for (i = 0x70; i <= 0x7A; i += 2)
        mon_trap_port((u16)i, 1);
    /* DIP スイッチの読み出しポート。-dipsw があればゲストの値に差し替える (vbm_r0.c)。なければ素通し */
    if (dip_on) {
        mon_trap_port(0x31, 1);
        mon_trap_port(0x33, 1);
        mon_trap_port(0x42, 1);
    }
    if (dip_gdc25)
        mon_trap_port(0x31, 1);
    /* DMA コントローラ。ゲストのアクセスは仮想のコントローラで受け、実物には届けない (vbm_r0.c、design.md §20) */
    for (i = 0x01; i <= 0x29; i += 2)
        if (i <= 0x1F || i >= 0x21)
            mon_trap_port((u16)i, 1);
    for (i = 0x0E05; i <= 0x0E0B; i += 2)
        mon_trap_port((u16)i, 1);
    dma_reset();
    /* FDC。媒体の入れ替えの割り込みを渡している間だけ VBM98 が答え、ほかは素通し (vbm.h の fdc_ask) */
    for (i = 0; i <= 4; i += 2) {
        mon_trap_port((u16)(0x90 + i), 1);
        mon_trap_port((u16)(0xC8 + i), 1);
    }
    /* -iotrap の読み替え元。読み替え先は vbm_r0.c が決める */
    for (i = 0; i < iotrap_n; i++)
        mon_trap_port(iotrap_guest[i], 1);
    if (iotrap_n)
        say("VBM98: -iotrap: %u port(s) remapped\n", iotrap_n);

    /* ゲストの割り込みマスクの初期値は、電源投入後の BIOS が残す値に近いホストの現在値 */
    host_imr_m = pio_in8(PIC_M_IMR);
    host_imr_s = pio_in8(PIC_S_IMR);
    kbd_tap_init();
    guest_imr_m = o->have_imr ? o->imr[0] : (u8)(host_imr_m | held_imr_m);
    guest_imr_s = o->have_imr ? o->imr[1] : (u8)(host_imr_s | held_imr_s);
    init_imr_m = guest_imr_m;
    init_imr_s = guest_imr_s;
    say("VBM98: booting from drive 0 (host IMR %02X %02X, guest IMR %02X %02X; IRR %02X %02X ISR %02X %02X)\n",
           host_imr_m, host_imr_s, guest_imr_m, guest_imr_s,
           pic_read(0x00, 0x0A), pic_read(0x08, 0x0A), pic_read(0x00, 0x0B), pic_read(0x08, 0x0B));
    print_memsw("host", MK_FP(TVRAM_SEG, MEMSW_OFF - 2));
    /* 31h は SW2 そのもの。33h の bit 3 と 42h の bit 4・3・1 だけが SW1-1、SW1-3、SW1-8、SW3-8 (vbm_r0.c) */
    say("VBM98: host dipsw ports 31h 33h 42h: %02X %02X %02X\n", pio_in8(0x31), pio_in8(0x33), pio_in8(0x42));
    if (dip_on)
        say("VBM98: guest dipsw SW1-3: %02X %02X %02X\n", dip_sw[0], dip_sw[1], dip_sw[2]);
    else
        say("VBM98: guest dipsw: the host's, with SW2-8 OFF (GDC 2.5MHz). -dipsw ****** shows the host's as they are\n");
    if (dev_tick) {
        /* 8253 のカウンタ 0 を約 10ms (2.4576MHz / 6000h) の矩形波にし、IRQ0 をモニタの時計にする */
        mon_trap_port(PIC_M_IMR, 1);
        guest_imr0 = (u8)(guest_imr_m & 1);
        tick_arm();
    }
    if (o->have_memsw) {
        u8 host[8];

        read_memsw(MK_FP(TVRAM_SEG, MEMSW_OFF - 2), host);
        for (i = 0; i < 8; i++)
            eff_memsw[i] = optval_merge(o->memsw[i], host[i], o->memsw_hm[i]);
        have_memsw = 1;
        memsw_guest(eff_memsw);
        print_memsw("guest", MK_FP((u16)(mswpage >> 4), 0xFE0));
    }
    return 0;
}

/* 起動の後半: ホストの画面を控えて消し、IPL を読む。起動できなければ *running を 0 に (IPL が読めないときは *code も 1 に) する */
static FARTEXT NOINLINE void __far vm_boot(const struct opts *o, struct mon_guest *g, int *running, int *code)
{
    screen_save();
    screen_clear();
    gvram_clear();
    /* 起動できずに戻るときの理由 (イメージを選ばなかった、IPL が読めない) */
    keep_on();
    /* -fdd0 がなければここで選ばせる (spec.md)。取り消したら起動せずに戻る */
    if (!fb.img[0] && !menu_pick_boot()) {
        say("VBM98: no disk was selected\n");
        *running = 0;
    }
    if (*running) {
        set_shot_base(o->ss ? o->ss : vm_drive_name(0));
        if (load_ipl(g)) {
            *running = 0;
            *code = 1;
        }
    }
    if (*running)
        say_keep(0, 0, 0);
}

/* 終了: 割り込みコントローラと表示をホストの状態へ戻し、確保したものを返す */
static FARTEXT NOINLINE void __far vm_finish(const struct opts *o)
{
    int i;

    pic_settle();
    if (o->dump)
        dump_memory(o->dump);
    video_host();
    screen_host();
    say_again();
    xms_a20(0);
    xms_unlock(xms_handle);
    xms_free(xms_handle);
    for (i = 0; i < DRIVES; i++) {
        /* 写しを持っていたかと、写しを読み込み終えてからファイルを読んだ回数 (持っていなければ、入れてからの回数) */
        if (fb.img[i])
            (trace ? say : log_line)("VBM98: drive %d: image %s, %lu file reads\n", i,
                                     caches[i].have ? "in memory" : "not in memory", (unsigned long)caches[i].file_reads);
        vm_eject(i);
    }
    print_hits();
    say("VBM98: back to DOS\n");
    log_release();
    xfer_free();
    log_close();
}

int main(int argc, char **argv)
{
    struct opts o;
    struct mon_guest g;
    u16 rc;
    int mrc, running = 1, code;

    code = vm_setup(argc, argv, &o);
    if (code)
        return code;
    vm_boot(&o, &g, &running, &code);
    while (running) {
        /*
         * ゲストの割り込みマスクが効いている間にホストのベクタ表で割り込みを受けてはいけない。
         * 受けるとホストの既定ハンドラがゲスト宛ての割り込み (VSYNC など) を食ってしまう
         * (確認済み: NP21/W でイース2 の VSYNC が INT 1Bh の処理をまたいだときに途絶えた)。
         * mon_enter はこの CLI の状態を保存し、戻るときに復元するので、host_hw まで禁止が続く
         */
        feed_keys(&g);
        _disable();
        kbd_hot = 0;
        prog_enters++;
        vm_prog('G');
        guest_hw();
        rc = mon_run(&g);
        dev_feed_ok = 1;
        prog_rc = rc;
        vm_prog('H');
        host_hw(rc);
        if (stops(rc))
            stop_report(rc, &g);
        _enable();
        vm_prog('h');
        if (vdma_opened)
            dma_note();
        switch (rc) {
        case X_INT1B:
            service_int1b(&g);
            break;
        case MON_HALT:
            /* アプリが自分で止まった (spec.md): メニューで終了かリセットを選ばせる。戻ってもまた同じ HLT で止まる */
            /* 画面はこのあとメニューが使うので、-trace がなければログにだけ残す */
            if (trace)
                say("VBM98: guest halted with interrupts disabled at %04X:%04X\n", g.cs, g.ip);
            else
                log_line("VBM98: guest halted with interrupts disabled at %04X:%04X\n", g.cs, g.ip);
            halt_note(&g);
            isr_settle("the VM menu was opened");
            mrc = menu_main();
            note_menu("guest halted", mrc);
            if (mrc == MENU_EXIT)
                running = 0;
            else if (mrc == MENU_RESET)
                reset_vm(&g, "menu", &running, &code);
            break;
        case X_RESET:
            reset_vm(&g, "guest", &running, &code);
            break;
        case X_HOTKEY_RESET:
            reset_vm(&g, "hotkey", &running, &code);
            break;
        case X_STOP:
            stop_wait(rc);
            running = 0;
            break;
        case X_HOTKEY_STOP:
            isr_settle("the exit confirmation was opened");
            if (menu_confirm_exit()) {
                keep_on();
                say("VBM98: exit by the hotkey (%s+GRPH+STOP)\n", HOTKEY_MOD_NAME);
                running = 0;
            } else {
                log_line("VBM98: %s+GRPH+STOP: cancelled\n", HOTKEY_MOD_NAME);
                resume_due = 1;
            }
            break;
        case X_HOTKEY_MENU:
            isr_settle("the VM menu was opened");
            mrc = menu_main();
            note_menu("hotkey", mrc);
            if (mrc == MENU_EXIT)
                running = 0;
            else if (mrc == MENU_RESET)
                reset_vm(&g, "menu", &running, &code);
            else
                resume_due = 1;
            break;
        case X_HOTKEY_FDD0:
            isr_settle("the disk selection was opened");
            menu_disk(0);
            resume_due = 1;
            break;
        case X_HOTKEY_FDD1:
            isr_settle("the disk selection was opened");
            menu_disk(1);
            resume_due = 1;
            break;
        case X_HOTKEY_SHOT:
            /* 実物のホットキーなら、離した符号はモニタが読み捨てている。ゲストには押した符号しか届いていない */
            if (kbd_hot) {
                isr_settle("a screenshot was taken");
                resume_due = 1;
            }
            shot_hotkey();
            break;
        case X_LOGTICK:
            vm_prog('L');
            log_heartbeat(&g);
            vm_prog('l');
            break;
        case X_KBD_DONE:
            kbd_done(&g);
            break;
        case X_KBD_FEED:
            /* 控えたキーを渡せる所に来た。渡すのは、ゲストへ入る前の feed_keys */
            break;
        default:
            /* ゲストの例外 (X_FAULT) と、モニタ内の例外。内容は stop_report が出してある */
            stop_wait(rc);
            running = 0;
            code = 1;
            break;
        }
    }

    vm_finish(&o);
    return code;
}
