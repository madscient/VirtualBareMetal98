#ifndef VBM_H
#define VBM_H

#include "mon.h"

/*
 * 横取り印の置き場。4KB のページを HLT で埋めてゲストに見せる。番地は起動時に決める (hook_seg。design.md §5):
 * C0000h〜DFFFFh でホストに何も載っていないページを探し、なければ BASIC ROM 領域の末尾 (F7000h) を使う。
 * BASIC ROM を使うゲスト (ディスク版の N88-BASIC など) では、F7000h に置くと ROM のその 4KB が見えなくなる
 *   +000h          INT 1Bh のベクタの先
 *   +100h + vec*4  ホストの RAM を指していたベクタ vec の先 (vec < 20h)
 *   +200h          ホストが注入したキー割り込みの戻り先 (design.md §9)
 *   +204h          控えたキーを渡す機会を作るために差し替えた、ゲストの割り込みハンドラの戻り先 (design.md §7)
 *   +300h          IRET 1 バイト。20h 以上のベクタのうち、ホストの RAM を指していたものの飛び先 (design.md §6)
 */
extern u16 hook_seg;                    /* ページのセグメント (ring 0 側が持つ。vbm98.c が起動時に決める) */
#define HOOK_PAGE_SEG  hook_seg
#define HOOK_PAGE_LIN  ((u32)hook_seg << 4)     /* ring 0 の C からは使わない (32 ビットのシフト) */
#define HOOK_SEG_FALLBACK 0xF700
#define HOOK_VEC_OFF   0x100
#define HOOK_VEC_MAX   0x20
#define HOOK_KBD_OFF   0x200
#define HOOK_FEED_OFF  0x204
#define HOOK_IRET_OFF  0x300

/* 横取り印の識別子 */
#define HOOK_INT1B 1
#define HOOK_RESET 2
#define HOOK_VEC   3
#define HOOK_KBD   4
#define HOOK_FEED  5

/* mon_run の戻り値 (組み込み側が決めるもの) */
#define X_INT1B  1   /* INT 1Bh の処理をホストに頼む。戻り先はもうゲストのスタックから戻してある */
#define X_RESET  2
#define X_FAULT  3
#define X_STOP   4   /* 開発用: 指定した数のハードウェア割り込みを数えたので止めた */
/* ホットキー (spec.md)。CTRL+GRPH と同時に押されたキーで、ゲストには渡さない */
#define X_HOTKEY_STOP  5   /* STOP: 終了 */
#define X_HOTKEY_MENU  6   /* HELP: VM メニュー */
#define X_HOTKEY_FDD0  7   /* テンキー 0: ドライブ 0 のイメージ交換 */
#define X_HOTKEY_FDD1  8   /* テンキー 1: ドライブ 1 のイメージ交換 */
#define X_HOTKEY_SHOT  9   /* COPY: スクリーンショット */
#define X_KBD_DONE     10  /* ホストが注入したキー割り込みのハンドラが戻った (HOOK_KBD)。ホストが次を注入するか再開する */
#define X_HOTKEY_RESET 11  /* DEL: リセット (実機の CTRL+GRPH+DEL と同じ組み合わせ) */
#define X_LOGTICK      12  /* -log の心拍: 一定の刻みごとにホストへ戻り、ゲストの様子をログに書いてすぐ戻る */
#define X_KBD_FEED     13  /* 控えたキーを渡せる所に来た (HOOK_FEED)。戻り先は本来の CS:IP に直してある */

/*
 * ゲストが書いた表示系の写し (ring 0 側が持つ。スクリーンショットの色のため):
 * デジタルパレットのレジスタ (A8h, AAh, ACh, AEh の順)、16 色モード (6Ah の bit 0)、
 * アナログパレット 16 色 × (R, G, B) 各 4 ビット
 */
extern u8 vid_pal[4];
extern u8 vid_color16, vid_anapal[16 * 3];
/*
 * ゲストのグラフィック表示の ON/OFF (ring 0 側が、グラフィック GDC のコマンドポート A2h への書き込みを追って持つ)。
 * メニューのあいだ表示を消して、閉じるときにこの状態へ戻す (design.md §9)。起動時の初期化で 0
 */
extern u8 vid_gdisp;
/* 同じく、テキスト表示の ON/OFF (テキスト GDC のコマンドポート 62h を追う)。メニューが ON にした表示を閉じるときに戻す */
extern u8 vid_tdisp;
/*
 * ゲストがグラフィック GDC に最後に書いた CSRFORM の L/R (1 行のライン数 - 1。0 なら 400 ライン、1 なら 200 ラインを
 * 2 回ずつ表示)。VID_GLR_NONE は、まだ書かれていない。スクリーンショットのライン数に使う (design.md §17)
 */
#define VID_GLR_NONE 0xFF
extern u8 vid_glr;
/*
 * ゲストがポート 68h (モードフリップフロップ) に書いた値の写し。bit n が項目 n (書いた値の bit 3〜1)、値は bit 0。
 * bit 5 (項目 5、0Ah / 0Bh) が KAC (コードアクセス) モード。ON のままだとテキスト画面の 2 バイトの文字 (漢字) が
 * 1 バイトの文字として描かれるので、メニューの間は OFF にして閉じるときに戻す (design.md §9・§12)。起動時の初期化で
 * BIOS が設定する値を vbm98.c が入れ、以後の書き込みを ring 0 が追う
 */
extern u8 vid_mode68;
/*
 * ゲストがテキストの表示系のポートに書いた値の写し (ring 0 側が持つ)。どれも読み出せないレジスタで、メニューが BIOS に
 * 画面を設定させ直すと失われる。閉じるときに、BIOS にゲストのモードを設定させたあと、ここに写しのあるものだけを
 * 上から書き直す (design.md §9)。*_seen の bit n が「n 番目のバイトをゲストが書いた」。起動時とリセットで全部 0
 *   crtc      CRTC のポート 70h + n * 2 (PL、BL、CL、SSL、SUR、SDR の順)
 *   csrform   テキスト GDC の CSRFORM (コマンド 4Bh) のパラメータ 3 つ。1 行のライン数とカーソルの形
 *   pitch     同じく PITCH (47h) のパラメータ
 *   pram      同じく PRAM (70h + 先頭の番号) の 16 バイト。表示領域の開始番地とライン数
 *   m68_seen  モードフリップフロップ (68h) の項目のうち、ゲストが書いたもの (値は vid_mode68)
 * par_* は、パラメータを取るコマンドを 62h で見てから、そのパラメータを 60h で受け取っている途中の状態。
 * par_n が 0 でなければ途中 (ポート 60h をトラップしている。par_was は、その前にトラップしていたか)
 */
struct vid_text {
    u8  crtc[6], csrform[3], pitch, pram[16];
    u8  crtc_seen, csrform_seen, pitch_seen, m68_seen;
    u16 pram_seen;
    u8  par_cmd, par_i, par_n, par_was;
};
extern struct vid_text vid_text;
/*
 * ゲストが VSYNC 割り込みを許可して (ポート 64h への書き込み。1 回の書き込みで 1 回だけ来る)、まだ届いていない。
 * ring 0 側が、書き込みで 1、ゲストへ渡すときに 0 にする。実機の BIOS は画面の設定 (メニューの出し入れで呼ぶ) の中で
 * VSYNC 割り込みを 1 回使ってしまうので、閉じるときにこれを見て許可し直す (design.md §9)。起動時とリセットで 0
 */
extern u8 vid_vsync;
/* 開発用: COPY の代わりにスクリーンショットにするスキャンコード (0 なら無し)。-stopkey と同じ事情 */
extern u8 kbd_shot_alt;
/*
 * ホスト側の大きな控えの置き場 (XMS。ゲスト用メモリの後ろに STASH_KB ぶん確保する。design.md §3)。データセグメントは
 * スタックと同居しているので、まとめて書いてまとめて読み戻すだけの置き場はここに出す。長さは偶数であること。0 で成功。
 * ring 0 からは使えない。stash_write は XMS ドライバの転送で seg:soff (VRAM を含む) から直接写す。stash_read は
 * 転送バッファの先頭 len バイトに受けてから seg:soff へ写すので、その範囲を壊す (スクリーンショットの溜め場と重なる)
 */
#define STASH_KB     32
#define STASH_TVRAM  0x0000UL      /* ホストのテキスト画面 (文字 8KB + 属性 8KB。vbm98.c) */
#define STASH_MENU   0x4000UL      /* メニューのあいだのゲストの画面 (見えている 4000 バイト × 2。ui.c) */
#define STASH_ANK    0x6000UL      /* ANK のフォントの控え 2 組 (7x13、6x8 の順に 256 コード × 16 ライン。shot.c) */
int stash_write(u32 off, u16 seg, u16 soff, u16 len);
int stash_read(u32 off, u16 seg, u16 soff, u16 len);
/*
 * スクリーンショットの持ち越し (design.md §17)。ゲストがグラフィックチャージャーを有効にしている間は、モードによっては
 * VRAM を読んでもプレーンの中身が読めない。ホスト側がそう見て撮るのを見送ったら、shot_wait を SHOT_WAIT、shot_max を
 * SHOT_MAX にして、ポート 7Ch (チャージャーのモード) をトラップする。ring 0 側は次のどれかで X_HOTKEY_SHOT で戻る:
 *   ゲストが 7Ch に、チャージャーを止める値を書いた (shot_clean を 1 にする)
 *   7Ch に書かれないまま、割り込みを shot_wait 回ゲストへ渡した (チャージャーを使っていないゲスト)
 *   見送ってから割り込みを shot_max 回渡した (有効にする値を書き続けて、止めないゲスト)
 * ゲストが 7Ch に有効にする値を書いたら、shot_wait を数え直す
 */
#define SHOT_WAIT 8
#define SHOT_MAX  40
extern u8 shot_wait, shot_max, shot_clean;
/*
 * -dipsw (design.md §15)。dip_on が 0 でなければ、ゲストが DIP スイッチを読むポート (31h・33h・42h) で
 * dip_sw (SW1・SW2・SW3。bit n-1 が SW n、1 = OFF) から作った値を返す。ホストのスイッチは読むだけ
 */
extern u8 dip_on, dip_sw[3];
/*
 * -dipsw を省略したとき (design.md §15)。0 でなければ、ポート 31h の bit 7 (SW2-8) だけを 1 (OFF = GDC 2.5MHz) にして
 * 返す。ほかのビットとポートはホストの値のまま。dip_on と同時には立てない
 */
extern u8 dip_gdc25;
/*
 * 開発用 (-progress): 進み具合を画面の右上 (テキスト VRAM の 0 行目) に直接書く。DOS も BIOS も割り込みも使わないので、
 * 固まったときにも、どこまで進んだかが画面に残る (design.md §19)。prog_on が 0 なら何もしない。
 * 並びは E (ゲストへ入った回数)、X (最後の戻り値)、P (ホスト側のどの処理の中か。vm_prog の引数)、
 * I と K (ゲストの実行中に来たハードウェア割り込みとキーボード割り込みを数える 1 桁。ring 0 が書く)
 */
#define PROG_COL    58
#define PROG_COL_I  74
#define PROG_COL_K  77
extern u8 prog_on;
void vm_prog(char phase);
/* ゲストから戻った理由がホットキー (実物のキー) なら 1。ホスト側が見て 0 に戻す */
extern u8 kbd_hot;
/*
 * ゲストが割り込みの処理の途中 (EOI を出す前) のときにホットキーが来たら、処理が終わるのを待ってから戻る (design.md §9)。
 * hot_wait は待っている X_HOTKEY_* (0 なら待っていない)。ホスト側が 0 にすると、待つのをやめる。
 * hot_isr は待ち始めたときに処理中だった割り込み (上位バイトがマスタ、下位バイトがスレーブの ISR)。待たずに戻った
 * ときは変わらないので、ホスト側が見て 0 に戻す
 */
extern u16 hot_wait, hot_isr;
/* X_FAULT で戻ったときの、例外のベクタ番号とエラーコード (エラーコードのない例外では 0) */
extern u8 fault_vec;
extern u16 fault_err;
/*
 * 例外を起こした場所の前後の命令バイト: CS:IP の FAULT_BEFORE バイト前から FAULT_BYTES バイト。ring 0 でゲストの写像を
 * 通して読んだもの。ホスト側からは、ゲストの RAM (XMS の塊) の外にある ROM の番地を、ゲストから見えるとおりには
 * 読めない (横取り印のページや -sbrom のように、ゲストにだけ別のものを見せているページがある)
 */
#define FAULT_BEFORE 8
#define FAULT_BYTES  24
extern u8 fault_code[FAULT_BYTES];
/*
 * 仮想の DMA コントローラ (design.md §20)。ゲストの 8237 へのアクセスは全部ここで受け、実物には届けない。
 * いまは状態を持つだけで、転送は起こさない。番地と長さは 8237 と同じく 16 ビット、その上をバンクが持つ
 */
struct vdma {
    u16 addr[4], count[4];
    u8  bank[4], xbank[4];      /* バンク (番地の bit 16〜23) と、拡張バンク (bit 24〜) */
    u8  mode[4], bound[4];      /* モードレジスタ、バンクの繰り上がりの設定 */
    u8  mask;                   /* bit n が 1 ならチャネル n は閉じている */
    u8  ff;                     /* 番地と長さを 2 回に分けて読み書きするときの、上位・下位の切替 */
    u8  cmd, stat;
};
extern struct vdma vdma;
/* ゲストがマスクを開けたチャネル (bit n)。ホスト側が記録に残して 0 に戻す */
extern u8 vdma_opened;
/* -v30 (design.md §14): V30 固有の命令を代行し、ゼロ除算の戻り番地を命令の次にする */
extern u8 v30_on;
/* 開発用の報告 (vbm_r0.c の mon_on_fault): 代行した V30 の命令の数・最初の CS:IP とその 4 バイト、反射した INT 0 / INT 6 の数と最初の CS:IP */
extern u16 v30_emul_n;
extern u32 v30_emul_first;
extern u8 v30_emul_op[4];
extern u16 fault_refl_n[2];
extern u32 fault_refl_first[2];
/* 同じ報告: ホストの ROM の中で RDTSC として実行した 0F 31 の数 (CR4 の TSD を立てたとき。vbm_r0.c の mon_on_fault) */
extern u16 rdtsc_rom_n;
/*
 * -iotrap (design.md §15)。ゲストのポート iotrap_guest[i] への I/O を、ホストのポート iotrap_host[i] に
 * 読み替える。表は ring 0 側が持ち、ホスト側が起動時に埋めてそのポートをトラップする
 */
#define IOTRAP_MAX 64
extern u16 iotrap_guest[IOTRAP_MAX], iotrap_host[IOTRAP_MAX];
extern u8 iotrap_n;

/*
 * FDC の割り込み (INT 12h = 640KB インタフェース、13h = 1MB インタフェース。添字は番号 - 12h)。ゲストのベクタはどちらも
 * 横取り印にする (design.md §9)。ホストが媒体の入れ替えとして渡した割り込み (fdc_given が立っている間) は VBM98 が
 * 受けて戻り、実物の FDC の割り込みは fdc_rom の先 (本体の ROM のハンドラ。[0] = オフセット、[1] = セグメント) へ
 * 進める。ホストのベクタが RAM を指していたときは fdc_rom が 0 で、ほかの印と同じく EOI を出して戻る
 */
extern u8 fdc_given;
extern u16 fdc_rom[2][2];
extern u16 fdc_passed;      /* ROM へ進めた回数 */
/*
 * 元のハンドラを呼ばず、自分で FDC に割り込みの理由を尋ねるハンドラがある (design.md §12)。実物の FDC は割り込みを
 * 上げていないので、渡した割り込みの理由は VBM98 が答える: fdc_ask が立っている間、ゲストが使っているほうの
 * インタフェース (fdc_port から) の状態・データ・制御のポートを、実物に通さずに受ける (vbm_r0.c の fdc_in・fdc_out)。
 * 答えるのは SENSE INTERRUPT STATUS (08h) だけで、ほかのコマンドには「無効」(80h) を返す
 */
extern u8 fdc_ask;
extern u16 fdc_port;        /* 状態のポート: 90h (1MB) か C8h (640KB)。+2 がデータ、+4 が制御 */
extern u8 fdc_pend;         /* 理由 (fdc_st0) を、まだ誰も受け取っていない */
extern u8 fdc_st0;
extern u8 fdc_left;         /* 読まれていない結果のバイト数 */
/* 横取り印で受けたベクタの回数 (ring 0 側が数える) */
extern u16 vec_hits[HOOK_VEC_MAX];
/* 開発用: ハードウェア割り込み (ベクタ 08h〜17h) がモニタに届いた回数 */
extern u16 irq_hits[16];
/*
 * ホットキーで GRPH と組み合わせる修飾キーのスキャンコード (-hotkey。spec.md)。既定は CTRL。本体の BIOS やキーボードが
 * CTRL+GRPH+HELP を先に取る機種 (design.md §12 の PC-486NAS) のために SHIFT を選べる。値は memsys.txt の
 * 0000:0408〜040Fh (シフトキーコードテーブルの初期値: CTRL 74h、SHIFT 70h)
 */
#define HOTKEY_MOD_CTRL  0x74
#define HOTKEY_MOD_SHIFT 0x70
extern u8 kbd_mod_sc;
/* 開発用: STOP の代わりに修飾キー+GRPH と組み合わせて終了にするスキャンコード (0 なら無し)。試験環境の都合 */
extern u8 kbd_stop_alt;
/*
 * 開発用 (-tick): ゲストが IRQ0 を閉じていてもハードウェアでは開けておき、モニタが受けて数えるだけにする。
 * ゲストには割り込みマスクの bit 0 を見せかけで返す (guest_imr0)。時間の物差しと -stopafter の刻みになる
 */
extern u8 dev_tick, guest_imr0;
/* 開発用 (-shotat): -tick の刻みがこの数に達したらスクリーンショットを撮る (0 なら無し。2 回まで)。試験で使う */
extern u32 dev_shot_at[2];
/*
 * 開発用 (-menuat): -tick の刻みがこの数に達したら VM メニューを開く (0 なら無し)。試験で使う。ホットキーと同じく、
 * 処理中の割り込みがあれば待つ (hot_wait)
 */
extern u32 dev_menu_at;
/* -log の心拍 (design.md §19): -tick の刻みをこの数ごとに数えて X_LOGTICK で戻る (0 なら無し) */
extern u32 dev_log_every;
/*
 * キーボードの写し (ring 0 側)。モニタが IRQ1 で読んだスキャンコードを、ゲストが 41h を読むときに返す。
 * ホストがキー割り込みを注入するとき (design.md §9) もここに置いてからゲストのハンドラへ入る
 */
extern u8 kbd_pending, kbd_code;
/*
 * ホスト世界で控えたキーのうち、ゲストへ渡せずに残っているものがある (vbm98.c の feed_keys が入れる)。立っていると、
 * ring 0 側が次のハードウェア割り込みをゲストへ渡すとき、ハンドラの戻り先を横取り印 (HOOK_FEED) に差し替える。
 * ハンドラが IRET で戻ってきた所 (割り込まれた側の FLAGS に戻っている) で X_KBD_FEED を返す
 */
extern u8 kbd_feed_wait;
/*
 * キーボードの 8251 まわりの記録 (ring 0 側が持つ。キー待ちのログに出す。design.md §19)。
 *   kbd_wr_last / kbd_wr_n  ゲストが書いた値の直近 KBD_WR_KEEP 個 (回数 % KBD_WR_KEEP の位置が次に書く所) と回数。
 *                           [0] はコマンドのポート 43h、[1] はデータのポート 41h。書き込みは実物へも通る
 *   kbd_rel_*               ホットキーを離すのを待つ処理の終わり方: 読んだバイト数 (255 で止まる)、数えた VSYNC、
 *                           離されないまま残ったキー (bit 0 CTRL、bit 1 GRPH、bit 2 ホットキーのキー)、終わった時点の
 *                           8251 の状態 (ポート 43h)
 */
#define KBD_WR_KEEP 8
extern u8 kbd_wr_last[2][KBD_WR_KEEP];
extern u16 kbd_wr_n[2];
extern u8 kbd_rx_last[KBD_WR_KEEP];
extern u16 kbd_rx_n;
/*
 * キーボードの 8251 のコマンド (ポート 43h。読み出せない) の写し。ゲストが最後に書いたコマンドで、書いていなければ
 * KBD_CMD_READY。kbd_cmd_mode が 0 でない間は、8251 が内部リセットのあとでモード指定を待っている (次に書く値は
 * コマンドとして扱われない)。kbd_ack_n は、モニタが読み捨てたスキャンコードのあとでコマンドを書き直した回数
 */
/*
 * コマンドのビット (design.md §12 の資料): bit 5 が 1 でキーボードへの RDY# を常に「待て」にし、0 で RxRDY に従わせる。
 * bit 4 エラーフラグのクリア、bit 3 が 1 でキーボードのリセット、bit 2 受信許可、bit 1 が 0 でキーボードに再送を要求
 * (RTY#)、bit 0 キーボードへのコマンド送信
 */
#define KBD_CMD_READY 0x16      /* 平常時の値。BIOS が初期化の最後と、キーを受けるたびに書く (実機のログ。design.md §12) */
#define KBD_CMD_HOLD  0x36      /* RDY# を「待て」に固定する */
#define KBD_CMD_RETRY 0x14      /* 再送を要求する */
extern u8 kbd_cmd, kbd_cmd_mode;
extern u16 kbd_ack_n;
extern u8 kbd_rel_bytes, kbd_rel_left, kbd_rel_stat;
extern u16 kbd_rel_frames;
/* スキャンコードを 1 つ見て修飾キーの状態を追う。ホットキーが成立したら X_HOTKEY_*、そうでなければ 0 (vbm_r0.c) */
u16 kbd_note(u8 sc);
/* ホスト世界にいる間に控えるキーの数の上限 (kbdtap.S の TAP_MAX と同じ値) */
#define KBD_TAP_MAX 16

/* ---- ホスト世界の仮想マシン操作 (vbm98.c)。メニュー (menu.c) から呼ぶ ---- */
FARTEXT int __far vm_mount(int unit, const char *path, u16 index, int quiet);   /* 0 で成功。前に入っていたイメージは閉じる。index は D88 の中のディスク (1 から。0 は 1) */
FARTEXT void __far vm_eject(int unit);
/* ゲストが動いている間にドライブの中身を変えたあとで呼ぶ。had は、変える前にイメージが入っていたか */
FARTEXT void __far vm_media_changed(int unit, int had);
FARTEXT const char * __far vm_drive_name(int unit);                   /* 入っているイメージのパス (複数ディスクの D88 なら ",<番号>" 付き)。空なら "" */
/* path の D88 に連なるディスクの名前を names (DIMG_D88_NAME バイト × max) に入れ、枚数を返す。D88 でなければ 1、開けなければ 0 */
FARTEXT u16 __far vm_disk_list(const char *path, char *names, u16 max);
/*
 * ブランクディスク (RAW。全セクタ E5h) を path に作り、ドライブ unit に入れる (spec.md)。kind は VM_BLANK_*。
 * 0 で成功、1 = 同じ名前のファイルがある、2 = 作れない・書けない・入らない (作りかけのファイルは消す)
 */
#define VM_BLANK_2HD 0
#define VM_BLANK_2DD 1
#define VM_BLANK_144 2
FARTEXT int __far vm_blank(int unit, const char *path, u8 kind);
FARTEXT int __far vm_shot(char *gname);                              /* スクリーンショット。gname (13 バイト以上) に G 側のファイル名。0 なら名前はいらない */
FARTEXT void __far vm_screen_pause(void);                            /* メニューを開く: グラフィック表示を消し、テキストを 25 行・80 桁にする (VRAM には触らない) */
FARTEXT void __far vm_screen_resume(void);                           /* メニューを閉じる: 表示系をゲストが設定していた状態へ戻す */
FARTEXT void __far vm_kbd_watch(u32 polls);                          /* キー待ちの間の、キーボードの割り込みまわりの様子をログに残す。polls は待ち始めてから BIOS にキーの有無を聞いた回数 */
FARTEXT void __far vm_kbd_host(void);                                 /* メニューを開く: キーボードの 8251 のコマンドを、ホストの BIOS が置く値にする */
FARTEXT void __far vm_kbd_guest(void);                                /* メニューを閉じる: ゲストが最後に書いたコマンドへ戻す */
FARTEXT void __far vm_kbd_got(u32 polls, u16 key);                   /* 待ちが長引いたあとでキーが届いたことをログに残す (key は ui_getkey の戻り値) */

/* 開発用: モニタに届いたものの記録 (ring 0 側が書き、ホストが止めたときに表示する) */
#define EVLOG_SIZE 32
enum { EV_IRQ, EV_SOFT, EV_HALTWAKE, EV_HOOKVEC, EV_FAULT_EV };
struct evlog {
    u8  vec, kind;
    u16 cs, ip, ax;
};
extern struct evlog evlog[EVLOG_SIZE];
extern u16 evlog_n;            /* 書き込んだ総数。位置は evlog_n % EVLOG_SIZE */
extern u32 stop_after_irqs;    /* 0 以外なら、この数のハードウェア割り込みで X_STOP */

/* 開発用: トラップしたポートの I/O の記録。いまはトレースのためだけにトラップし、実機へ通す */
#define IOLOG_SIZE 96
struct iolog {
    u16 port, val;
    u8  dir, size;             /* dir: 0 = IN, 1 = OUT */
    u16 tick;                  /* そのときまでに届いたハードウェア割り込みの数 (前後関係を見るため) */
    u16 seq;                   /* そのときの evlog_n (イベントとの前後関係を見るため) */
};
extern struct iolog iolog[IOLOG_SIZE];
extern u16 iolog_n;

#endif
