#!/usr/bin/env python3
"""DOS 向けにビルドした試験プログラムを DOS 上で走らせる。

    python tests/run_dos_tests.py [img] [fdb] [fdmem] [media] [mon] [boot] [hook] [msdos] [nfdid] [boot2dd] [d88] [blank] [profile] [shot] [con] [isr] [cpu] [menu] [vsync] [page0] [wrap] [kdefer] [hotmod] [keys] [hotkey] [v86]

    img      ディスクイメージ層。int が 16 ビットの環境でもホスト OS 上と同じ結果になるか
    fdb      INT 1Bh の意味論 (fdbios)。同上
    fdmem    イメージの写しを拡張メモリに持つ経路。上の 2 つを写しを通す版で走らせ、本体で読み書きとディスク交換を見る
    media    VM メニューでの媒体の入れ替えが、FDC の割り込みとしてゲストに届くか
    mon      モニタ核。保護モード・仮想86モード・ページング・V30 の命令の代行
    boot     本体 (VBM98.EXE)。試験用の IPL を起動し、INT 1Bh の読み書き、スイッチ、リセットなどを見る
    hook     ホストの割り込みが横取りされている状態での起動 (ROM の入口の追跡、拡張メモリ量)
    msdos    実物の MS-DOS の上での本体の動作 (NP21/W で、VBM_MSDOS を指定したときだけ)
    nfdid    ID の C がシリンダ番号と違う NFD からの起動と、IPL が読めないときの表示
    boot2dd  2DD のイメージからの起動
    d88      複数ディスク入りの D88 から番号で選んで起動 (コマンドラインと起動前のファイル選択) と、HDB からの起動
    blank    メニューからブランクディスクを作ってドライブに入れる
    profile  プロファイル @<ファイル> からのオプションの読み込みと、コマンド行との前後関係
    shot     スクリーンショット。試験用の IPL が書いた文字と色の帯が、-shotat で撮った PNG に写るか
    con      出力をファイルに向けずに走らせたとき、DOS に戻ったあとの画面に残る表示
    isr      ゲストが割り込みの処理の途中のまま離れたとき、割り込みコントローラを片付けて DOS に戻るか
    cpu      ホストの CPU の世代 (CPUID、TSC) による判定と、ゲストの実行中だけ CR4 の TSD を立てること (DOSBox-X だけ)
    menu     VM メニュー。-menuat で開き -menukeys で操作して、画面の復元とゲストの再開を見る
    vsync    VM メニューを閉じたあとも、ゲストに VSYNC 割り込みが来続けるか (実機の BIOS の待ち方を真似る常駐物の上で)
    page0    ゲストが BIOS のワークエリアに書いたものを BIOS が使うか (ゲストの 0 番ページの置き場)
    wrap     ゲストの番地が 1MB で折り返すか (FFFF:0010 以上が 0000:0000 からに当たる)
    kdefer   ゲストが割り込み禁止のままホスト世界へ行った間のキーが、あとで届くか
    hotmod   -hotkey で選んだ修飾キー (CTRL か SHIFT) だけがホットキーになるか
    keys     ホスト世界にいる間 (INT 1Bh の処理中) に押されたキーがゲストに届くか、VM メニューが実物のキーで閉じるか (DOSBox-X だけ)
    hotkey   実物のキーで押したホットキー (CTRL + GRPH + DEL を NP21/W の窓のメニューから送る。NP21/W だけ)
    v86      EMM386 (VCPI) の下での起動 (NP21/W だけ)

引数を省くと全部を走らせる。事前に tools/build16.sh でビルドしておく。
DOS の実行環境は環境変数で選ぶ (tests/dosenv.py)。DOSBox-X と NP21/W のどちらも PC-98 として走る
(BIOS と DOS の実装が違うので、片方の振る舞いに頼った箇所を見つけるために両方で走らせる)。
"""
import os
import re
import shutil
import sys

import dosenv
import imgtests

BUILT = os.path.join(imgtests.ROOT, 'build', 'dos')


def put_ipl(work, binname, imgname):
    """試験用の IPL を先頭のセクタに置いた 1.25MB のイメージを作る"""
    with open(os.path.join(BUILT, binname), 'rb') as f:
        img = bytearray(77 * 2 * 8 * 1024)
        img[0:1024] = f.read()
    with open(os.path.join(work, imgname), 'wb') as f:
        f.write(img)


def fresh(work, names):
    for name in names:
        if os.path.exists(os.path.join(work, name)):
            os.remove(os.path.join(work, name))


def peek(lines, addr):
    """-peek の行 (16 バイト)。無ければ None"""
    for l in lines:
        if l.startswith('VBM98: guest %05X: ' % addr):
            return [int(x, 16) for x in l.split(': ')[2].split()[:16]]
    return None


def report(checks):
    ok = True
    for name, c in checks:
        print('%s %s' % ('ok  ' if c else 'FAIL', name))
        ok = ok and bool(c)
    return ok


def test_img(work, exe='IMGDUMP.EXE'):
    steps = imgtests.prepare(work)
    finished = dosenv.run_batch(imgtests.batch_lines(steps, exe), 1800)
    if not finished:
        print('バッチが最後まで走っていない')
    return imgtests.evaluate(work, steps) == 0 and finished


# fdbtest が引数に取るイメージ (tools/mkimg.py のケース名) と、DOS 側での 8.3 形式の名前
FDB_IMAGES = (('raw_2hd.hdm', 'FDB1.IMG'), ('raw_640.img', 'FDB2.IMG'), ('nfd0_ro.nfd', 'FDB3.IMG'),
              ('nfd1_prot.nfd', 'FDB4.IMG'), ('vfdd_fill.fdd', 'FDB5.IMG'), ('hdb_2hd.hdb', 'FDB6.IMG'),
              ('d88_mix.d88', 'FDB7.IMG'))


def test_fdb(work, exe='FDBTEST.EXE'):
    """INT 1Bh の意味論 (fdbios) を int が 16 ビットの環境で。ホスト OS 上の tests/fdbios/fdbtest.c と同じ試験"""
    import mkimg
    cases = {c.name: c for c in mkimg.build_cases()}
    for name, dosname in FDB_IMAGES:
        with open(os.path.join(work, dosname), 'wb') as f:
            f.write(cases[name].blob)
    out = os.path.join(work, 'FDB.OUT')
    if os.path.exists(out):
        os.remove(out)
    finished = dosenv.run_batch(['%s %s > FDB.OUT' % (exe, ' '.join(d for _, d in FDB_IMAGES))], 300)
    lines = imgtests.read_lines(work, 'FDB.OUT') or []
    for line in lines:
        if line.startswith('FAIL') or line.startswith('END'):
            print('  ' + line)
    if not finished:
        print('バッチが最後まで走っていない')
    end = lines[-1].split() if lines else []
    ok = finished and len(end) == 3 and end[0] == 'END' and end[1] == '0' and int(end[2]) > 0
    print('INT 1Bh (DOS): %s' % ('通過' if ok else '失敗'))
    return ok


def test_mon(work):
    out = os.path.join(work, 'MON.OUT')
    if os.path.exists(out):
        os.remove(out)
    # NP21/W の CPU コアは 0F 26 (386 の MOV TR) で止まる (ia32_panic) ので、その並びを使う V30 の試験 (CMP4S) を飛ばす。
    # CR4 に TSD を書くとダイアログを出して止まる (dosenv._np21w_command) ので、CR4 の試験も飛ばす
    args = 'notr notsd' if dosenv.name() == 'np21w' else ''
    finished = dosenv.run_batch(['MONPROBE.EXE %s > MON.OUT' % args], 300, core='normal')
    lines = imgtests.read_lines(work, 'MON.OUT') or []
    for line in lines:
        print(line)
    if not finished:
        print('バッチが最後まで走っていない')
    end = lines[-1].split() if lines else []
    ok = finished and len(end) == 3 and end[0] == 'END' and end[1] == '0' and int(end[2]) > 0
    print('モニタ核: %s' % ('通過' if ok else '失敗'))
    return ok


def host_bytes(lines, label):
    """VBM98 が出した 'VBM98: <label>: xx xx ..' の行の 16 進バイト列。なければ None"""
    for line in lines:
        if line.startswith('VBM98: ' + label + ':'):
            return bytes(int(h, 16) for h in line.split(':', 2)[2].split())
    return None


def hook_page(lines):
    """VBM98 が出した 'VBM98: hook page at XXXXX' の行のセグメント。なければ None"""
    for line in lines:
        if line.startswith('VBM98: hook page at '):
            return int(line.split()[4], 16) >> 4
    return None


def word_sum(pattern):
    """試験用の IPL が記録する検査和 (16 ビットの語の和) の期待値。和が 0 になるパターンは、何も届いていない
    メモリ (ゼロ埋め) と区別できないので受け付けない"""
    s = sum(int.from_bytes(pattern[i:i + 2], 'little') for i in range(0, len(pattern), 2)) & 0xFFFF
    if s == 0:
        raise ValueError('検査和が 0 になるパターンは使えない')
    return s


def test_boot2dd(work):
    """2DD (640KB、512 バイト/セクタ) の RAW イメージから起動する。IPL は受け取った DA/UA (70h) と N=2 で INT 1Bh を呼ぶ。
    R=3 のパターンを読み、自分を R=5〜6 に書く。装備情報が 640KB インタフェースのドライブになっていることも見る"""
    with open(os.path.join(BUILT, 'IPL2DD.BIN'), 'rb') as f:
        ipl = f.read()
    if len(ipl) != 1024:
        print('IPL2DD.BIN が 1024 バイトでない')
        return False
    pattern = bytes((i * 11 + 5) & 0xFF for i in range(512))
    img = bytearray(80 * 2 * 8 * 512)
    img[0:1024] = ipl
    img[1024:1536] = pattern
    with open(os.path.join(work, 'D.IMG'), 'wb') as f:
        f.write(img)
    out = os.path.join(work, 'BOOT2.OUT')
    if os.path.exists(out):
        os.remove(out)
    # 同じイメージを、-fdd0 を付けずに起動前のファイル選択から選ぶ。一覧に何が並ぶかを決めるため、別のフォルダで走らせる
    # (一覧は「取り出す」、「..」、イメージの順。「..」が出ない環境でも、下へ 2 回でイメージに止まる)
    pick = os.path.join(work, 'PICK')
    os.makedirs(pick, exist_ok=True)
    for name in os.listdir(pick):
        os.remove(os.path.join(pick, name))
    with open(os.path.join(pick, 'D2.IMG'), 'wb') as f:
        f.write(img)
    shutil.copy2(os.path.join(BUILT, 'VBM98.EXE'), os.path.join(pick, 'VBM98.EXE'))
    # 横取り印のページを従来の場所 (BASIC ROM の末尾) に置く経路もここで通す (空きページが見つからない機械の代わり)
    # -dipsw ****** は「ホストの値どおり」: 省略時に OFF にする SW2-8 (GDC クロック) も、ホストの値のまま見える
    finished = dosenv.run_batch(['VBM98.EXE -fdd0 D.IMG -trace -menukeys 04,15 -hookseg F700 -dipsw ****** > BOOT2.OUT',
                                 'CD PICK', 'VBM98.EXE -menukeys 3D,3D,1C,1C,04,15 -log P.LOG > PICK.OUT', 'CD ..'],
                                240, core='normal')
    lines = imgtests.read_lines(work, 'BOOT2.OUT') or []
    for line in lines:
        print('  ' + line)
    with open(os.path.join(work, 'D.IMG'), 'rb') as f:
        rec = f.read()[2048:3072]
    with open(os.path.join(pick, 'D2.IMG'), 'rb') as f:
        rec2 = f.read()[2048:3072]
    picklog = imgtests.read_lines(pick, 'P.LOG') or []
    for line in imgtests.read_lines(pick, 'PICK.OUT') or []:
        if 'tvram row' not in line:
            print('  PICK: ' + line)
    print('  first boot, work area 055Ch 055Dh 0584h: -fdd0 %s, picked from the menu %s' % (
        rec[0x353:0x356].hex(' '), rec2[0x353:0x356].hex(' ')))
    want_sum = word_sum(pattern)
    h31 = (host_bytes(lines, 'host dipsw ports 31h 33h 42h') or b'\0')[0]
    checks = (
        ('batch finished', finished),
        ('guest halted and VBM98 returned to DOS', any('halted' in l for l in lines) and any('back to DOS' in l for l in lines)),
        ('IPL ran and wrote itself to R=5', rec[0x300:0x308] == b'VBM98IPL'),
        ('IPL received the boot DA/UA 70h (640KB interface) in AL', rec[0x308] == 0x70),
        ('INT 1Bh read with the received DA/UA returned 00h', rec[0x309] == 0),
        ('sector 3 contents arrived in the guest', int.from_bytes(rec[0x30A:0x30C], 'little') == want_sum),
        ('the same sector read into a buffer crossing a 64KB boundary (2FC0:0300): 00h and the same contents',
         rec[0x35B] == 0 and int.from_bytes(rec[0x35C:0x35E], 'little') == want_sum),
        ('the same sector read into VRAM (A800:0000): 00h and the same contents read back from VRAM',
         rec[0x35E] == 0 and int.from_bytes(rec[0x35F:0x361], 'little') == want_sum),
        ('result bytes in the work area: ST0=00, next R=4', rec[0x30C] == 0 and rec[0x311] == 4),
        ('with -hookseg F700 the hook page is at F700h (the fallback place) and INT 1Bh goes through it',
         int.from_bytes(rec[0x330:0x332], 'little') == 0xF700 and rec[0x332:0x336] == b'\xF4\xF4\xF4\xF4'),
        ('-dipsw ******: port 31h is the host value as it is, and work area 054Dh bit 5 follows the host SW2-8',
         h31 != 0 and rec[0x315] == h31 and (rec[0x31C] & 0x20) == (0 if h31 & 0x80 else 0x20)),
        ('at the first boot the work area shows drives on the 640KB interface and the boot device 70h',
         rec[0x353:0x356] == bytes((0x00, 0x30, 0x70))),
        ('picked from the menu before the boot: the IPL ran with DA/UA 70h and INT 1Bh returned 00h',
         rec2[0x300:0x308] == b'VBM98IPL' and rec2[0x308] == 0x70 and rec2[0x309] == 0),
        ('picked from the menu before the boot: the work area is the same as with -fdd0 (640KB interface, 70h)',
         rec2[0x353:0x356] == bytes((0x00, 0x30, 0x70))),
        ('picked from the menu before the boot: the log names the image and its format',
         any('drive 0: D2.IMG (RAW, 80 cylinders)' in l for l in picklog)),
    )
    ok = True
    for name, c in checks:
        print('%s %s' % ('ok  ' if c else 'FAIL', name))
        ok = ok and c
    print('2DD の起動: %s' % ('通過' if ok else '失敗'))
    return ok


def test_d88(work):
    """D88 (複数ディスク入り) と HDB からの起動。
    D88: 3 枚入りのファイルで、-fdd0 の ",<番号>" で選んだディスクから起動すること (番号なしは 1 枚目)、番号が枚数を越えたら
    理由を出して起動しないこと、起動前のファイル選択から選ぶとディスクの選択が出て、選んだディスクから起動すること、
    拡張メモリへの写しが選んだディスクのぶんだけであること。起動した IPL (tests/boot/ipl.S) は自分を R=3 に書き、R=2 の和を残す。
    HDB: トラック 0 の表が単密 128 バイト × 26 のイメージから、512 バイトの IPL (tests/boot/hdbipl.S) が 1FE0:0000 に置かれて
    動き、単密の読み書きと READ ID (単密で ID が返り、倍密で E0h)、倍密のトラックの読み込みが通ること"""
    import mkimg
    with open(os.path.join(BUILT, 'IPL.BIN'), 'rb') as f:
        ipl = f.read()
    with open(os.path.join(BUILT, 'HDBIPL.BIN'), 'rb') as f:
        hipl = f.read()
    if len(hipl) != 512:
        print('HDBIPL.BIN が 512 バイトでない')
        return False
    # ディスクごとに違う中身 (和でどのディスクから起動したかを見分ける)
    pats = [mkimg.pattern('d88boot%d' % i, 1024) for i in range(3)]
    sums = [word_sum(p) for p in pats]
    assert len(set(sums)) == 3
    disks = [(mkimg.uniform('x%d' % i, 4, 2, 8, 3), 'DISK%d' % (i + 1), mkimg.D88_TYPE_2HD, 0, None, False)
             for i in range(3)]
    blob = bytearray(mkimg.write_d88(disks, 1)[0])
    dsize = len(blob) // 3

    def data_at(disk, r):
        return disk * dsize + 0x2B0 + (r - 1) * (16 + 1024) + 16

    for i in range(3):
        blob[data_at(i, 1):data_at(i, 1) + 1024] = ipl
        blob[data_at(i, 2):data_at(i, 2) + 1024] = pats[i]
    orig = bytes(blob)
    for name in ('M1.D88', 'M2.D88', 'M4.D88'):
        with open(os.path.join(work, name), 'wb') as f:
            f.write(orig)
    # 起動前のファイル選択から選ぶ。一覧に何が並ぶかを決めるため、別のフォルダで走らせる (boot2dd と同じ)
    pick = os.path.join(work, 'PICKD')
    os.makedirs(pick, exist_ok=True)
    for name in os.listdir(pick):
        os.remove(os.path.join(pick, name))
    with open(os.path.join(pick, 'M.D88'), 'wb') as f:
        f.write(orig)
    shutil.copy2(os.path.join(BUILT, 'VBM98.EXE'), os.path.join(pick, 'VBM98.EXE'))

    hdb = bytearray(mkimg.write_hdb(mkimg.hdb_disk('hb'))[0])
    hdb[0:512] = hipl
    hp = bytes((i * 3 + 1) & 0xFF for i in range(512))
    hq = bytes((i * 9 + 4) & 0xFF for i in range(256))
    cyl1 = 26 * 128 + 26 * 256
    hdb[512:1024] = hp
    hdb[cyl1:cyl1 + 256] = hq
    with open(os.path.join(work, 'H.HDB'), 'wb') as f:
        f.write(hdb)
    for name in ('D1.OUT', 'D2.OUT', 'D4.OUT', 'H.OUT'):
        if os.path.exists(os.path.join(work, name)):
            os.remove(os.path.join(work, name))
    # 一覧は「取り出す」、「..」、M.D88 の順 (下へ 2 回)。ファイルを決めるとディスクの一覧が出るので、下へ 2 回で 3 枚目。
    # 決めたあとの知らせを 1 回のキーで閉じ、IPL が止まったら開くメニューで終了 (4 → Y)
    finished = dosenv.run_batch(['VBM98.EXE -fdd0 M1.D88 -menukeys 04,15 > D1.OUT',
                                 'VBM98.EXE -fdd0 M2.D88,2 -menukeys 04,15 > D2.OUT',
                                 'VBM98.EXE -fdd0 M4.D88,4 -menukeys 04,15 > D4.OUT',
                                 'VBM98.EXE -fdd0 H.HDB -menukeys 04,15 > H.OUT',
                                 'CD PICKD', 'VBM98.EXE -menukeys 3D,3D,1C,3D,3D,1C,1C,04,15 -log P.LOG > PICK.OUT', 'CD ..'],
                                300, core='normal')
    out = {}
    for name in ('D1.OUT', 'D2.OUT', 'D4.OUT', 'H.OUT'):
        out[name] = imgtests.read_lines(work, name) or []
        for line in out[name]:
            print('  %s: %s' % (name[:2], line))
    picklog = imgtests.read_lines(pick, 'P.LOG') or []
    for line in imgtests.read_lines(pick, 'PICK.OUT') or []:
        print('  PICK: ' + line)

    def booted(path, disk, want):
        with open(path, 'rb') as f:
            d = f.read()
        rec = d[data_at(disk, 3):data_at(disk, 3) + 1024]
        return rec[0x300:0x308] == b'VBM98IPL' and int.from_bytes(rec[0x30A:0x30C], 'little') == want

    def untouched(path, disk):
        with open(path, 'rb') as f:
            d = f.read()
        return d[data_at(disk, 3):data_at(disk, 3) + 1024] == orig[data_at(disk, 3):data_at(disk, 3) + 1024]

    with open(os.path.join(work, 'H.HDB'), 'rb') as f:
        hrec = f.read()[1024 + 0x100:1024 + 0x116]
    d1, d2, d4, h = out['D1.OUT'], out['D2.OUT'], out['D4.OUT'], out['H.OUT']
    kb = (dsize + 1023) >> 10
    checks = (
        ('batch finished', finished),
        ('no number: the first disk is named in the output', any('M1.D88 (D88, disk 1 of 3 "DISK1", 4 cylinders)' in l for l in d1)),
        ('no number: the IPL of the first disk ran and wrote itself into the first disk',
         booted(os.path.join(work, 'M1.D88'), 0, sums[0]) and untouched(os.path.join(work, 'M1.D88'), 1)),
        (',2: the second disk is named in the output', any('M2.D88 (D88, disk 2 of 3 "DISK2", 4 cylinders)' in l for l in d2)),
        (',2: the IPL of the second disk ran and wrote itself into the second disk; the first is untouched',
         booted(os.path.join(work, 'M2.D88'), 1, sums[1]) and untouched(os.path.join(work, 'M2.D88'), 0)),
        (',2: the copy in extended memory is one disk, not the file (%u KB)' % kb,
         any('reading the image into memory (%u KB)' % kb in l for l in d2)),
        (',4: refused with the number of disks in the file, and the guest did not run',
         any('disk 4 was asked for, but the file holds 3' in l for l in d4) and not any('halted' in l for l in d4)),
        ('picked before the boot: the third disk was chosen from the list and is named in the log',
         any('M.D88 (D88, disk 3 of 3 "DISK3", 4 cylinders)' in l for l in picklog)),
        ('picked before the boot: the IPL of the third disk ran', booted(os.path.join(pick, 'M.D88'), 2, sums[2])),
        ('HDB: named in the output as HDB with 77 cylinders', any('H.HDB (HDB, 77 cylinders)' in l for l in h)),
        ('HDB: the 512-byte IPL ran from the FM track and wrote itself to R=9', hrec[0:8] == b'VBM98HDB'),
        ('HDB: booted as 2HD (AL=90h, equipment 03 00, boot device 90h)',
         hrec[8] == 0x90 and hrec[0x12:0x15] == bytes((0x03, 0x00, 0x90))),
        ('HDB: FM read of R=5-8: status 00h and the contents', hrec[9] == 0 and int.from_bytes(hrec[0x0A:0x0C], 'little') == word_sum(hp)),
        ('HDB: MFM read of cylinder 1 (256 bytes): status 00h and the contents',
         hrec[0x0C] == 0 and int.from_bytes(hrec[0x0D:0x0F], 'little') == word_sum(hq)),
        ('HDB: read ID on track 0: FM returns N=0, MFM returns E0h', hrec[0x0F] == 0 and hrec[0x10] == 0 and hrec[0x11] == 0xE0),
        ('HDB: the FM write returned 00h', hrec[0x15] == 0),
        ('HDB: guest halted and VBM98 returned to DOS', any('halted' in l for l in h) and any('back to DOS' in l for l in h)),
    )
    ok = True
    for name, c in checks:
        print('%s %s' % ('ok  ' if c else 'FAIL', name))
        ok = ok and c
    print('D88 と HDB の起動: %s' % ('通過' if ok else '失敗'))
    return ok


def test_blank(work):
    """メニューからブランクディスクを作る。起動試験の IPL を動かし、-menuat で開いたメニューから開発用のキー列で
    「ドライブ 0 の交換 → N → 2DD 640KB → 名前 U1 → RETURN」と操作し、できたファイル (U1.HDM、全バイト E5h) がドライブ 0 に
    入ることを見る。同じ名前でもう一度作ろうとすると、作らずに知らせることも見る"""
    with open(os.path.join(BUILT, 'IPL.BIN'), 'rb') as f:
        img = bytearray(77 * 2 * 8 * 1024)
        img[0:1024] = f.read()
    with open(os.path.join(work, 'BL.IMG'), 'wb') as f:
        f.write(img)
    for name in ('U1.HDM', 'BL1.OUT', 'BL1.LOG', 'BL2.OUT', 'BL2.LOG'):
        if os.path.exists(os.path.join(work, name)):
            os.remove(os.path.join(work, name))
    # 1 (ドライブ 0)、N、下 (2DD 640KB)、RETURN、U、1、RETURN、知らせを閉じる。入ったらメニューに戻るので 4 (終了)、Y。
    # 作れなかったときはファイル選択に戻るので、ESC で抜けてから 4、Y
    keys = '01,2E,3D,1C,16,01,1C,1C'
    finished = dosenv.run_batch(['VBM98.EXE -fdd0 BL.IMG -menuat 30 -menukeys %s,04,15 -log BL1.LOG > BL1.OUT' % keys,
                                 'VBM98.EXE -fdd0 BL.IMG -menuat 30 -menukeys %s,00,04,15 -log BL2.LOG > BL2.OUT' % keys],
                                240, core='normal')
    log1 = imgtests.read_lines(work, 'BL1.LOG') or []
    log2 = imgtests.read_lines(work, 'BL2.LOG') or []
    for name in ('BL1.LOG', 'BL2.LOG'):
        for line in imgtests.read_lines(work, name) or []:
            if 'created' in line or 'U1.HDM' in line:
                print('  %s: %s' % (name[:3], line))
    path = os.path.join(work, 'U1.HDM')
    data = open(path, 'rb').read() if os.path.exists(path) else b''
    checks = (
        ('batch finished', finished),
        ('the file was created with the 2DD 640KB size and filled with E5h', len(data) == 655360 and data == b'\xE5' * 655360),
        ('the log records the creation', any('drive 0: created U1.HDM (640 KB, filled with E5h)' in l for l in log1)),
        ('the new disk went into drive 0 as a RAW 2DD image', any('drive 0: U1.HDM (RAW, 80 cylinders)' in l for l in log1)),
        ('the second run with the same name did not create it',
         any('U1.HDM: already exists; not created' in l for l in log2) and not any('created ' in l for l in log2)),
        ('both runs ended through the menu and returned to DOS',
         all(any('back to DOS' in l for l in imgtests.read_lines(work, n) or []) for n in ('BL1.OUT', 'BL2.OUT'))),
    )
    ok = True
    for name, c in checks:
        print('%s %s' % ('ok  ' if c else 'FAIL', name))
        ok = ok and c
    print('ブランクディスク: %s' % ('通過' if ok else '失敗'))
    return ok


def test_profile(work):
    """プロファイル @<ファイル> (spec.md)。コマンド行と同じ書き方の項目を並べたファイルから起動し、-dipsw の値が起動時の表示に
    出ることで、ファイルの中身が読まれたこと、後に書いたもの (コマンド行でもファイルでも) が有効なことを見る。
    無いファイル、ファイルの中の @ は、理由を出して起動しない"""
    with open(os.path.join(BUILT, 'IPL.BIN'), 'rb') as f:
        img = bytearray(77 * 2 * 8 * 1024)
        img[0:1024] = f.read()
    with open(os.path.join(work, 'PF.IMG'), 'wb') as f:
        f.write(img)
    with open(os.path.join(work, 'P1.PRO'), 'wb') as f:
        f.write(b'# profile for the test\r\n-fdd0 PF.IMG\r\n-dipsw 12F4FB   # overridden by a later -dipsw\r\n\t-menukeys\t04,15\r\n')
    with open(os.path.join(work, 'P2.PRO'), 'wb') as f:
        f.write(b'@P1.PRO\r\n')
    outs = ('PR1.OUT', 'PR2.OUT', 'PR3.OUT', 'PR4.OUT', 'PR5.OUT')
    for name in outs:
        if os.path.exists(os.path.join(work, name)):
            os.remove(os.path.join(work, name))
    finished = dosenv.run_batch(['VBM98.EXE @P1.PRO > PR1.OUT',
                                 'VBM98.EXE @P1.PRO -dipsw 34F4FB > PR2.OUT',
                                 'VBM98.EXE -dipsw 34F4FB @P1.PRO > PR3.OUT',
                                 'VBM98.EXE @NOPE.PRO -fdd0 PF.IMG -menukeys 04,15 > PR4.OUT',
                                 'VBM98.EXE @P2.PRO > PR5.OUT'], 300, core='normal')
    out = {n: imgtests.read_lines(work, n) or [] for n in outs}
    for n in outs:
        for line in out[n]:
            if 'dipsw SW1-3' in line or 'profile' in line or 'halted' in line or 'bad' in line:
                print('  %s: %s' % (n[:3], line))

    def booted(lines):
        return any('halted' in l for l in lines) and any('back to DOS' in l for l in lines)

    checks = (
        ('batch finished', finished),
        ('@P1.PRO alone: booted from the image named in the profile with its -dipsw',
         booted(out['PR1.OUT']) and any('guest dipsw SW1-3: 12 F4 FB' in l for l in out['PR1.OUT'])),
        ('-dipsw after @P1.PRO on the command line wins', booted(out['PR2.OUT']) and any('guest dipsw SW1-3: 34 F4 FB' in l for l in out['PR2.OUT'])),
        ('-dipsw before @P1.PRO: the profile, being later, wins', booted(out['PR3.OUT']) and any('guest dipsw SW1-3: 12 F4 FB' in l for l in out['PR3.OUT'])),
        ('a missing profile is reported and nothing runs',
         any('cannot open profile NOPE.PRO' in l for l in out['PR4.OUT']) and not booted(out['PR4.OUT'])),
        ('@ inside a profile is refused', any('P1.PRO: @ inside a profile is not allowed' in l for l in out['PR5.OUT']) and not booted(out['PR5.OUT'])),
    )
    ok = True
    for name, c in checks:
        print('%s %s' % ('ok  ' if c else 'FAIL', name))
        ok = ok and c
    print('プロファイル: %s' % ('通過' if ok else '失敗'))
    return ok


def test_boot(work):
    """IPL が起動し、INT 1Bh の読み書きがイメージに届き、HLT で DOS に戻ることを見る。あわせて、-dipsw / -memsw
    ('*' の桁はホストの値)、-iotrap (定義ファイル)、-sbrom がゲストから見えること、IPL が起こすリセットと
    メニューからのリセットで IPL が読み直されて RAM が残ることを見る"""
    with open(os.path.join(BUILT, 'IPL.BIN'), 'rb') as f:
        ipl = f.read()
    if len(ipl) != 1024:
        print('IPL.BIN が 1024 バイトでない')
        return False
    pattern = bytes((i * 13 + 8) & 0xFF for i in range(1024))
    img = bytearray(77 * 2 * 8 * 1024)
    img[0:1024] = ipl
    img[1024:2048] = pattern
    with open(os.path.join(work, 'B.IMG'), 'wb') as f:
        f.write(img)
    # -iotrap の定義ファイル (CRLF、空行あり): ゲストの 0F31h を 31h (DIP SW2) に読み替える
    with open(os.path.join(work, 'I.TXT'), 'wb') as f:
        f.write(b'F31 31\r\n\r\n')
    # サウンド BIOS の代わりの 16KB (中身は番地から決まるパターン)
    sb = bytes(((i * 7 + 3) ^ (i >> 8)) & 0xFF for i in range(16384))
    with open(os.path.join(work, 'S.ROM'), 'wb') as f:
        f.write(sb)
    out = os.path.join(work, 'BOOT.OUT')
    if os.path.exists(out):
        os.remove(out)
    # IPL は 1 回目にリセットを起こし、2 回目で割り込み禁止の HLT に至る。そこで開く VM メニューを開発用のキー列で
    # 「5. リセット」→ Y (3 回目の実行) → HLT → 「4. 終了」→ Y と操作する。
    # -dipsw は NP21/W の既定 (3E 73 7B) と、見ているビット全部で違う値にする。SW2-3 を OFF (20 行) にし、
    # SW2-4 は ON のまま (80 桁。40 桁だとメニューの表示が崩れる)。SW1 の下位 4 桁は '*' (ホストの値: SW1-1 と SW1-3)
    # -memsw は SW4 だけ 08h、他は '*'。コマンド行は DOS の 126 文字の制限に収める (NP21/W では -v30 off が足される
    # ので、-iotrap と -sbrom はプロファイル B.PRO に置く)
    with open(os.path.join(work, 'B.PRO'), 'w') as f:
        f.write('-iotrap I.TXT -sbrom S.ROM\n')
    log = os.path.join(work, 'B.LOG')
    if os.path.exists(log):
        os.remove(log)
    # 前後で実物の DMA コントローラのチャネル 1 を読む (IPL はゲストの中から同じチャネルに書く)
    shutil.copy2(os.path.join(BUILT, 'DMARD.COM'), os.path.join(work, 'DMARD.COM'))
    for name in ('DMA0.OUT', 'DMA1.OUT'):
        if os.path.exists(os.path.join(work, name)):
            os.remove(os.path.join(work, name))
    finished = dosenv.run_batch(['DMARD.COM > DMA0.OUT',
                                 'VBM98.EXE -fdd0 B.IMG -trace -menukeys 05,15,04,15 -dipsw 0*F4FB -memsw ******08******** '
                                 '@B.PRO -log B.LOG > BOOT.OUT',
                                 'DMARD.COM > DMA1.OUT'], 180, core='normal')
    dma0 = ' '.join(imgtests.read_lines(work, 'DMA0.OUT') or []).strip()
    dma1 = ' '.join(imgtests.read_lines(work, 'DMA1.OUT') or []).strip()
    print('  real DMA channel 1 before: %s, after: %s' % (dma0, dma1))
    lines = imgtests.read_lines(work, 'BOOT.OUT') or []
    for line in lines:
        print('  ' + line)
    loglines = imgtests.read_lines(work, 'B.LOG') or []
    with open(os.path.join(work, 'B.IMG'), 'rb') as f:
        rec = f.read()[2048:3072]
    want_sum = word_sum(pattern)
    hdip = host_bytes(lines, 'host dipsw ports 31h 33h 42h') or b'\0\0\0'
    hmsw = host_bytes(lines, 'host memsw 1-8') or b'\0' * 8
    h33, h42 = hdip[1], hdip[2]
    # ゲストが割り込み禁止のまま止まったときにログへ残す内容 (最初に止まった所のぶん)
    halt_at = next((i for i, l in enumerate(loglines) if 'guest halted with interrupts disabled' in l), len(loglines))
    halted = loglines[halt_at + 1:halt_at + 60]
    halted = halted[:next((i for i, l in enumerate(halted) if l.startswith('VBM98: stack at SS:SP:')), -1) + 1]
    checks = (
        ('batch finished', finished),
        ('guest halted and VBM98 returned to DOS', any('halted' in l for l in lines) and any('back to DOS' in l for l in lines)),
        ('IPL ran and wrote itself to sector 3', rec[0x300:0x308] == b'VBM98IPL'),
        ('IPL received the boot DA/UA in AL', rec[0x308] == 0x90),
        ('INT 1Bh read returned 00h', rec[0x309] == 0),
        ('sector 2 contents arrived in the guest', int.from_bytes(rec[0x30A:0x30C], 'little') == want_sum),
        ('the same sector read into a buffer crossing a 64KB boundary (2FC0:0200): 00h and the same contents',
         rec[0x35B] == 0 and int.from_bytes(rec[0x35C:0x35E], 'little') == want_sum),
        ('the same sector read into VRAM (A800:0000): 00h and the same contents read back from VRAM',
         rec[0x35E] == 0 and int.from_bytes(rec[0x35F:0x361], 'little') == want_sum),
        ('result bytes in the work area: ST0=00, next R=3', rec[0x30C] == 0 and rec[0x311] == 3),
        ('port 31h returns the guest SW2 (F4h)', rec[0x315] == 0xF4),
        ('port 33h bit 3 follows SW1-1, which is "*" (the host value)', (rec[0x316] & 0x08) == (h33 & 0x08)),
        ('port 42h bits 4/3/1: SW1-3 from the host ("*"), SW1-8 ON, SW3-8 OFF', (rec[0x317] & 0x1A) == ((h42 & 0x10) | 0x02)),
        ('work area 0480h: SW3-8 OFF -> V30 (00h)', rec[0x318] == 0x00),
        ('work area 0501h bit 6: SW3-8 OFF -> 1', (rec[0x319] & 0x40) == 0x40),
        ('work area 053Ch: 20 rows (SW2-3 OFF) and 80 columns (SW2-4 ON)', (rec[0x31A] & 0x03) == 0x02),
        ('work area 054Ch bits 6/0: SW1-1 from the host ("*"), SW1-8 ON -> 1', (rec[0x31B] & 0x41) == ((0x40 if h33 & 0x08 else 0) | 0x01)),
        ('work area 054Dh bit 5: SW2-8 OFF -> 0', (rec[0x31C] & 0x20) == 0),
        ('host DIP switch values were printed (needed for the "*" checks)', hdip != b'\0\0\0' and hmsw != b'\0' * 8),
        ('memsw: SW4 = 08h, the "*" switches show the host values', rec[0x31E:0x326] == hmsw[:3] + b'\x08' + hmsw[4:]),
        ('-iotrap: port 0F31h is read as 31h (guest SW2 F4h)', rec[0x326] == 0xF4),
        ('-sbrom: the ROM file is visible at CC00:0000, 0001, 3FFF, 2000', rec[0x327:0x32B] == bytes((sb[0], sb[1], sb[0x3FFF], sb[0x2000]))),
        ('IPL ran again after the reset it caused, with its RAM marker intact', rec[0x31D] == 1),
        ('VBM98 reported the reset from the guest and the one from the menu',
         any('reset (guest)' in l for l in lines) and any('reset (menu)' in l for l in lines)),
        ('no extended memory is shown to the guest (0401h and 0594h are 0)', rec[0x32B:0x32E] == b'\0\0\0'),
        ('the hook page is outside the BASIC ROM: INT 1Bh points to the page VBM98 reported, not to F700h',
         hook_page(lines) not in (None, 0xF700) and int.from_bytes(rec[0x330:0x332], 'little') == hook_page(lines) and rec[0x33E] == 0xF4),
        ('the last 4KB of the BASIC ROM area is not replaced with HLT bytes', rec[0x332:0x336] != b'\xF4\xF4\xF4\xF4'),
        ('at the first boot the work area shows drives on the 1MB interface and the boot device 90h',
         rec[0x353:0x356] == bytes((0x03, 0x00, 0x90))),
        ('started from real mode: the start-up output shows the state the CPU is returned to (limits, FS, GS, all fixes on)',
         any('VBM98: real mode; segment limits above 64KB:' in l and 'rmfix 1F' in l for l in lines)),
        ('virtual DMA controller: what the guest wrote to channel 1 (address 1234h, count 0FFFh) reads back',
         rec[0x34F:0x353] == bytes((0x34, 0x12, 0xFF, 0x0F))),
        ('virtual DMA controller: the real channel 1 is untouched (same before and after, and not the guest value)',
         dma0.startswith('DMA1 ') and dma0 == dma1 and dma1 != 'DMA1 1234 0FFF'),
        ('virtual DMA controller: opening the channel is recorded in the log with its settings',
         any('guest opened DMA channel 1: mode 49, address 00051234, count 0FFF' in l for l in loglines)),
        # IPL は自分で起こしたリセットのあとと、メニューからのリセットのあとの 2 回、チャネルを開ける。リセットで
        # チャネルが閉じ直されないと、2 回目は「開けた」にならず 1 になる
        ('virtual DMA controller: a reset closes the channels again (the IPL opens channel 1 once after each of 2 resets)',
         any('DMA channels opened by the guest' in l and l.rstrip().endswith(': 2') for l in lines)),
        ('-log: the log file holds the same lines as the console (boot, INT 1Bh trace, resets, exit)',
         any('booting from drive' in l for l in loglines) and any(l.startswith('1B 5690') for l in loglines) and
         any('reset (menu)' in l for l in loglines) and any('back to DOS' in l for l in loglines)),
        ('-log: a halt with interrupts disabled leaves the registers, the code around CS:IP (CLI before, HLT at) '
         'and the stack in the log, and none of it on the console',
         bool(halted) and halted[0].startswith('VBM98: guest CS:IP=') and
         any(l.startswith('VBM98: code before CS:IP:') and l.rstrip().endswith(' FA') for l in halted) and
         any(l.startswith('VBM98: code at CS:IP: F4') for l in halted) and
         any('last events' in l for l in halted) and
         not any('stack at SS:SP' in l or 'code at CS:IP' in l for l in lines)),
    )
    ok = True
    for name, c in checks:
        print('%s %s' % ('ok  ' if c else 'FAIL', name))
        ok = ok and c
    ok = vram_cleared(work) and ok
    ok = gdc_clock_restored(work) and ok
    print('起動: %s' % ('通過' if ok else '失敗'))
    return ok


def gdc_clock_restored(work):
    """終了時に、グラフィック GDC のクロックがホストの値へ戻ること (design.md §16)。先に CLKRD.COM でホストのクロック
    (09A0h) を読み、clkipl.S にその反対を書き込んで起動する。IPL はゲストの中でクロックを切り替えて止まり、VBM98 の
    あとにもう一度読む。IPL は切り替える前と後の値を -peek で残すので、ゲストがホストと反対のクロックで終わったこと
    (同じなら、戻さなくても前後が同じになる) も見る。参考実装の BIOS の AH=42h は、ワークエリアの bit 2 が望む状態と
    合っていればクロックを書かないので、内蔵 BIOS でも見分けになる。ただしホストが 5MHz (DIP SW2-8 ON) だと、ゲストの
    起動時に内蔵 BIOS がワークエリアの bit 2 を落とし、終了時の AH=42h が 5MHz に切り替え直すので、VBM98 が戻さなくても
    戻ってしまう (直す前の版で通った)。NP21/W では SW2-8 を OFF (2.5MHz) にして走らせる (実機の報告と同じ条件)。
    09A0h はクロックを読めない機種やエミュレータがある (資料 io_disp.txt) ので、切り替えが見えない環境では飛ばす。
    NP21/W では見えることを求める"""
    shutil.copy2(os.path.join(BUILT, 'CLKRD.COM'), os.path.join(work, 'CLKRD.COM'))
    for name in ('CK0.OUT', 'CK1.OUT', 'CK.OUT', 'CK.LOG'):
        if os.path.exists(os.path.join(work, name)):
            os.remove(os.path.join(work, name))
    ini = None
    dip = dosenv.np21w_ini_get('DIPswtch')
    if dip:
        sw = dip.split()
        sw[1] = '%02x' % (int(sw[1], 16) | 0x80)
        ini = {'DIPswtch': ' '.join(sw)}
    first = dosenv.run_batch(['CLKRD.COM > CK0.OUT'], 120, core='normal', np21w_ini=ini)

    def clk(name):
        """CLKRD.COM の出力 'CLK xx yy' の (09A0h, 054Dh)。無ければ None"""
        for line in imgtests.read_lines(work, name) or []:
            m = re.match(r'CLK ([0-9A-F]{2}) ([0-9A-F]{2})', line)
            if m:
                return int(m.group(1), 16), int(m.group(2), 16)
        return None

    before = clk('CK0.OUT')
    with open(os.path.join(BUILT, 'CLKIPL.BIN'), 'rb') as f:
        img = bytearray(77 * 2 * 8 * 1024)
        img[0:1024] = f.read().ljust(1024, b'\0')
    img[2] = 0 if before is not None and before[0] & 2 else 1     # clkipl.S の target: ホストと反対のクロック
    with open(os.path.join(work, 'CK.IMG'), 'wb') as f:
        f.write(img)
    finished = first and dosenv.run_batch(['VBM98.EXE -fdd0 CK.IMG -peek 00710 -menukeys 04,15 -log CK.LOG > CK.OUT',
                                           'CLKRD.COM > CK1.OUT'], 180, core='normal', np21w_ini=ini)
    after = clk('CK1.OUT')
    log = imgtests.read_lines(work, 'CK.LOG') or []
    peek = [l for l in log if l.startswith('VBM98: guest 00710:')]
    seen = [int(h, 16) for h in peek[0].split(':', 2)[2].split()] if peek else []
    print('  GDC clock: before %s, guest %s, after %s' % (before, seen[:3], after))
    opposite = (before is not None and len(seen) >= 3 and seen[2] == 0x5A and
                seen[1] == (0 if before[0] & 2 else 3))
    if not opposite and dosenv._select()[0] != 'np21w':
        print('skip GDC clock: the clock the IPL set cannot be seen through port 09A0h here')
        return finished
    checks = (
        ('GDC clock: batches finished', finished),
        ('GDC clock: the guest ended with the clock opposite to the host (both 2.5MHz or both 5MHz, read by the IPL)',
         opposite),
        ('GDC clock: back in DOS, the clock is what it was before VBM98 (09A0h bits 1-0)',
         before is not None and after is not None and (before[0] & 3) == (after[0] & 3)),
        ('GDC clock: and the BIOS work area 054Dh bit 2 is as before',
         before is not None and after is not None and (before[1] & 4) == (after[1] & 4)),
    )
    ok = True
    for name, c in checks:
        print('%s %s' % ('ok  ' if c else 'FAIL', name))
        ok = ok and c
    return ok


def vram_cleared(work):
    """起動時とリセット時に、グラフィック VRAM が消されること (design.md §16)。先に色の帯を描く IPL (shotipl.S) を
    動かして VRAM に絵を残し、続けて vramipl.S を起動する。その IPL は、起動した時点の VRAM の 5 か所 (B・R・G・E の
    各プレーンと、ページ 1 の B プレーン) を控え、同じ所に A5h を書いてから自分でリセットを起こし、再起動後の
    5 か所も控える。帯が残っていれば最初の B プレーンが FFh、リセットで消されていなければあとの 5 つが A5h になる。
    第 4 プレーン (E) は、VBM98 が「消した」とログに書いたときだけ見る (拡張 G-VRAM のない環境では消さない)"""
    for binname, imgname in (('SHOTIPL.BIN', 'VS.IMG'), ('VRAMIPL.BIN', 'VR.IMG')):
        with open(os.path.join(BUILT, binname), 'rb') as f:
            img = bytearray(77 * 2 * 8 * 1024)
            img[0:1024] = f.read()
        with open(os.path.join(work, imgname), 'wb') as f:
            f.write(img)
    for name in ('VS.OUT', 'VR.OUT', 'VR.LOG'):
        if os.path.exists(os.path.join(work, name)):
            os.remove(os.path.join(work, name))
    finished = dosenv.run_batch(['VBM98.EXE -fdd0 VS.IMG -tick -stopafter 100 > VS.OUT',
                                 'VBM98.EXE -fdd0 VR.IMG -peek 00710 -menukeys 04,15 -log VR.LOG > VR.OUT'],
                                180, core='normal')
    log = imgtests.read_lines(work, 'VR.LOG') or []
    for line in log:
        if 'guest 00710' in line or 'graphics VRAM' in line or 'reset (' in line:
            print('  ' + line[:150])
    peek = [l for l in log if l.startswith('VBM98: guest 00710:')]
    seen = [int(h, 16) for h in peek[0].split(':', 2)[2].split()] if peek else []
    cleared = [l for l in log if 'graphics VRAM cleared' in l]
    with_e = bool(cleared) and all('planes B R G E' in l for l in cleared)
    idx = (0, 1, 2, 3, 4) if with_e else (0, 1, 2, 4)
    checks = (
        ('graphics VRAM: batch finished', finished),
        ('graphics VRAM: cleared at start and at the reset the IPL raised (two lines in the log, a reset between them)',
         len(cleared) == 2 and any('reset (guest)' in l for l in log)),
        ('graphics VRAM: the IPL sampled the planes twice (its marks follow each set of samples)',
         len(seen) == 16 and seen[5] == 0x5A and seen[13] == 0x5A),
        ('graphics VRAM: nothing of the previous guest was left at start (plane B had FFh there)',
         len(seen) == 16 and seen[5] == 0x5A and all(seen[i] == 0 for i in idx)),
        ('graphics VRAM: what the guest wrote (A5h) was gone after the reset, on both pages',
         len(seen) == 16 and seen[13] == 0x5A and all(seen[8 + i] == 0 for i in idx)),
    )
    ok = True
    for name, c in checks:
        print('%s %s' % ('ok  ' if c else 'FAIL', name))
        ok = ok and c
    return ok


def read_png4(path):
    """4 ビットのインデックスカラー PNG を読み解き、{'rows': 画素のパレット番号の 2 次元リスト,
    'plte': [(R, G, B), ...]} を返す。ない・壊れている・形式が違うときは None。チャンクの CRC も確かめる"""
    import struct
    import zlib
    if not os.path.exists(path):
        return None
    with open(path, 'rb') as f:
        data = f.read()
    if data[:8] != b'\x89PNG\r\n\x1a\n':
        return None
    pos, chunks = 8, {}
    while pos + 12 <= len(data):
        length, ctype = struct.unpack('>I4s', data[pos:pos + 8])
        body = data[pos + 8:pos + 8 + length]
        if zlib.crc32(ctype + body) & 0xFFFFFFFF != struct.unpack('>I', data[pos + 8 + length:pos + 12 + length])[0]:
            return None
        chunks[ctype] = body
        pos += 12 + length
    width, height, depth, ctype = struct.unpack('>IIBB', chunks[b'IHDR'][:10])
    if (depth, ctype) != (4, 3):
        return None
    raw = zlib.decompress(chunks[b'IDAT'])
    rb = 1 + width // 2
    rows = []
    for y in range(height):
        row = raw[y * rb:(y + 1) * rb]
        if row[0] != 0:
            return None
        px = []
        for b in row[1:]:
            px += [b >> 4, b & 15]
        rows.append(px[:width])
    plte = chunks[b'PLTE']
    return {'rows': rows, 'plte': [tuple(plte[i:i + 3]) for i in range(0, len(plte), 3)]}


def test_shot(work):
    """スクリーンショット: 試験用の IPL (tests/boot/shotipl.S) が書いたテキストと色の帯が、
    -shotat で撮った 2 つの PNG に写るか。文字の形はフォント ROM 次第なので、色と有無だけを見る"""
    with open(os.path.join(BUILT, 'SHOTIPL.BIN'), 'rb') as f:
        ipl = f.read()
    if len(ipl) != 1024:
        print('SHOTIPL.BIN が 1024 バイトでない')
        return False
    img = bytearray(77 * 2 * 8 * 1024)
    img[0:1024] = ipl
    with open(os.path.join(work, 'S.IMG'), 'wb') as f:
        f.write(img)
    # BIOS を通さずに 400 ラインにする IPL (SHOT400.BIN)。BIOS ワークエリアは 200 ラインのままなので、GDC への設定を
    # 追っていないと縦 2 倍で写る。-dipsw の SW1-1 (2 桁目の bit 0) が OFF (標準解像度のディスプレイ) なら、同じ設定でも
    # 200 ラインのままとして扱う
    with open(os.path.join(BUILT, 'SHOT400.BIN'), 'rb') as f:
        img4 = bytearray(77 * 2 * 8 * 1024)
        img4[0:1024] = f.read()
    with open(os.path.join(work, 'S4.IMG'), 'wb') as f:
        f.write(img4)
    # 帯をページ 1 に描いてページ 1 を表示し、描画ページはページ 0 に戻す IPL (SHOTPG1.BIN)。そのあと、ホスト側で
    # ページ 1 を表示したままにして (PAGESET.COM)、ふつうの IPL を撮る: ゲストがページ 0 を表示して描ける状態で始まること
    # (起動時に BIOS に画面モードを設定させているので、表示ページもそこで 0 に戻る)
    shutil.copy2(os.path.join(BUILT, 'PAGESET.COM'), os.path.join(work, 'PAGESET.COM'))
    with open(os.path.join(BUILT, 'SHOTPG1.BIN'), 'rb') as f:
        img5 = bytearray(77 * 2 * 8 * 1024)
        img5[0:1024] = f.read()
    with open(os.path.join(work, 'S5.IMG'), 'wb') as f:
        f.write(img5)
    for name in ('S5001G.PNG', 'S5001T.PNG', 'S6001G.PNG', 'S6001T.PNG', 'SHOT5.OUT', 'SHOT6.OUT'):
        if os.path.exists(os.path.join(work, name)):
            os.remove(os.path.join(work, name))
    for name in ('S4A001G.PNG', 'S4A001T.PNG', 'S4B001G.PNG', 'S4B001T.PNG', 'SHOT4A.OUT', 'SHOT4B.OUT'):
        if os.path.exists(os.path.join(work, name)):
            os.remove(os.path.join(work, name))
    for name in ('SHOT.OUT', 'S.LOG', 'S001G.PNG', 'S001T.PNG', 'S002G.PNG', 'S002T.PNG',
                 'SHOTL.OUT', 'SL.LOG', 'SL001G.PNG', 'SL001T.PNG', 'SL002G.PNG', 'SL002T.PNG'):
        if os.path.exists(os.path.join(work, name)):
            os.remove(os.path.join(work, name))
    # 文字フォントを 6x8 ドットにして待つ IPL (SHOTF6.BIN)。テキストの PNG は文字のライン 0〜7 を縦 2 倍で描く
    with open(os.path.join(BUILT, 'SHOTF6.BIN'), 'rb') as f:
        imgf = bytearray(77 * 2 * 8 * 1024)
        imgf[0:1024] = f.read()
    with open(os.path.join(work, 'SF.IMG'), 'wb') as f:
        f.write(imgf)
    for name in ('SHOTF.OUT', 'SF.LOG', 'SF001G.PNG', 'SF001T.PNG'):
        if os.path.exists(os.path.join(work, name)):
            os.remove(os.path.join(work, name))
    # グラフィックチャージャーを比較読み出しのモードにして回り続ける IPL。その間は、どのプレーンの番地を読んでも
    # 「色 0 の画素が 1」の同じ値が返る。SHOTTCR.BIN は 1 周ごとに一瞬だけ止める (撮るのはその瞬間まで待つ)。
    # SHOTTCRK.BIN は止めない (待ちきって、読めたままを撮る)。SHOTMONO.BIN はチャージャーを使わずに、プレーンが
    # どれも同じ内容の絵 (白い帯) を出す。PLANERD.COM は、DOS に戻ったあとのプレーンの読め方を見る
    shutil.copy2(os.path.join(BUILT, 'PLANERD.COM'), os.path.join(work, 'PLANERD.COM'))
    for tag, binname in (('S7', 'SHOTTCR.BIN'), ('S8', 'SHOTTCRK.BIN'), ('S9', 'SHOTMONO.BIN')):
        with open(os.path.join(BUILT, binname), 'rb') as f:
            imgc = bytearray(77 * 2 * 8 * 1024)
            imgc[0:1024] = f.read()
        with open(os.path.join(work, tag + '.IMG'), 'wb') as f:
            f.write(imgc)
        for name in (tag + '001G.PNG', tag + '001T.PNG', tag + '.LOG', 'SHOT%s.OUT' % tag[1], 'PLANE.OUT'):
            if os.path.exists(os.path.join(work, name)):
                os.remove(os.path.join(work, name))
    # 画面を 20 行にして待つ IPL (tests/boot/textipl.S)。SA は BIOS で、SB はポートに直接書いて 20 行にする。
    # テキストの PNG は画面と同じ行の間隔 (1 行 20 ライン、文字はその 3 ライン目から 16 ライン) で描かれる
    for tag, binname in (('SA', 'TEXT20.BIN'), ('SB', 'TEXT20D.BIN')):
        with open(os.path.join(BUILT, binname), 'rb') as f:
            imgc = bytearray(77 * 2 * 8 * 1024)
            imgc[0:1024] = f.read()
        with open(os.path.join(work, tag + '.IMG'), 'wb') as f:
            f.write(imgc)
        for name in (tag + '001G.PNG', tag + '001T.PNG', tag + '.LOG', 'SHOT%s.OUT' % tag[1]):
            if os.path.exists(os.path.join(work, name)):
                os.remove(os.path.join(work, name))
    # 1 枚目は 8 色モード。IPL が約 1 秒後に 16 色モードへ移るので、2 枚目は 16 色モード
    finished = dosenv.run_batch(['VBM98.EXE -fdd0 S.IMG -tick -shotat 50,150 -stopafter 200 -log S.LOG,1 > SHOT.OUT',
                                 'VBM98.EXE -fdd0 SA.IMG -tick -shotat 50 -stopafter 100 -ss SA -log SA.LOG > SHOTA.OUT',
                                 'VBM98.EXE -fdd0 SB.IMG -tick -shotat 50 -stopafter 100 -ss SB -log SB.LOG > SHOTB.OUT',
                                 'VBM98.EXE -fdd0 S4.IMG -tick -shotat 50 -stopafter 100 -ss S4A -dipsw *0**** > SHOT4A.OUT',
                                 'VBM98.EXE -fdd0 S4.IMG -tick -shotat 50 -stopafter 100 -ss S4B -dipsw *1**** > SHOT4B.OUT',
                                 'PAGESET.COM',
                                 'VBM98.EXE -fdd0 S.IMG -tick -shotat 50 -stopafter 100 -ss S6 > SHOT6.OUT',
                                 'VBM98.EXE -fdd0 S5.IMG -tick -shotat 50 -stopafter 100 -ss S5 > SHOT5.OUT',
                                 'VBM98.EXE -fdd0 S7.IMG -tick -shotat 50 -stopafter 100 -ss S7 -log S7.LOG > SHOT7.OUT',
                                 'VBM98.EXE -fdd0 S8.IMG -tick -shotat 50 -stopafter 150 -ss S8 -log S8.LOG > SHOT8.OUT',
                                 'PLANERD.COM > PLANE.OUT',
                                 'VBM98.EXE -fdd0 S9.IMG -tick -shotat 50 -stopafter 100 -ss S9 -log S9.LOG > SHOT9.OUT',
                                 'VBM98.EXE -fdd0 S.IMG -tick -shotat 50,150 -stopafter 200 -ss SL -ankslow -log SL.LOG > SHOTL.OUT',
                                 'VBM98.EXE -fdd0 SF.IMG -tick -shotat 50 -stopafter 100 -ss SF -log SF.LOG > SHOTF.OUT'],
                                420, core='normal')
    for line in imgtests.read_lines(work, 'SHOT.OUT') or []:
        print('  ' + line)
    if not finished:
        # VBM98 が終わらなかったときは SHOT.OUT が空なので、どこまで進んだかは心拍つきのログでしか分からない
        for line in (imgtests.read_lines(work, 'S.LOG') or [])[-12:]:
            print('  S.LOG: ' + line)
    g1 = read_png4(os.path.join(work, 'S001G.PNG'))
    t1 = read_png4(os.path.join(work, 'S001T.PNG'))
    g2 = read_png4(os.path.join(work, 'S002G.PNG'))
    t2 = read_png4(os.path.join(work, 'S002T.PNG'))
    g = g1['rows'] if g1 else None
    t = t1['rows'] if t1 else None
    h = g2['rows'] if g2 else None

    def cell(rows, r, c):
        """テキストの桁 (8×16) にある、透明 (8) 以外のパレット番号の集まり"""
        return {rows[y][x] for y in range(r * 16, r * 16 + 16) for x in range(c * 8, c * 8 + 8)} - {8}

    def count(rows, r, c, idx):
        return sum(1 for y in range(r * 16, r * 16 + 16) for x in range(c * 8, c * 8 + 8) if rows[y][x] == idx)

    def same_glyphs(rows, r):
        """r 行 0〜3 桁の画素が 1 行目 (漢字の右の桁を偶数バイトの bit 7 で印した形) と一致し、右の桁が左の桁と違う
        (左半分を 2 回描いていない)"""
        def pix(rr, c):
            return [rows[y][c * 8:c * 8 + 8] for y in range(rr * 16, rr * 16 + 16)]
        return all(pix(r, c) == pix(1, c) for c in range(4)) and pix(1, 0) != pix(1, 1) and pix(1, 2) != pix(1, 3)

    bars = ((0, 1), (8, 2), (16, 4), (24, 7))
    g4a = read_png4(os.path.join(work, 'S4A001G.PNG'))
    g4b = read_png4(os.path.join(work, 'S4B001G.PNG'))
    g5 = read_png4(os.path.join(work, 'S5001G.PNG'))
    g6 = read_png4(os.path.join(work, 'S6001G.PNG'))

    def bars_at(p, y0, y1):
        """帯が画像の y0〜y1-1 行にだけある (その上下 2 行は色 0)"""
        if p is None:
            return False
        rows = p['rows']
        return (all(rows[y][x] == c for x0, c in bars for x in range(x0, x0 + 8) for y in range(y0, y1)) and
                all(rows[y][x] == 0 for x in range(32) for y in (y0 - 2, y0 - 1, y1, y1 + 1)))

    def bars_ok(rows):
        return all(rows[y][x] == c for x0, c in bars for x in range(x0, x0 + 8) for y in range(20, 40))

    g7 = read_png4(os.path.join(work, 'S7001G.PNG'))
    g8 = read_png4(os.path.join(work, 'S8001G.PNG'))
    g9 = read_png4(os.path.join(work, 'S9001G.PNG'))
    log7, log8, log9 = (imgtests.read_lines(work, n) or [] for n in ('S7.LOG', 'S8.LOG', 'S9.LOG'))
    plane = ' '.join(imgtests.read_lines(work, 'PLANE.OUT') or []).strip()
    print('  planes after the run that leaves the charger on: %s' % plane)

    def text20(tag):
        """20 行の画面のテキストの PNG。IPL は r 行 c 桁 (c >= 3) に 'A' + (r + c) mod 26 を白で書く。1 行 20 ラインで、
        上下 2 ラインずつが空き、文字はその間の 16 ライン。1 行 3 桁の文字は 0 行 4 桁と同じなので、形が一致するはず
        (25 行の間隔で描かれていれば、位置がずれて一致しない)"""
        p = read_png4(os.path.join(work, tag + '001T.PNG'))
        if p is None or len(p['rows']) != 400:
            return False
        rows = p['rows']

        def block(r, c):
            return [rows[r * 20 + 2 + y][c * 8:c * 8 + 8] for y in range(16)]

        gaps = all(v == 8 for r in range(20) for y in (r * 20, r * 20 + 1, r * 20 + 18, r * 20 + 19) for v in rows[y])
        inked = all(any(v == 7 for line in block(r, 3) for v in line) for r in (0, 1, 19))
        return gaps and inked and block(1, 3) == block(0, 4) and block(19, 3) == block(0, 22) and block(0, 3) != block(0, 4)

    def put_off(log):
        return any('screenshot put off' in l for l in log)

    def alike(log):
        return any('all bit planes read the same. If' in l for l in log)

    def ank_lines(log):
        """'ANK patterns: N codes from the F font, M read now in vsync (K line retries, L lines past the limit)' の行を
        (N, F, M, L) の並びにする"""
        return [(int(n), f, int(m), int(miss)) for n, f, m, k, miss in re.findall(
            r'ANK patterns: (\d+) codes from the (\S+) font, (\d+) read now in vsync \((\d+) line retries, (\d+) lines past',
            '\n'.join(log))]

    slog = imgtests.read_lines(work, 'S.LOG') or []
    sllog = imgtests.read_lines(work, 'SL.LOG') or []
    sflog = imgtests.read_lines(work, 'SF.LOG') or []
    for line in slog + sllog + sflog:
        if 'ANK' in line:
            print('  ' + line[:150])
    ank_s, ank_sl, ank_sf = ank_lines(slog), ank_lines(sllog), ank_lines(sflog)
    tl1 = read_png4(os.path.join(work, 'SL001T.PNG'))
    tl2 = read_png4(os.path.join(work, 'SL002T.PNG'))
    tf = read_png4(os.path.join(work, 'SF001T.PNG'))

    def doubled(p):
        """各テキスト行 (16 ライン) の中で、ライン 2k と 2k+1 が同じ。空でない行が少なくとも 1 つある"""
        if p is None or len(p['rows']) != 400:
            return False
        rows = p['rows']
        pairs = all(rows[r * 16 + 2 * k] == rows[r * 16 + 2 * k + 1] for r in range(25) for k in range(8))
        return pairs and any(v != 8 for y in range(16) for v in rows[y])

    checks = (
        ('batch finished', finished),
        ('four PNG files, 640x400, 4-bit indexed, CRCs good',
         all(p is not None and len(p['rows']) == 400 and len(p['rows'][0]) == 640 for p in (g1, t1, g2, t2))),
        ('8-colour: palette has 8 entries and colour 1 is blue', g1 is not None and len(g1['plte']) == 8 and g1['plte'][1] == (0, 0, 255)),
        ('8-colour: colour bars 1/2/4/7 at x 0-31, image rows 20-39 (VRAM lines 10-19 doubled)', g is not None and bars_ok(g)),
        ('8-colour: outside the bars is colour 0', g is not None and g[19][0] == 0 and g[40][0] == 0 and g[30][32] == 0 and g[100][100] == 0),
        ('400 lines set through the GDC, not the BIOS: VRAM lines 10-19 are image rows 10-19 (not doubled)', bars_at(g4a, 10, 20)),
        ('the same on a standard-resolution display setting (SW1-1 OFF): still taken as 200 lines, rows 20-39', bars_at(g4b, 20, 40)),
        ('bars drawn on page 1 and shown, with page 0 selected for drawing: the screenshot is of the page on display',
         bars_at(g5, 20, 40)),
        ('started while the host shows page 1: the guest gets page 0 for both display and drawing (the bars are in the picture)',
         bars_at(g6, 20, 40)),
        ('graphic charger in compare mode, switched off for an instant in each loop: the screenshot shows the bars',
         bars_at(g7, 20, 40)),
        ('that screenshot was put off until the charger went off, and taken without the warning',
         put_off(log7) and not alike(log7)),
        ('charger never switched off: a screenshot is still taken, of what can be read (white, the bars black), '
         'and the log says so',
         g8 is not None and g8['rows'][100][100] == 7 and all(g8['rows'][30][x] == 0 for x in range(32)) and
         put_off(log8) and alike(log8)),
        ('after that run VBM98 is back in DOS with the charger off: the blue bar reads FF in plane B and 00 in plane R',
         plane == 'PLANE FF00'),
        ('planes all alike without the charger (white bars): put off, then taken as it is',
         g9 is not None and all(g9['rows'][y][x] == 7 for x in range(32) for y in range(20, 40)) and
         g9['rows'][100][100] == 0 and put_off(log9)),
        ('16-colour: palette has 16 entries, entry 8 is the red the IPL set, entry 1 is the power-on half blue',
         g2 is not None and len(g2['plte']) == 16 and g2['plte'][8] == (255, 0, 0) and g2['plte'][1] == (0, 0, 119)),
        ('16-colour: the bars keep indices 1/2/4/7 and the E-plane bar at x 32-39 is index 8',
         h is not None and bars_ok(h) and all(h[y][x] == 8 for x in range(32, 40) for y in range(20, 40))),
        ('text: "V" at row 0 col 0 has white pixels and nothing else', t is not None and cell(t, 0, 0) == {7}),
        ('text: kanji at row 1 cols 0-3 are red (16-dot wide glyphs span two cells)',
         t is not None and all(cell(t, 1, c) == {2} for c in range(4))),
        ('text: the same kanji with the right cell marked by bit 7 of the odd byte (row 5), not marked (row 6), '
         'or holding 0087h (row 7) are drawn exactly as in row 1',
         t is not None and all(same_glyphs(t, r) for r in (5, 6, 7))),
        ('text: half-width katakana (ANK B1h, DDh) at row 8 are drawn in white',
         t is not None and cell(t, 8, 0) == {7} and cell(t, 8, 1) == {7}),
        ('text: reversed "R" at row 2 is mostly white', t is not None and count(t, 2, 0, 7) >= 64),
        ('text: underlined "U" at row 3 has a yellow bottom line', t is not None and all(t[3 * 16 + 15][x] == 6 for x in range(8))),
        ('text: secret "S" at row 4 is transparent', t is not None and cell(t, 4, 0) == set()),
        ('text: an empty cell is transparent', t is not None and cell(t, 10, 40) == set()),
        ('the log records the attribute counts of the text shot: 1 reversed cell ("R"), 1 hidden ("S"), cell 0 attr E1',
         any('text attributes: 1 of 2000 cells reversed, 1 hidden, cell 0 attr E1' in l
             for l in imgtests.read_lines(work, 'S.LOG') or [])),
        ('the log records the text layout of that shot: 25 rows of 16 lines',
         any('screenshot: text: 25 rows of 16 lines, glyphs 0 lines down' in l for l in imgtests.read_lines(work, 'S.LOG') or [])),
        # 実機 (BX・RA2) では ANK のパターンが VSYNC の期間の中でしか読めない。エミュレータの CG は期間に依らないので、
        # どの道を通ったかはログの行で見る (design.md §12)
        ('ANK fonts were read at startup with the display off, after the reads matched those taken in vsync',
         any('ANK fonts: read with the display off (8 codes matched the reads in vsync)' in l for l in slog)),
        ('both text shots drew the ANK patterns from that startup copy of the 7x13 font: none read at shot time',
         len(ank_s) == 2 and all(n > 0 and f == '7x13' and m == 0 for n, f, m, miss in ank_s)),
        ('-ankslow (no startup copy): the first shot read every ANK code it needed in vsync, the second reused them',
         any('ANK fonts: -ankslow' in l for l in sllog) and len(ank_sl) == 2 and
         ank_sl[0][0] > 0 and ank_sl[0][2] == ank_sl[0][0] and ank_sl[1][2] == 0 and
         all(miss == 0 for n, f, m, miss in ank_sl)),
        ('-ankslow: both text PNGs are identical, pixel for pixel, to those drawn from the startup copy',
         t1 is not None and t2 is not None and tl1 is not None and tl2 is not None and
         tl1['rows'] == t1['rows'] and tl2['rows'] == t2['rows']),
        ('guest that selected the 6x8 font (68h <- 06h): the log names that font, and each text row is glyph lines 0-7 '
         'drawn twice (the 7x13 shot of the same text is not)',
         len(ank_sf) == 1 and ank_sf[0][1] == '6x8' and doubled(tf) and not doubled(t1)),
        ('guest that set 20 lines through the BIOS: the text shot has 20 rows of 20 lines, glyphs 2 lines down, gaps transparent',
         text20('SA') and any('screenshot: text: 20 rows of 20 lines, glyphs 2 lines down' in l
                              for l in imgtests.read_lines(work, 'SA.LOG') or [])),
        ('guest that set 20 lines through the ports: the same picture layout',
         text20('SB') and any('screenshot: text: 20 rows of 20 lines, glyphs 2 lines down' in l
                              for l in imgtests.read_lines(work, 'SB.LOG') or [])),
    )
    ok = True
    for name, c in checks:
        print('%s %s' % ('ok  ' if c else 'FAIL', name))
        ok = ok and c
    print('スクリーンショット: %s' % ('通過' if ok else '失敗'))
    return ok


def read_screen(work):
    """TVDUMP.COM が書いた TV.BIN (テキスト VRAM の文字の面) を、行ごとの文字列にする。漢字は '?' にする"""
    path = os.path.join(work, 'TV.BIN')
    if not os.path.exists(path):
        return []
    with open(path, 'rb') as f:
        tv = f.read()
    rows = []
    for r in range(len(tv) // 160):
        cells = tv[r * 160:(r + 1) * 160]
        rows.append(''.join(chr(cells[i]) if cells[i + 1] == 0 and 0x20 <= cells[i] < 0x7F else '?'
                            for i in range(0, 160, 2)).rstrip())
    return rows


def test_con(work):
    """出力をファイルに向けずに走らせたとき、DOS に戻ったあとの画面に残るもの。ほかの試験は出力をファイルで読むので、
    画面でだけ起きること (ホストの画面を戻すときに表示が消える、改行で左端に戻らない) はここでしか見えない。
    実物の MS-DOS (VBM_MSDOS) があれば、その上でも見る (コンソールの改行の扱いが DOS ごとに違う)"""
    with open(os.path.join(BUILT, 'IPL.BIN'), 'rb') as f:
        ipl = f.read()
    shutil.copy2(os.path.join(BUILT, 'TVDUMP.COM'), os.path.join(work, 'TVDUMP.COM'))
    ok = True
    for msdos in (False, True):
        if msdos and (dosenv.name() != 'np21w' or not dosenv.msdos_image()):
            continue
        img = bytearray(77 * 2 * 8 * 1024)
        img[0:1024] = ipl
        with open(os.path.join(work, 'C.IMG'), 'wb') as f:
            f.write(img)
        if os.path.exists(os.path.join(work, 'TV.BIN')):
            os.remove(os.path.join(work, 'TV.BIN'))
        # IPL は自分でリセットしてから止まる。メニューが開くので、開発用のキー列で「終了」を選ぶ
        finished = dosenv.run_batch(['VBM98.EXE -fdd0 C.IMG -menukeys 04,15', 'TVDUMP.COM'], 180, core='normal', msdos=msdos)
        rows = read_screen(work)
        for row in rows:
            if row:
                print('  |' + row)
        ours = [r for r in rows if 'VBM98: ' in r]
        tag = 'on MS-DOS: ' if msdos else ''
        for name, c in (
            (tag + 'batch finished', finished),
            (tag + 'the reason for the exit is on the screen after VBM98 returns',
             any('VBM98: exit from the VM menu (guest halted)' in r for r in rows)),
            (tag + 'what VBM98 printed before the guest started is still on the screen',
             any('VBM98: booting from drive 0' in r for r in rows)),
            (tag + 'every line of VBM98 starts at the left edge of the screen',
             len(ours) >= 4 and all(r.startswith('VBM98: ') for r in ours)),
        ):
            print('%s %s' % ('ok  ' if c else 'FAIL', name))
            ok = ok and c

    # ゲストの例外で止まったとき。内容は DOS を通さずテキスト VRAM に直接書かれ、キーを待つ (開発用のキー列の 1 つが
    # それに答える)。待っている間の画面は、-trace を付けると VBM98 が 0 行目と 1 行目をログに写すので、それを読む
    with open(os.path.join(BUILT, 'FAULTIPL.BIN'), 'rb') as f:
        img = bytearray(77 * 2 * 8 * 1024)
        img[0:1024] = f.read()
    with open(os.path.join(work, 'F.IMG'), 'wb') as f:
        f.write(img)
    for name in ('TV.BIN', 'F.LOG'):
        if os.path.exists(os.path.join(work, name)):
            os.remove(os.path.join(work, name))
    finished = dosenv.run_batch(['VBM98.EXE -fdd0 F.IMG -trace -menukeys 1C -log F.LOG -progress', 'TVDUMP.COM'], 180,
                                core='normal')
    flog = imgtests.read_lines(work, 'F.LOG') or []
    shown = {}
    for line in flog:
        if line.startswith('VBM98: tvram row '):
            head, cells = line.split(':', 2)[1:]
            words = [int(w, 16) for w in cells.split()]
            shown[int(head.split()[-1])] = ''.join(chr(w) if 0x20 <= w < 0x7F else '?' for w in words).rstrip()
    for r in sorted(shown):
        print('  while waiting, row %d |%s' % (r, shown[r]))
    rows = read_screen(work)
    for row in rows:
        if row:
            print('  |' + row)
    for name, c in (
        ('guest exception: batch finished', finished),
        ('guest exception: the first line gives the vector (0D), the error code and the address',
         any('guest raised an unexpected exception 0D (error 0000) at 1FC0:' in l for l in flog)),
        ('guest exception: the report is written straight into the text screen, from row 1',
         shown.get(1, '').startswith('VBM98: guest raised an unexpected exception 0D (error 0000) at 1FC0:')),
        ('guest exception: row 0 asks for a key before going back to DOS',
         shown.get(0, '').startswith('VBM98: stopped. Press any key')),
        ('-progress: the top right of the screen shows 1 entry, the exit code of the exception (3) and the phase',
         'E0001 X0003 PW' in shown.get(0, '')),
        ('guest exception: the bytes at CS:IP (CLTS, HLT, JMP) and the 3 before it (MOV AX,1234h) are in the log',
         any(l.startswith('VBM98: code at CS:IP: 0F 06 F4 EB FD') for l in flog) and
         any(l.startswith('VBM98: code before CS:IP:') and l.rstrip().endswith('B8 34 12') for l in flog)),
        ('guest exception: the registers are in the log and VBM98 returned to DOS',
         any(l.startswith('VBM98: guest CS:IP=1FC0:') for l in flog) and any('back to DOS' in l for l in flog)),
        ('guest exception: after the return, the screen ends with the report shown again and "back to DOS"',
         any(r.startswith('VBM98: back to DOS') for r in rows) and any(r.startswith('VBM98: last events') for r in rows)),
    ):
        print('%s %s' % ('ok  ' if c else 'FAIL', name))
        ok = ok and c
    print('画面の表示: %s' % ('通過' if ok else '失敗'))
    return ok


def test_isr(work):
    """ゲストが割り込みの処理の途中 (EOI を出す前) のまま離れたとき、割り込みコントローラを片付けて DOS に戻るか。
    試験用の IPL (tests/boot/isripl.S) は VSYNC 割り込みのハンドラに入ったまま回り続ける。-stopafter がタイマ割り込みで
    止めるので、IRQ2 (マスタの bit 2) が処理中のまま残る。止めずに離れる形は isr_abandoned"""
    with open(os.path.join(BUILT, 'ISRIPL.BIN'), 'rb') as f:
        img = bytearray(77 * 2 * 8 * 1024)
        img[0:1024] = f.read()
    with open(os.path.join(work, 'I.IMG'), 'wb') as f:
        f.write(img)
    out = os.path.join(work, 'ISR.OUT')
    if os.path.exists(out):
        os.remove(out)
    finished = dosenv.run_batch(['VBM98.EXE -fdd0 I.IMG -tick -stopafter 100 > ISR.OUT'], 180, core='normal')
    lines = imgtests.read_lines(work, 'ISR.OUT') or []
    for line in lines:
        if 'PIC master' in line or 'in service' in line or 'stopped after' in line or 'back to DOS' in line:
            print('  ' + line)
    ok = True
    for name, c in (
        ('batch finished', finished),
        ('the guest was left inside its VSYNC handler: the stop report shows IRQ2 in service (master ISR=04)',
         any('PIC master' in l and 'ISR=04,' in l for l in lines)),
        ('on the way back to DOS the interrupt controller is cleared (master 04 -> 00)',
         any('in service when the guest was left (master 04, slave 00); cleared, now 00 00' in l for l in lines)),
    ):
        print('%s %s' % ('ok  ' if c else 'FAIL', name))
        ok = ok and c
    ok = isr_abandoned(work) and ok
    print('処理中の割り込みの後始末: %s' % ('通過' if ok else '失敗'))
    return ok


def isr_abandoned(work):
    """割り込みの処理の途中で、ゲストが自分から先へ進まなくなる 3 つの形 (tests/boot/isripl.S)。どれも、残った割り込みを
    片付けないと、VBM98 かゲストがその先で待つ割り込みが来ない:
      VSYNC 割り込みの処理中に割り込み禁止で HLT する。VBM98 はメニューを開く。VSYNC 割り込みを待つ BIOS
      (tests/boot/vswait.S) の上では、画面を設定するところで止まる
      VSYNC 割り込みの処理中にリセットする。同じ BIOS の上で起動し直せて、2 回目の起動で VSYNC 割り込みが来る
      タイマ割り込みの処理中に例外で止まる。「何かキーを押す」の待ちに、実物のキー (AUTOTYPE) が届く。DOSBox-X だけ"""
    put_ipl(work, 'ISRHLT.BIN', 'IH.IMG')
    put_ipl(work, 'ISRRST.BIN', 'IR.IMG')
    put_ipl(work, 'ISRFLT.BIN', 'IF.IMG')
    shutil.copy2(os.path.join(BUILT, 'VSWAIT.COM'), os.path.join(work, 'VSWAIT.COM'))
    fresh(work, [t + e for t in ('IH', 'IR', 'IF') for e in ('.OUT', '.LOG', '.CNT')] + ['I0.CNT'])
    halted = dosenv.run_batch(['VSWAIT.COM', 'VSWAIT.COM R > I0.CNT',
                               'VBM98.EXE -fdd0 IH.IMG -menukeys 04,15 -log IH.LOG > IH.OUT', 'VSWAIT.COM R > IH.CNT'], 90, core='normal')
    reset = dosenv.run_batch(['VSWAIT.COM', 'VBM98.EXE -fdd0 IR.IMG -tick -stopafter 150 -peek 00600 -log IR.LOG > IR.OUT'], 90, core='normal')
    hlog = imgtests.read_lines(work, 'IH.LOG') or []
    rlog = imgtests.read_lines(work, 'IR.LOG') or []
    waits = [re.search(r'waits=([0-9A-F]{4})', '\n'.join(imgtests.read_lines(work, n) or [])) for n in ('I0.CNT', 'IH.CNT')]
    waits = [int(m.group(1), 16) if m else -1 for m in waits]
    mem = peek(rlog, 0x600) or peek(imgtests.read_lines(work, 'IR.OUT') or [], 0x600)
    count = mem[0] | mem[1] << 8 if mem else -1
    for l in hlog + rlog:
        if 'in service' in l or 'reset (' in l or 'VM menu' in l or 'stopped after' in l:
            print('  ' + l[:150])
    print('  VSYNC interrupts after the reset: %d; the host BIOS waited %d times around the halted guest' % (count, waits[1] - waits[0]))
    checks = [
        ('halted inside the VSYNC handler: the VM menu opened, answered and went back to DOS',
         halted and any('exit from the VM menu (guest halted)' in l for l in hlog)),
        ('halted inside the VSYNC handler: IRQ2 was cleared before the menu',
         any('the VM menu was opened with interrupts still in service (master 04, slave 00); cleared' in l for l in hlog)),
        ('halted inside the VSYNC handler: the host BIOS did wait for the VSYNC interrupt', waits[0] >= 0 and waits[1] > waits[0]),
        ('reset inside the VSYNC handler: the guest started again and ran to -stopafter',
         reset and sum('reset (guest)' in l for l in rlog) == 1 and any('stopped after 150' in l for l in rlog)),
        ('reset inside the VSYNC handler: IRQ2 was cleared by the reset',
         any('the guest was reset with interrupts still in service (master 04, slave 00); cleared' in l for l in rlog)),
        ('reset inside the VSYNC handler: VSYNC interrupts come after it (50 or more)', count >= 50),
    ]
    if dosenv.name() == 'dosboxx':
        fault = dosenv.run_batch(['AUTOTYPE -w 6 -p 2 esc esc esc', 'VBM98.EXE -fdd0 IF.IMG -log IF.LOG'], 60, core='normal')
        flog = imgtests.read_lines(work, 'IF.LOG') or []
        for l in flog:
            if 'exception' in l or 'PIC master' in l or 'in service' in l:
                print('  ' + l[:150])
        checks += [
            ('exception inside the timer handler: the report shows IRQ0 in service (master ISR=01)',
             any('PIC master' in l and 'ISR=01,' in l for l in flog)),
            ('exception inside the timer handler: a real key answers "press any key"', fault and any('back to DOS' in l for l in flog)),
        ]
    return report(checks)


def test_cpu(work):
    """ホストの CPU の世代で振る舞いを変える箇所 (design.md §14)。DOSBox-X の cputype を 386 (CPUID なし)、486 (TSC なし)、
    pentium (ファミリ 5、TSC あり)、ppro_slow (ファミリ 6) にして、本体の起動時の判定と、ゲストの実行中だけ CR4 の TSD が
    立つこと、-v30 off では CR4 に触らないことを見る。pentium ではモニタ核の試験も走らせ、CR4 が戻ることを見る
    (cr4 の項目)。TSD で RDTSC が例外になることは DOSBox-X が再現しないので見ない。試験用の IPL は isr と同じ
    (VSYNC 割り込みのハンドラの中で回り続け、-stopafter で止まる)。DOSBox-X だけ (NP21/W は CR4 に TSD を書くと止まる)"""
    if dosenv.name() != 'dosboxx':
        print('CPU の世代: DOSBox-X でだけ走らせる (CPU の世代を選べるのは DOSBox-X)')
        return True
    with open(os.path.join(BUILT, 'ISRIPL.BIN'), 'rb') as f:
        img = bytearray(77 * 2 * 8 * 1024)
        img[0:1024] = f.read()
    with open(os.path.join(work, 'C.IMG'), 'wb') as f:
        f.write(img)
    shutil.copy2(os.path.join(BUILT, 'MONPROBE.EXE'), os.path.join(work, 'MONPROBE.EXE'))
    run = 'VBM98.EXE -fdd0 C.IMG -tick -stopafter 50'
    plan = (('386', [run + ' > CPU3.OUT']),
            ('486', [run + ' > CPU4.OUT']),
            ('pentium', ['MONPROBE.EXE > CPUMON.OUT', run + ' > CPU5.OUT', run + ' -v30 off > CPU5OFF.OUT']),
            ('ppro_slow', [run + ' > CPU6.OUT', run + ' -v30 off > CPU6OFF.OUT']))
    finished = True
    for cputype, cmds in plan:
        for c in cmds:
            out = os.path.join(work, c.split('> ')[1])
            if os.path.exists(out):
                os.remove(out)
        finished = dosenv.run_batch(cmds, 180, core='normal', cputype=cputype) and finished
    out = {}
    for name in ('CPU3', 'CPU4', 'CPU5', 'CPU5OFF', 'CPU6', 'CPU6OFF', 'CPUMON'):
        out[name] = imgtests.read_lines(work, name + '.OUT') or []

    def cpu_line(name):
        return next((l for l in out[name] if l.startswith('VBM98: CPU:')), '')

    def cr4(name):
        """終了時の報告の 'CR4 <入る前> before entering, <実行中> while the guest runs' の 2 つの値。なければ None"""
        for l in out[name]:
            m = re.search(r'CR4 ([0-9A-F]{8}) before entering, ([0-9A-F]{8}) while the guest runs', l)
            if m:
                return int(m.group(1), 16), int(m.group(2), 16)
        return None

    def stopped(name):
        return any('stopped after' in l for l in out[name])

    warn = 'TEST1/CLR1/SET1/NOT1 with an immediate bit number'
    for name in ('CPU3', 'CPU4', 'CPU5', 'CPU5OFF', 'CPU6', 'CPU6OFF'):
        print('  %s: %s' % (name, cpu_line(name)))
        print('  %s: CR4 %s' % (name, cr4(name)))
    mon = [l for l in out['CPUMON'] if 'cr4' in l]
    for l in mon:
        print('  ' + l)
    c5, c6 = cr4('CPU5'), cr4('CPU6')
    ok = True
    for name, c in (
        ('batches finished', finished),
        ('the guest ran on each CPU (stopped by -stopafter)', all(stopped(n) for n in ('CPU3', 'CPU4', 'CPU5', 'CPU5OFF', 'CPU6', 'CPU6OFF'))),
        ('386: no CPUID, CR4 left alone', cpu_line('CPU3') == 'VBM98: CPU: no CPUID' and cr4('CPU3') is None),
        ('486: family 4 without TSC, CR4 left alone', cpu_line('CPU4') == 'VBM98: CPU: family 4, no TSC' and cr4('CPU4') is None),
        ('pentium: family 5 with TSC, TSD is set while the guest runs',
         cpu_line('CPU5') == 'VBM98: CPU: family 5, TSC; CR4.TSD is set while the guest runs'
         and c5 is not None and not (c5[0] & 4) and c5[1] == c5[0] | 4),
        ('pentium, -v30 off: CR4 left alone',
         cpu_line('CPU5OFF') == 'VBM98: CPU: family 5, TSC; CR4 is left alone (-v30 off)' and cr4('CPU5OFF') is None),
        ('pentium: no warning about 0F 18-1F', not any(warn in l for l in out['CPU5'])),
        ('ppro_slow: family 6, TSD is set and the warning about 0F 18-1F is shown',
         cpu_line('CPU6') == 'VBM98: CPU: family 6, TSC; CR4.TSD is set while the guest runs'
         and c6 is not None and c6[1] == c6[0] | 4 and any(warn in l for l in out['CPU6'])),
        ('ppro_slow, -v30 off: no warning, CR4 left alone',
         not any(warn in l for l in out['CPU6OFF']) and cr4('CPU6OFF') is None),
        ('monitor core on pentium: the cr4 checks ran and passed',
         len([l for l in mon if l.startswith('ok   cr4:')]) == 4 and not any(l.startswith('FAIL') for l in out['CPUMON'])
         and out['CPUMON'][-1:] and out['CPUMON'][-1].startswith('END 0 ')),
    ):
        print('%s %s' % ('ok  ' if c else 'FAIL', name))
        ok = ok and bool(c)
    print('CPU の世代: %s' % ('通過' if ok else '失敗'))
    return ok


def test_menu(work):
    """VM メニュー: -menuat で開き、開発用のキー列で「3 (スクリーンショット)、ESC (知らせを閉じる)、ESC (閉じる)」を
    押したことにする。撮れた PNG にはメニューではなく IPL の画面が写り (開く前の画面を戻してから撮る)、
    ゲストが再開して -stopafter で止まることを見る"""
    with open(os.path.join(BUILT, 'SHOTIPL.BIN'), 'rb') as f:
        ipl = f.read()
    img = bytearray(77 * 2 * 8 * 1024)
    img[0:1024] = ipl
    with open(os.path.join(work, 'M.IMG'), 'wb') as f:
        f.write(img)
    # KAC (コードアクセス) モードを ON にしたまま待つ IPL (SHOTKAC.BIN)。メニューの間だけ OFF にすることを、ログの行で見る
    # (描かれ方そのものは自動試験では見えない。手作業で NP21/W の窓を撮って確かめた。design.md §12)
    with open(os.path.join(BUILT, 'SHOTKAC.BIN'), 'rb') as f:
        imgk = bytearray(77 * 2 * 8 * 1024)
        imgk[0:1024] = f.read()
    with open(os.path.join(work, 'K.IMG'), 'wb') as f:
        f.write(imgk)
    # 画面を 20 行にして待つ IPL (tests/boot/textipl.S)。TEXT20.BIN は BIOS で、TEXT20D.BIN はポートに直接書いて 20 行にする。
    # メニューは 25 行で描いて、閉じるときにゲストの行数へ戻す (design.md §9)。戻すための材料 (ゲストのワークエリアの
    # モードと、ポートへの書き込みの写し) がそろっていることを、ログの行で見る。戻ったあとの絵は自動試験では見えない
    for binname, imgname in (('TEXT20.BIN', 'T.IMG'), ('TEXT20D.BIN', 'TD.IMG')):
        with open(os.path.join(BUILT, binname), 'rb') as f:
            imgt = bytearray(77 * 2 * 8 * 1024)
            imgt[0:1024] = f.read()
        with open(os.path.join(work, imgname), 'wb') as f:
            f.write(imgt)
    for name in ('MENU.OUT', 'M001G.PNG', 'M001T.PNG', 'M.LOG', 'MENUK.OUT', 'K.LOG', 'MENUT.OUT', 'T.LOG', 'MENUTD.OUT', 'TD.LOG'):
        if os.path.exists(os.path.join(work, name)):
            os.remove(os.path.join(work, name))
    # -log の心拍 (1 秒 = 100 刻み) は、150 刻みで止める前に 1 回入る
    finished = dosenv.run_batch(['VBM98.EXE -fdd0 M.IMG -tick -menuat 50 -menukeys 03,00,00 -stopafter 150 -log M.LOG,1 > MENU.OUT',
                                 'VBM98.EXE -fdd0 K.IMG -tick -menuat 50 -menukeys 00 -stopafter 100 -log K.LOG > MENUK.OUT',
                                 'VBM98.EXE -fdd0 T.IMG -tick -menuat 50 -menukeys 00 -stopafter 100 -log T.LOG > MENUT.OUT',
                                 'VBM98.EXE -fdd0 TD.IMG -tick -menuat 50 -menukeys 00 -stopafter 100 -log TD.LOG > MENUTD.OUT'],
                                360, core='normal')
    lines = imgtests.read_lines(work, 'MENU.OUT') or []
    for line in lines:
        print('  ' + line)
    loglines = imgtests.read_lines(work, 'M.LOG') or []
    klog = imgtests.read_lines(work, 'K.LOG') or []
    tlog = imgtests.read_lines(work, 'T.LOG') or []
    tdlog = imgtests.read_lines(work, 'TD.LOG') or []
    tnote = [l for l in tlog if 'VM menu: guest CRT mode' in l]
    tdnote = [l for l in tdlog if 'VM menu: guest CRT mode' in l]
    g = read_png4(os.path.join(work, 'M001G.PNG'))
    t = read_png4(os.path.join(work, 'M001T.PNG'))

    def cell(rows, r, c):
        return {rows[y][x] for y in range(r * 16, r * 16 + 16) for x in range(c * 8, c * 8 + 8)} - {8}

    checks = (
        ('batch finished', finished),
        ('guest resumed after the menu and was stopped by -stopafter', any('stopped after 150' in l for l in lines)),
        ('screenshot taken from the menu: two PNG files', g is not None and t is not None),
        ('graphics: the IPL colour bars are in the shot', g is not None and all(g['rows'][y][x] == 1 for x in range(8) for y in range(20, 40))),
        ('text: the IPL text (white "V") is in the shot, not the menu', t is not None and cell(t['rows'], 0, 0) == {7}),
        ('text: where the menu frame was drawn is transparent (screen restored before shooting)',
         t is not None and cell(t['rows'], 6, 18) == set() and cell(t['rows'], 9, 22) == set()),
        ('-log heartbeat: a tick line with the guest CS:IP and the stop dump reached the log',
         any(l.startswith('VBM98: tick: CS:IP=') for l in loglines) and any('stopped after 150' in l for l in loglines)),
        ('the log records that the VM menu was opened by the hotkey path and the guest resumed',
         any('VM menu (hotkey): resumed' in l for l in loglines)),
        # 終了時のドライブごとの行 (写しを持っていたかと、ファイルを読んだ回数) は、ログにだけ出る
        ('the stop dump is written to the log at the end, in one piece: every console line from the stop on is in the log',
         bool(lines) and any('stopped after 150' in l for l in lines) and
         [l for l in lines[next(i for i, l in enumerate(lines) if 'stopped after 150' in l):] if 'tvram row' not in l] ==
         [l for l in loglines[next((i for i, l in enumerate(loglines) if 'stopped after 150' in l), len(loglines)):]
          if 'tvram row' not in l and not l.endswith(' file reads')]),
        ('guest with the code access mode (port 68h) on: the menu turned it off for its stay, and the guest resumed and stopped',
         any('code access mode (port 68h) on; turned off' in l for l in klog) and any('stopped after 100' in l for l in klog)),
        ('guest that leaves the code access mode alone: no such note', not any('code access mode' in l for l in loglines)),
        ('guest that set 20 lines through the BIOS: the menu saw the mode in the guest work area (low digit 5), and the guest resumed and stopped',
         len(tnote) == 1 and tnote[0].split('guest CRT mode ')[1][1:2] == '5' and any('stopped after 100' in l for l in tlog)),
        ('guest that set 20 lines through the ports: the monitor kept what it wrote to the CRTC and the text GDC (CSRFORM, PITCH, PRAM)',
         len(tdnote) == 1 and tdnote[0].split('guest CRT mode ')[1][1:2] == '4' and
         '; CRTC 1E 11 10 -- -- --; CSRFORM 13 00 9B; PITCH 50; PRAM 00 00 00 19' + ' --' * 12 + '.' in tdnote[0] and
         any('stopped after 100' in l for l in tdlog)),
        ('guest in the power-on text mode that wrote none of those ports: no such note',
         not any('VM menu: guest CRT mode' in l for l in loglines)),
    )
    ok = True
    for name, c in checks:
        print('%s %s' % ('ok  ' if c else 'FAIL', name))
        ok = ok and c
    print('VM メニュー: %s' % ('通過' if ok else '失敗'))
    return ok


def test_vsync(work):
    """VM メニューを開いて閉じたあとも、ゲストに VSYNC 割り込み (IRQ2) が来続けるか。この割り込みはポート 64h に書くたびに
    1 回だけ来る。実機の BIOS は画面を設定するときにそれを 1 回使うので (design.md §12)、メニューの出し入れでゲストの許可が
    失われる。エミュレータの内蔵の BIOS は使わないので、同じ形で待つ常駐プログラム (tests/boot/vswait.S) を先に入れる。
    待った回数を実行のたびに読み、メニューの出し入れが本当に割り込みを使ったことを確かめる (使っていなければ、この試験は
    何も見ていない)。1 回しか許可しないゲストには、メニューのあとも余計な割り込みが届かないことを見る。常駐プログラムを
    入れる前の実行 (VSL) は、割り込みを使わない BIOS の上で、要求が上がったまま届いていないときにメニューを出し入れする"""
    for binname, imgname in (('VSYNCIPL.BIN', 'VS.IMG'), ('VSYNC1.BIN', 'VS1.IMG'), ('VSYNCL.BIN', 'VSL.IMG')):
        with open(os.path.join(BUILT, binname), 'rb') as f:
            img = bytearray(77 * 2 * 8 * 1024)
            img[0:1024] = f.read()
        with open(os.path.join(work, imgname), 'wb') as f:
            f.write(img)
    shutil.copy2(os.path.join(BUILT, 'VSWAIT.COM'), os.path.join(work, 'VSWAIT.COM'))
    # 許可し続けるゲスト (VS.IMG) は最後にする。止まったときに残した許可が、次に走るゲストに 1 回届くことがあるため
    # (DOSBox-X。割り込みコントローラの要求は、DOS に戻っても残る)
    runs = (('VSL', 'VSL.IMG', '-menuat 50 -menukeys 00 -feedkeys 1D '), ('VS1N', 'VS1.IMG', ''), ('VS1M', 'VS1.IMG', '-menuat 50 -menukeys 00 '),
            ('VSN', 'VS.IMG', ''), ('VSM', 'VS.IMG', '-menuat 50 -menukeys 00 '))
    for name in [tag + ext for tag, _, _ in runs for ext in ('.OUT', '.LOG', '.CNT')] + ['VS0.CNT']:
        if os.path.exists(os.path.join(work, name)):
            os.remove(os.path.join(work, name))
    cmds = []
    for tag, img, opt in runs:
        if tag == 'VS1N':
            cmds += ['VSWAIT.COM', 'VSWAIT.COM R > VS0.CNT']
        cmds.append('VBM98.EXE -fdd0 %s -tick %s-stopafter 150 -peek 00600 -log %s.LOG > %s.OUT' % (img, opt, tag, tag))
        cmds.append('VSWAIT.COM R > %s.CNT' % tag)
    finished = dosenv.run_batch(cmds, 120, core='normal')
    seen, waited, stopped, menu = {}, {}, {}, {}
    before = None
    for tag in ['VSL', 'VS0'] + [r[0] for r in runs[1:]]:
        m = re.search(r'VSWAIT waits=([0-9A-F]{4})', '\n'.join(imgtests.read_lines(work, tag + '.CNT') or []))
        now = int(m.group(1), 16) if m else None
        waited[tag] = now - before if now is not None and before is not None else -1
        before = now
    for tag, _, _ in runs:
        out = '\n'.join(imgtests.read_lines(work, tag + '.OUT') or [])
        m = re.search(r'guest 00600: ([0-9A-F]{2}) ([0-9A-F]{2})', out)
        seen[tag] = int(m.group(2) + m.group(1), 16) if m else -1
        stopped[tag] = 'stopped after 150' in out
        menu[tag] = any('VM menu (hotkey): resumed' in l for l in imgtests.read_lines(work, tag + '.LOG') or [])
        print('  (%s) %d VSYNC interrupts reached the guest; the host BIOS %s; menu %s'
              % (tag, seen[tag], 'waited %d times' % waited[tag] if waited[tag] >= 0 else 'does not wait',
                 'opened and closed' if menu[tag] else 'not opened'))
    before_tsr = any('not resident' in l for l in imgtests.read_lines(work, 'VSL.CNT') or [])
    checks = (
        ('batch finished', finished),
        ('all the guests ran to -stopafter', all(stopped.values())),
        ('the menu was opened and closed only in the runs that asked for it',
         menu == {'VSL': True, 'VSN': False, 'VSM': True, 'VS1N': False, 'VS1M': True}),
        ('VSL ran before the program that uses up the interrupt was installed', before_tsr),
        ('opening and closing the menu used up VSYNC interrupts in the host BIOS (2 more waits than without it)',
         waited['VSN'] > 0 and waited['VSM'] == waited['VSN'] + 2 and waited['VS1M'] == waited['VS1N'] + 2),
        ('without the menu the interrupt comes about 56 times a second (60 or more in 1.5 seconds)', seen['VSN'] >= 60),
        ('after the menu it keeps coming (at most 10 fewer)', seen['VSM'] >= max(seen['VSN'] - 10, 50)),
        ('guest that allowed it once: exactly one, with or without the menu', seen['VS1N'] == 1 and seen['VS1M'] == 1),
        ('guest that allowed it once and opened IRQ2 right after the menu, with the request already raised: exactly one', seen['VSL'] == 1),
    )
    ok = True
    for name, c in checks:
        print('%s %s' % ('ok  ' if c else 'FAIL', name))
        ok = ok and c
    ok = vsync_in_service(work) and ok
    print('メニューのあとの VSYNC 割り込み: %s' % ('通過' if ok else '失敗'))
    return ok


def vsync_in_service(work):
    """VSYNC 割り込みの処理中にメニューを開くとき。処理中のままだと、VSYNC 割り込みを待つ BIOS が画面を設定するところで
    止まる (次の割り込みが同じ優先順位なので届かない)。ゲストのハンドラが EOI を出すまで待ってから開くかを見る。
    ゲスト (VSYNCH.BIN) は、ハンドラの中に VSYNC 1 回ぶん居座る。-tick を付けない -menuat は、割り込みをゲストへ渡した
    直後にメニューを開こうとするので、必ず処理中に当たる。ゲストはハンドラの
    終わりで 8259 の ISR を読む。処理中の割り込みを先に片付けてしまうか、待つ間にモニタが読み出しの対象を変えて
    しまうと、IRQ2 だけが処理中、という値にならない (BADISR)。メニューを開いた時点はハンドラの終わりの割り込み禁止の中なので、離した
    符号 (修飾キーと GRPH) があとで届くことも見る"""
    put_ipl(work, 'VSYNCH.BIN', 'VSH.IMG')
    tags = ('VSHN', 'VSHM')
    fresh(work, [t + e for t in tags for e in ('.OUT', '.LOG', '.CNT')] + ['VSH0.CNT'])
    cmds = ['VSWAIT.COM', 'VSWAIT.COM R > VSH0.CNT']
    for tag, opt in zip(tags, ('', '-menuat 50 -menukeys 00 ')):
        cmds += ['VBM98.EXE -fdd0 VSH.IMG %s-stopafter 150 -peek 00600 -log %s.LOG > %s.OUT' % (opt, tag, tag), 'VSWAIT.COM R > %s.CNT' % tag]
    finished = dosenv.run_batch(cmds, 90, core='normal')
    waits, got, log = [], {}, {}
    for name in ('VSH0', ) + tags:
        m = re.search(r'waits=([0-9A-F]{4})', '\n'.join(imgtests.read_lines(work, name + '.CNT') or []))
        waits.append(int(m.group(1), 16) if m else -1)
    for tag in tags:
        log[tag] = imgtests.read_lines(work, tag + '.LOG') or []
        got[tag] = peek(log[tag] + (imgtests.read_lines(work, tag + '.OUT') or []), 0x600) or [0] * 16
        g = got[tag]
        print('  (%s) VSYNC interrupts %d, wrong ISR %d, keys %d: %s' % (tag, g[0] | g[1] << 8, g[3], g[2],
                                                                        ' '.join('%02X' % c for c in g[8:8 + min(g[2], 8)])))
        for l in log[tag]:
            if 'in service' in l or 'VM menu' in l:
                print('  ' + l[:150])
    return report((
        ('inside the VSYNC handler: batch finished, and both guests ran to -stopafter',
         finished and all(any('stopped after 150' in l for l in log[t]) for t in tags)),
        ('inside the VSYNC handler: the menu waited for the end of the handler, then opened and closed',
         any('the VM menu was opened after waiting for the interrupt handlers of the guest (in service: master 04, slave 00)' in l for l in log['VSHM']) and
         any('VM menu (hotkey): resumed' in l for l in log['VSHM'])),
        ('inside the VSYNC handler: the menu used up VSYNC interrupts in the host BIOS (2 more waits than without it)',
         waits[0] >= 0 and waits[2] - waits[1] == waits[1] - waits[0] + 2),
        ('inside the VSYNC handler: nearly all the 150 interrupts are VSYNC (140 or more), with or without the menu',
         all(got[t][0] | got[t][1] << 8 >= 140 for t in tags)),
        ('inside the VSYNC handler: at its end the guest always read IRQ2, and only it, in service', all(got[t][3] == 0 for t in tags)),
        ('inside the VSYNC handler: the break codes of CTRL and GRPH reached the guest after the menu',
         got['VSHN'][2] == 0 and got['VSHM'][2] == 2 and got['VSHM'][8:10] == [0xF4, 0xF3]),
    ))


def test_page0(work):
    """BIOS がゲストの BIOS のワークエリアを読み書きするか。試験用の IPL (tests/boot/page0ipl.S) は、ワークエリアに書いた値を
    INT 18h で尋ね (読む側)、開発用の -feedkeys で渡させたキーの結果を自分で読んで (書く側: キーボード割り込みのハンドラ)、
    記録して止まる。キーボード割り込みの結果を物理番地に書く BIOS (NP21/W の内蔵 BIOS) では、ゲストの 0 番ページが
    実メモリの 0 番ページに置かれていないと、書く側の結果がゲストに見えない (design.md §3)。
    入れ替えを外した版 (-nopage0) も走らせて、結果を参考として出す (NP21/W では書く側が 00 になる。この試験が
    見分けていることの確認)"""
    with open(os.path.join(BUILT, 'PAGE0IPL.BIN'), 'rb') as f:
        img = bytearray(77 * 2 * 8 * 1024)
        img[0:1024] = f.read()
    with open(os.path.join(work, 'P0.IMG'), 'wb') as f:
        f.write(img)
    for name in ('P0.OUT', 'P0.LOG', 'P0N.OUT', 'P0N.LOG'):
        if os.path.exists(os.path.join(work, name)):
            os.remove(os.path.join(work, name))
    # 止まるとメニューが開くので、開発用のキー列で「4 (終了)、Y」と答える。止まった所の様子 (-peek を含む) はログに残る
    finished = dosenv.run_batch(['VBM98.EXE -fdd0 P0.IMG -feedkeys 1D -peek 00600 -menukeys 04,15 -log P0.LOG > P0.OUT',
                                 'VBM98.EXE -fdd0 P0.IMG -feedkeys 1D -nopage0 -peek 00600 -menukeys 04,15 -log P0N.LOG > P0N.OUT'],
                                180, core='normal')
    log = imgtests.read_lines(work, 'P0.LOG') or []
    rec = [l for l in log if l.startswith('VBM98: guest 00600: ')]
    got = rec[0].split(': ')[2].split() if rec else []
    for l in rec:
        print('  ' + l)
    for l in imgtests.read_lines(work, 'P0N.LOG') or []:
        if l.startswith('VBM98: guest 00600: '):
            print('  (-nopage0) ' + l)
    checks = (
        ('batch finished', finished),
        ('read side: INT 18h answered from what the guest had put in its own work area (key 1E73h, table 5Ah, shift 15h)',
         got[0:5] == ['73', '1E', '01', '5A', '15']),
        ('write side: the key passed to the keyboard interrupt handler shows up in the key table the guest reads (052Dh = 20h)',
         got[5:6] == ['20']),
    )
    ok = True
    for name, c in checks:
        print('%s %s' % ('ok  ' if c else 'FAIL', name))
        ok = ok and c
    print('ゲストの 0 番ページ: %s' % ('通過' if ok else '失敗'))
    return ok


def test_wrap(work):
    """ゲストの番地が 1MB で折り返すか (design.md §3)。PC-9801VM の V30 には A20 が無く、FFFF:0010 以上は 0000:0000 からに
    当たる。試験用の IPL (tests/boot/wrapipl.S) は、0 番ページと 8 番ページに置いた印を FFFF 側から読み、読めたページ
    だけ FFFF 側から書いて 0000 側で読み返す。0 番ページはゲストが動いている間だけ実メモリの 0 番ページに置くので、
    置かない版 (-nopage0) でも同じ結果になることを見る。印は 0 でない値なので、何も読めない (0 が返る) 場合と見分けられる"""
    with open(os.path.join(BUILT, 'WRAPIPL.BIN'), 'rb') as f:
        img = bytearray(77 * 2 * 8 * 1024)
        img[0:1024] = f.read()
    with open(os.path.join(work, 'WR.IMG'), 'wb') as f:
        f.write(img)
    for name in ('WR.OUT', 'WR.LOG', 'WRN.OUT', 'WRN.LOG'):
        if os.path.exists(os.path.join(work, name)):
            os.remove(os.path.join(work, name))
    # 止まるとメニューが開くので、開発用のキー列で「4 (終了)、Y」と答える。止まった所の様子 (-peek を含む) はログに残る
    finished = dosenv.run_batch(['VBM98.EXE -fdd0 WR.IMG -peek 00600 -menukeys 04,15 -log WR.LOG > WR.OUT',
                                 'VBM98.EXE -fdd0 WR.IMG -nopage0 -peek 00600 -menukeys 04,15 -log WRN.LOG > WRN.OUT'],
                                180, core='normal')
    checks = [('batch finished', finished)]
    for logname, label in (('WR.LOG', ''), ('WRN.LOG', ' (-nopage0)')):
        rec = [l for l in imgtests.read_lines(work, logname) or [] if l.startswith('VBM98: guest 00600: ')]
        got = rec[0].split(': ')[2].split() if rec else []
        for l in rec:
            print('  %s%s' % (l, label))
        checks += [
            ('read FFFF:0710 gives what was put at 0000:0700 (page 0)%s' % label, got[0:4] == ['A5', '5A', 'C3', '3C']),
            ('read FFFF:8010 gives what was put at 0000:8000 (page 8)%s' % label, got[4:8] == ['11', '22', '33', '44']),
            ('write FFFF:0714 lands at 0000:0704%s' % label, got[8:9] == ['96']),
            ('write FFFF:8014 lands at 0000:8004%s' % label, got[9:10] == ['69']),
        ]
    ok = True
    for name, c in checks:
        print('%s %s' % ('ok  ' if c else 'FAIL', name))
        ok = ok and c
    print('1MB の折り返し: %s' % ('通過' if ok else '失敗'))
    return ok


def test_kdefer(work):
    """ゲストが割り込み禁止のままホスト世界へ行き、そのあとホスト世界へ戻らないとき、その間に控えたキーがあとで届くか。
    試験用の IPL (tests/boot/deferipl.S) は、割り込み禁止のまま INT 1Bh を 1 回呼んだあと、VSYNC 割り込みを受けながら
    HLT で待つだけ。開発用の -feedkeys のキーは最初の機会には渡せないので、ゲストへ渡す割り込みのハンドラが戻った所で
    渡す仕組み (design.md §7) が働かなければ届かず、止まらない (時間切れになる)"""
    with open(os.path.join(BUILT, 'DEFERIPL.BIN'), 'rb') as f:
        img = bytearray(77 * 2 * 8 * 1024)
        img[0:1024] = f.read()
    with open(os.path.join(work, 'KD.IMG'), 'wb') as f:
        f.write(img)
    for name in ('KD.OUT', 'KD.LOG'):
        if os.path.exists(os.path.join(work, name)):
            os.remove(os.path.join(work, name))
    # 止まるとメニューが開くので、開発用のキー列で「4 (終了)、Y」と答える。止まった所の様子 (-peek を含む) はログに残る
    finished = dosenv.run_batch(['VBM98.EXE -fdd0 KD.IMG -feedkeys 1D,9D -peek 00600 -menukeys 04,15 -log KD.LOG > KD.OUT'],
                                60, core='normal')
    log = imgtests.read_lines(work, 'KD.LOG') or []
    for line in log:
        if 'guest 00600' in line or 'keys taken' in line or 'halted' in line:
            print('  ' + line)
    checks = (
        ('batch finished: the keys reached the guest although it never returned to the host world', finished),
        ('the guest received both codes in order (1Dh, 9Dh)', any(l.startswith('VBM98: guest 00600: 02 1D 9D') for l in log)),
    )
    ok = True
    for name, c in checks:
        print('%s %s' % ('ok  ' if c else 'FAIL', name))
        ok = ok and c
    print('渡せなかったキー: %s' % ('通過' if ok else '失敗'))
    return ok


def test_hotmod(work):
    """-hotkey で選んだ修飾キーだけがホットキーになるか。開発用の -feedkeys で、修飾キー + GRPH + DEL を押して離す
    6 つのスキャンコードを渡す。ホスト世界で控えたキーと同じ道 (vbm98.c の feed_keys → vbm_r0.c の kbd_note) を通り、
    ホットキーと判定したものはゲストへ渡さずに数える (ゲストが止まったときのログの keys taken の行)。どの組み合わせでも
    6 つは必ずどちらかに数えられるので、0 件のときの値 (届いていない) は期待値と違う。試験用の IPL は page0 と同じもの
    (キーを 1 つ受けて止まる)。実物のキーで SHIFT + GRPH を押す試験は無い (tests/np2win.py の説明)"""
    with open(os.path.join(BUILT, 'PAGE0IPL.BIN'), 'rb') as f:
        img = bytearray(77 * 2 * 8 * 1024)
        img[0:1024] = f.read()
    with open(os.path.join(work, 'HM.IMG'), 'wb') as f:
        f.write(img)
    shift_del, ctrl_del = '70,73,39,B9,F3,F0', '74,73,39,B9,F3,F4'
    runs = (('HM1', '-hotkey shift -feedkeys ' + shift_del), ('HM2', '-feedkeys ' + shift_del),
            ('HM3', '-hotkey SHIFT -feedkeys ' + ctrl_del), ('HM4', '-hotkey ctrl -feedkeys ' + ctrl_del))
    for tag, _ in runs + (('HM5', ''),):
        for ext in ('.OUT', '.LOG'):
            if os.path.exists(os.path.join(work, tag + ext)):
                os.remove(os.path.join(work, tag + ext))
    cmds = ['VBM98.EXE -fdd0 HM.IMG %s -menukeys 04,15 -log %s.LOG > %s.OUT' % (opt, tag, tag) for tag, opt in runs]
    cmds.append('VBM98.EXE -fdd0 HM.IMG -hotkey alt > HM5.OUT')
    finished = dosenv.run_batch(cmds, 240, core='normal')
    taken = {}
    for tag, _ in runs:
        log = imgtests.read_lines(work, tag + '.LOG') or []
        line = [l for l in log if 'keys taken in the host world' in l]
        head = [l for l in log if l.startswith('VBM98: hotkeys:')]
        for l in head[:1] + line[:1]:
            print('  (%s) %s' % (tag, l))
        taken[tag] = (line[0] if line else '', head[0] if head else '')
    bad = imgtests.read_lines(work, 'HM5.OUT') or []
    for l in bad:
        print('  (HM5) ' + l)

    def counted(tag, passed, hot):
        return '%u passed to the guest, 0 dropped (queue full), %u hotkeys ignored' % (passed, hot) in taken[tag][0]

    checks = (
        ('batch finished', finished),
        ('-hotkey shift: SHIFT + GRPH + DEL is a hotkey (5 passed, 1 hotkey)', counted('HM1', 5, 1)),
        ('-hotkey shift: the startup line names SHIFT', 'SHIFT+GRPH+HELP' in taken['HM1'][1]),
        ('default: SHIFT + GRPH + DEL goes to the guest (6 passed, 0 hotkeys)', counted('HM2', 6, 0)),
        ('default: the startup line names CTRL', 'CTRL+GRPH+HELP' in taken['HM2'][1]),
        ('-hotkey SHIFT (upper case): CTRL + GRPH + DEL goes to the guest', counted('HM3', 6, 0)),
        ('-hotkey ctrl: CTRL + GRPH + DEL is a hotkey', counted('HM4', 5, 1)),
        ('-hotkey alt is refused before starting', any('bad argument: -hotkey' in l for l in bad)
         and not any('VBM98: hotkeys:' in l for l in bad)),
    )
    ok = True
    for name, c in checks:
        print('%s %s' % ('ok  ' if c else 'FAIL', name))
        ok = ok and c
    print('ホットキーの修飾キー: %s' % ('通過' if ok else '失敗'))
    return ok


def test_keys(work):
    """ホスト世界にいる間に押されたキーがゲストに届くか。試験用の IPL (tests/boot/keyipl.S) は INT 1Bh でディスクを
    読み続けながら、キーボード割り込みで届いたスキャンコードを記録し、12 個で止まる。読み続ける間はほとんどの時間が
    ホスト世界なので、届かなければ止まらない (時間切れになる)。キーは DOSBox-X の AUTOTYPE で a〜f を送る
    (NP21/W には、ハードウェアの段でキーを送る手段がない)。
    DOSBox-X は AUTOTYPE でキーを送っている間に、まれに本体が内部で止まる (VBM98 を通さなくても起きる。
    design.md §12)。その回は時間切れで落ちるので、落ちたら走らせ直して見分ける"""
    if dosenv.name() != 'dosboxx':
        print('ホスト世界でのキー: DOSBox-X でだけ走らせる (キーの自動送出が要る)')
        return True
    with open(os.path.join(BUILT, 'KEYIPL.BIN'), 'rb') as f:
        img = bytearray(77 * 2 * 8 * 1024)
        img[0:1024] = f.read()
    with open(os.path.join(work, 'KEY.IMG'), 'wb') as f:
        f.write(img)
    for name in ('KEY.OUT', 'KEY.LOG'):
        if os.path.exists(os.path.join(work, name)):
            os.remove(os.path.join(work, name))
    # 止まるとメニューが開くので、開発用のキー列で「4 (終了)、Y」と答える。止まった所の様子 (-peek を含む) はログに残る
    finished = dosenv.run_batch(['AUTOTYPE -w 3 -p 0.3 a b c d e f',
                                 'VBM98.EXE -fdd0 KEY.IMG -peek 00600 -menukeys 04,15 -log KEY.LOG > KEY.OUT'], 60, core='normal')
    log = imgtests.read_lines(work, 'KEY.LOG') or []
    for line in log:
        if 'guest 00600' in line or 'keys taken' in line or 'halted' in line:
            print('  ' + line)
    # a〜f の押す符号と離す符号 (PC-98 のスキャンコード)。先頭は IPL が数えた個数
    want = '0C 1D 9D 2D AD 2B AB 1F 9F 12 92 20 A0'
    taken = [l for l in log if 'keys taken in the host world:' in l]
    passed = int(taken[0].split('world:')[1].split()[0]) if taken else -1
    checks = (
        ('batch finished: the IPL saw all 12 key events and halted', finished),
        ('the guest received the make and break codes of a-f, in the order they were typed',
         any(l.startswith('VBM98: guest 00600: ' + want) for l in log)),
        ('some of them were typed while the host was serving INT 1Bh, and were passed on (the path under test was taken)',
         passed >= 1),
        ('none was dropped', bool(taken) and ' 0 dropped' in taken[0]),
    )
    ok = True
    for name, c in checks:
        print('%s %s' % ('ok  ' if c else 'FAIL', name))
        ok = ok and c
    ok = menu_real_keys(work) and ok
    print('ホスト世界でのキー: %s' % ('通過' if ok else '失敗'))
    return ok


def menu_real_keys(work):
    """VM メニューのキー待ちに、実物のキー (AUTOTYPE の ESC) で答える。ほかの試験は開発用のキー列 (-menukeys) で
    答えるので、ホストの BIOS がキーボード割り込みで受け取ったキーを待つ経路を通らない。届かなければメニューが
    閉じず、時間切れになる。ESC は間を置いて 3 回送る (1 回目がメニューを閉じる。残りはゲストか DOS が捨てる)。
    待っている間の様子がログに残ることも見る (design.md §19)"""
    with open(os.path.join(BUILT, 'SHOTIPL.BIN'), 'rb') as f:
        img = bytearray(77 * 2 * 8 * 1024)
        img[0:1024] = f.read()
    with open(os.path.join(work, 'KM.IMG'), 'wb') as f:
        f.write(img)
    for name in ('KM.OUT', 'KM.LOG'):
        if os.path.exists(os.path.join(work, name)):
            os.remove(os.path.join(work, name))
    finished = dosenv.run_batch(['AUTOTYPE -w 4 -p 2 esc esc esc',
                                 'VBM98.EXE -fdd0 KM.IMG -tick -menuat 50 -stopafter 150 -log KM.LOG > KM.OUT'], 60, core='normal')
    log = imgtests.read_lines(work, 'KM.LOG') or []
    for line in log:
        if 'key wait' in line or 'VM menu' in line or 'stopped after' in line:
            print('  ' + line[:150])
    checks = [
        ('VM menu, real keys: batch finished', finished),
        ('VM menu, real keys: the log has the state at the start of the key wait',
         any('key wait, 0 polls: PIC ' in l and 'INT 09h ' in l for l in log)),
        ('VM menu, real keys: the log has what the guest wrote to the keyboard ports and how the release wait ended',
         any('key wait: guest writes to port 43h: ' in l and 'Scancodes received: ' in l for l in log) and
         any('key wait: hotkey release wait: ' in l for l in log)),
        ('VM menu, real keys: ESC from the keyboard closed the menu', any('VM menu (hotkey): resumed' in l for l in log)),
        ('VM menu, real keys: the guest went on after the menu', any('stopped after 150' in l for l in log)),
    ]
    # 開発用の -kbdprobe: キーが来ないまま待ちが続くと、8251 のコマンドの書き直しと、BIOS によるキーボード
    # インタフェースの初期化を順に行う。両方が済んでから ESC を送り、そのあともキーが届くことを見る
    for name in ('KP.OUT', 'KP.LOG'):
        if os.path.exists(os.path.join(work, name)):
            os.remove(os.path.join(work, name))
    finished = dosenv.run_batch(['AUTOTYPE -w 20 -p 3 esc esc esc',
                                 'VBM98.EXE -fdd0 KM.IMG -tick -menuat 50 -stopafter 150 -kbdprobe -log KP.LOG > KP.OUT'],
                                90, core='normal')
    log = imgtests.read_lines(work, 'KP.LOG') or []
    for line in log:
        if 'kbdprobe' in line or 'arrived' in line or 'VM menu' in line:
            print('  ' + line[:150])
    wrote = [i for i, l in enumerate(log) if '-kbdprobe 1: wrote 36h, then 16h' in l]
    retry = [i for i, l in enumerate(log) if '-kbdprobe 2: wrote 14h, then 16h' in l]
    init = [i for i, l in enumerate(log) if '-kbdprobe 3: called INT 18h AH=03h' in l]
    got = [i for i, l in enumerate(log) if 'key wait: key 00' in l and 'arrived after' in l]
    checks += [
        ('VM menu, -kbdprobe: batch finished', finished),
        ('VM menu, -kbdprobe: the three steps ran, in order, before the key', bool(wrote and retry and init and got) and wrote[0] < retry[0] < init[0] < got[0]),
        ('VM menu, -kbdprobe: ESC still arrived after them and closed the menu',
         any('VM menu (hotkey): resumed' in l for l in log) and any('stopped after 150' in l for l in log)),
    ]
    ok = True
    for name, c in checks:
        print('%s %s' % ('ok  ' if c else 'FAIL', name))
        ok = ok and c
    return ok


def test_v86(work):
    """EMM386 (VCPI あり) を読み込んだ DOS で、仮想86モードにいることを検出し、VCPI 経由で切り替えて起動試験の IPL が
    動くか。見るのは起動試験の一部 (INT 1Bh の往復とリセット) と、VCPI を使った旨の表示"""
    if dosenv.name() != 'np21w':
        print('EMM 環境: NP21/W のスターターセット (FreeDOS の EMM386) でだけ走らせる')
        return True
    with open(os.path.join(BUILT, 'IPL.BIN'), 'rb') as f:
        ipl = f.read()
    pattern = bytes((i * 13 + 8) & 0xFF for i in range(1024))
    img = bytearray(77 * 2 * 8 * 1024)
    img[0:1024] = ipl
    img[1024:2048] = pattern
    with open(os.path.join(work, 'E.IMG'), 'wb') as f:
        f.write(img)
    out = os.path.join(work, 'V86.OUT')
    if os.path.exists(out):
        os.remove(out)
    finished = dosenv.run_batch(['MEM /C > V86.OUT', 'VBM98.EXE -fdd0 E.IMG -trace -menukeys 04,15 >> V86.OUT'],
                                180, core='normal', emm=True)
    lines = imgtests.read_lines(work, 'V86.OUT') or []
    for line in lines:
        print('  ' + line)
    with open(os.path.join(work, 'E.IMG'), 'rb') as f:
        rec = f.read()[2048:3072]
    want_sum = word_sum(pattern)
    checks = (
        ('batch finished', finished),
        ('EMM386 is loaded in that DOS', any('EMM386' in l for l in lines)),
        ('VBM98 detected the V86 monitor and found VCPI', any('V86 monitor (VCPI' in l for l in lines)),
        ('under the V86 monitor the real-mode state is not probed (no "real mode;" line)',
         not any('VBM98: real mode;' in l for l in lines)),
        ('guest halted and VBM98 returned to DOS', any('halted' in l for l in lines) and any('back to DOS' in l for l in lines)),
        ('IPL ran (after its own reset) and wrote itself to sector 3', rec[0x300:0x308] == b'VBM98IPL' and rec[0x31D] == 1),
        ('sector 2 contents arrived in the guest', int.from_bytes(rec[0x30A:0x30C], 'little') == want_sum),
    )
    ok = True
    for name, c in checks:
        print('%s %s' % ('ok  ' if c else 'FAIL', name))
        ok = ok and c
    print('EMM 環境: %s' % ('通過' if ok else '失敗'))
    return ok


def cad_sender(work, plan):
    """NP21/W の窓のメニューから CTRL + GRPH + DEL を送る関数と、その結果。plan は (ログのファイル名, 回数) の並びで、
    ログのファイルができてから 5 秒後に 1 回目、そのあとは 6 秒おきに送り、次の組へ進む"""
    import time
    import np2win
    sent = {'n': 0, 'error': None, 'log_at': None}

    def send(pid):
        try:
            hwnd = np2win.main_window(pid)
            if not hwnd:
                raise RuntimeError('NP21/W の窓が見つからない')
            ids = np2win.find_ids(hwnd, (np2win.CAD,))
            if np2win.CAD not in ids:
                raise RuntimeError('メニューの項目が見つからない: %s' % np2win.CAD)
            for log, times in plan:
                # HOSTDRV の上で DOS が開いているファイルは中身を読めないが、できたことは分かる
                end = time.monotonic() + (60 if sent['log_at'] else 170)
                while not os.path.exists(os.path.join(work, log)):
                    if time.monotonic() > end:
                        raise RuntimeError('ログのファイルができない: %s' % log)
                    time.sleep(0.5)
                sent['log_at'] = time.monotonic()
                time.sleep(5)
                for i in range(times):
                    np2win.ctrl_grph_del(hwnd, ids)
                    sent['n'] += 1
                    time.sleep(6)
        except Exception as e:      # 試験の項目として出す
            sent['error'] = str(e)

    return sent, send


def hotkey_in_service(work):
    """実物のキーで押したホットキーが、ゲストの割り込みの処理中に当たったとき。DEL を終了のホットキーにして
    (-stopkey 39)、終了の確認を開かせる。VSYNC 割り込みを待つ BIOS (tests/boot/vswait.S) の上で走らせる。
      HH: 最初の VSYNC 割り込みのハンドラの中で、キーが 2 つ届いてからさらに VSYNC 20 回ぶん居座るゲスト (VSYNCK.BIN)。
          DEL は必ずその間に当たる。確認は、ハンドラが終わるのを待って開く。取り消すと続きが動き、離した符号も届く
      HI: ハンドラから戻らないゲスト (ISRIPL.BIN)。1 回目は待ったままになり、もう 1 回押すと、処理中の割り込みを
          片付けて開く。Y と答えて終わる"""
    put_ipl(work, 'VSYNCK.BIN', 'HH.IMG')
    put_ipl(work, 'ISRIPL.BIN', 'HI.IMG')
    shutil.copy2(os.path.join(BUILT, 'VSWAIT.COM'), os.path.join(work, 'VSWAIT.COM'))
    fresh(work, ('HH.OUT', 'HH.LOG', 'HI.OUT', 'HI.LOG'))
    sent, send = cad_sender(work, (('HH.LOG', 1), ('HI.LOG', 2)))
    finished = dosenv.run_batch(['VSWAIT.COM',
                                 'VBM98.EXE -fdd0 HH.IMG -stopkey 39 -menukeys 00 -stopafter 300 -peek 00600 -log HH.LOG > HH.OUT',
                                 'VBM98.EXE -fdd0 HI.IMG -stopkey 39 -menukeys 15 -tick -stopafter 3000 -log HI.LOG > HI.OUT'],
                                180, core='normal', during=send)
    hh, hi = (imgtests.read_lines(work, n) or [] for n in ('HH.LOG', 'HI.LOG'))
    if sent['error']:
        print('  ' + sent['error'])
    for l in hh + hi:
        if 'in service' in l or 'GRPH+STOP' in l or 'stopped after' in l or 'keys taken' in l:
            print('  ' + l[:150])
    mem = peek(hh, 0x600) or [0] * 16
    print('  (HH) VSYNC interrupts %d, wrong ISR %d, keys %d: %s' % (mem[0] | mem[1] << 8, mem[3], mem[2],
                                                                    ' '.join('%02X' % c for c in mem[8:8 + min(mem[2], 8)])))
    return (
        ('in service: batch finished; CTRL + GRPH + DEL was sent once, then twice', finished and sent['n'] == 3 and not sent['error']),
        ('in service: the exit confirmation waited for the end of the VSYNC handler, and was cancelled',
         any('the exit confirmation was opened after waiting for the interrupt handlers of the guest (in service: master 04, slave 00)' in l for l in hh) and
         any('GRPH+STOP: cancelled' in l for l in hh)),
        ('in service: the guest went on to -stopafter, and at the end of its handler it always read IRQ2, and only it, in service',
         any('stopped after 300' in l for l in hh) and mem[0] | mem[1] << 8 >= 290 and mem[3] == 0),
        ('in service: the guest saw GRPH and CTRL pressed, then released', mem[2] == 4 and sorted(mem[8:10]) == [0x73, 0x74] and mem[10:12] == [0xF4, 0xF3]),
        ('in service: a handler that never ends: the second press opened the confirmation, with IRQ2 cleared',
         any('the exit confirmation was opened with interrupts still in service (master 04, slave 00); cleared' in l for l in hi) and
         any('exit by the hotkey' in l for l in hi) and not any('stopped after' in l for l in hi)),
    )


def hotkey_run(work, emm):
    """hotkey の 1 回分。ログのファイルができてから 5 秒後と、その 6 秒後に、NP21/W の窓のメニューから
    CTRL + GRPH + DEL を送る。(合否の並び, 見出し) を返す"""
    import time
    tag = 'EMM386' if emm else 'real mode'
    put_ipl(work, 'SHOTIPL.BIN', 'HK.IMG')
    fresh(work, ('HK.OUT', 'HK.LOG'))
    sent, send = cad_sender(work, (('HK.LOG', 2),))
    finished = dosenv.run_batch(['VBM98.EXE -fdd0 HK.IMG -tick -stopafter 4000 -log HK.LOG > HK.OUT'],
                                240, core='normal', emm=emm, during=send)
    took = time.monotonic() - sent['log_at'] if sent['log_at'] else None
    log = imgtests.read_lines(work, 'HK.LOG') or []
    out = imgtests.read_lines(work, 'HK.OUT') or []
    if sent['error']:
        print('  ' + sent['error'])
    print('  (%s) ログができてから終わるまで %s 秒' % (tag, '%.0f' % took if took else '?'))
    for line in log:
        if 'reset' in line or 'scancodes' in line or 'keys taken' in line or 'stopped after' in line:
            print('  ' + line[:150])
    checks = (
        ('%s: batch finished, and the guest ran until -stopafter after the resets' % tag,
         finished and any('stopped after 4000' in l for l in log)),
        ('%s: CTRL + GRPH + DEL was sent twice from the NP21/W menu' % tag, sent['n'] == 2 and not sent['error']),
        ('%s: both were taken as the reset hotkey' % tag, sum('reset (hotkey)' in l for l in log) == 2),
        # 1 回につき、CTRL・GRPH・DEL を押した符号と離した符号の 6 つを受け、DEL と離した符号 3 つをモニタが読み捨てて
        # そのたびに 8251 のコマンドを書き直す (vbm_r0.c の kbd_irq・kbd_wait_release)。2 回目が届くことで、
        # 1 回目の読み捨てのあともキーボード割り込みが来る (割り込みコントローラに処理中が残っていない) ことも見る
        ('%s: the monitor received 12 scancodes and rewrote the 8251 command 8 times' % tag,
         any('keyboard: 12 scancodes received, command rewritten by the monitor 8 times' in l for l in log + out)),
    )
    return checks


def test_hotkey(work):
    """実物のキー (キーボード割り込み) で押したホットキー。NP21/W の窓のメニューから CTRL + GRPH + DEL を送り、
    モニタがスキャンコードを読み捨てる経路 (vbm_r0.c の kbd_irq・kbd_wait_release) を通す。ほかの試験は
    開発用の -menuat などで開くので、この経路を通らない。リアルモードと EMM386 の下の 2 とおり。
    ゲストの割り込みの処理中に押した場合は hotkey_in_service"""
    if dosenv.name() != 'np21w':
        print('ホットキー: NP21/W でだけ走らせる (窓のメニューからハードウェアの段のキーを送る)')
        return True
    ok = True
    for emm in (False, True):
        for name, c in hotkey_run(work, emm):
            print('%s %s' % ('ok  ' if c else 'FAIL', name))
            ok = ok and c
    ok = report(hotkey_in_service(work)) and ok
    print('ホットキー: %s' % ('通過' if ok else '失敗'))
    return ok


def boot_rec(path):
    """起動試験の IPL が自分のイメージ (セクタ 3) に書いた記録のうち、ホストの状態に関わるもの"""
    with open(path, 'rb') as f:
        rec = f.read()[2048:3072]

    def far(off):
        return '%04X:%04X' % (int.from_bytes(rec[off + 2:off + 4], 'little'), int.from_bytes(rec[off:off + 2], 'little'))

    return {'ran': rec[0x300:0x308] == b'VBM98IPL', 'ext': rec[0x32B:0x32E], 'v1b': far(0x32E), 'f7': rec[0x332:0x336],
            'v09': far(0x336), 'v1a': far(0x33A), 'hook': rec[0x33E], 'v19': far(0x33F),
            'v89': far(0x343), 'v8a': far(0x347), 'zsum': int.from_bytes(rec[0x34B:0x34D], 'little'),
            'p31': rec[0x315], 'prxdupd': rec[0x31C], 'imr_m': rec[0x34D], 'imr_s': rec[0x34E], 'scsi': rec[0x356],
            'v18': far(0x357)}


def test_hook(work):
    """ホストの DOS や常駐物が割り込みを横取りしている状態 (試験用の常駐プログラム HOSTTSR.COM で作る) で起動する。
    見るもの: 拡張メモリ量をゲストに見せない (ホストの値が 0 でなくても)。横取りされた INT 09h・1Ah・19h について、
    ゲストのベクタが ROM 側の入口 (横取りされる前にホストが持っていた番地) になる。INT 19h の横取りは、先に ROM の
    中の別の番地 (割り込みの入口ではない) を呼ぶので、最初に ROM へ入った番地を入口と取り違えないことも見る。
    同じバッチの中で、常駐の前と後に 1 回ずつ走らせて比べる"""
    with open(os.path.join(BUILT, 'IPL.BIN'), 'rb') as f:
        ipl = f.read()
    img = bytearray(77 * 2 * 8 * 1024)
    img[0:1024] = ipl
    for name in ('H1.IMG', 'H2.IMG', 'H3.IMG'):
        with open(os.path.join(work, name), 'wb') as f:
            f.write(img)
    shutil.copy2(os.path.join(BUILT, 'HOSTTSR.COM'), os.path.join(work, 'HOSTTSR.COM'))
    for name in ('HOOK1.OUT', 'HOOK2.OUT', 'HOOK3.OUT'):
        if os.path.exists(os.path.join(work, name)):
            os.remove(os.path.join(work, name))
    finished = dosenv.run_batch(['VBM98.EXE -fdd0 H1.IMG -menukeys 04,15 > HOOK1.OUT', 'HOSTTSR.COM',
                                 'VBM98.EXE -fdd0 H2.IMG -menukeys 04,15 > HOOK2.OUT',
                                 # 3 回目: キーボードを、元のハンドラへ渡さない形で横取りさせる (ROM の入口を追えない)
                                 'HOSTTSR.COM K', 'VBM98.EXE -fdd0 H3.IMG -menukeys 04,15 > HOOK3.OUT'], 240, core='normal')
    third = [l for l in imgtests.read_lines(work, 'HOOK3.OUT') or []
             if 'redirected:' in l or 'booting from' in l or 'warning' in l]
    for line in third:
        print('  HOOK3: ' + line)
    c = boot_rec(os.path.join(work, 'H3.IMG'))
    after = []
    for name in ('HOOK1.OUT', 'HOOK2.OUT'):
        for line in imgtests.read_lines(work, name) or []:
            if 'tvram row' not in line:
                print('  %s: %s' % (name[:5], line))
            if name == 'HOOK2.OUT':
                after.append(line)
    a = boot_rec(os.path.join(work, 'H1.IMG'))
    b = boot_rec(os.path.join(work, 'H2.IMG'))
    for when, r in (('before the TSR:', a), ('after the TSR: ', b)):
        print('  %s INT 09h %s, INT 1Ah %s, INT 19h %s, INT 89h %s, INT 8Ah %s, ext %s, RAM sum %04X' % (
            when, r['v09'], r['v1a'], r['v19'], r['v89'], r['v8a'], r['ext'].hex(), r['zsum']))
    hook = hook_page(after)
    traced = ' '.join(l for l in after if 'traced to their ROM entries' in l)
    h31 = (host_bytes(after, 'host dipsw ports 31h 33h 42h') or b'\0')[0]
    print('  host port 31h %02X; guest port 31h %02X, work area 054Dh %02X' % (h31, b['p31'], b['prxdupd']))
    print('  guest IMR before the TSR: %02X %02X, after: %02X %02X' % (a['imr_m'], a['imr_s'], b['imr_m'], b['imr_s']))
    checks = (
        ('batch finished', finished),
        ('the IPL ran both before and after the TSR was loaded', a['ran'] and b['ran']),
        ('no extended memory is shown to the guest although the host work area has some', b['ext'] == b'\0\0\0'),
        ('no SCSI hard disk is shown to the guest although the host work area (0482h) says two are connected',
         b['scsi'] == 0),
        ('INT 09h hooked by the TSR (pushf + call far): the guest still gets the ROM entry it had before', b['v09'] == a['v09']),
        ('INT 1Ah hooked by the TSR (jmp far): the guest still gets the ROM entry it had before', b['v1a'] == a['v1a']),
        ('INT 18h hooked by a TSR that answers AH=FFh itself (like the 30-line BIOS): the guest still gets the ROM entry, '
         'found with another function number', b['v18'] == a['v18'] and ('18=%s(a)' % a['v18']) in traced),
        ('INT 19h hooked by the TSR: the ROM address it calls first is reported as not an entry',
         any('INT 19h (AX=' in l and 'enters the ROM at' in l and 'not usable' in l for l in after)),
        ('INT 19h hooked by the TSR (far call into the ROM, then jmp far): the guest still gets the ROM entry it had before',
         b['v19'] == a['v19']),
        ('the way each entry was reached is shown: 09h by pushf + far call (b), 1Ah and 19h by far jmp (a)',
         ('09=%s(b)' % a['v09']) in traced and ('1A=%s(a)' % a['v1a']) in traced and ('19=%s(a)' % a['v19']) in traced),
        ('INT 89h pointing into host RAM (set by the TSR): the guest gets the IRET in the hook page, and calling it returns',
         hook is not None and b['v89'] == '%04X:0300' % hook),
        ('INT 8Ah left as 0000:0000 by the TSR stays 0000:0000', b['v8a'] == '0000:0000'),
        ('the number of vectors 20-FF pointed at the IRET is shown', any('pointed at an IRET: ' in l for l in after)),
        ('guest RAM is cleared at start: the bytes the first run left in extended memory are not seen by the second',
         a['zsum'] == 0 and b['zsum'] == 0),
        ('the reason for leaving is shown: exit from the VM menu after the guest halted',
         any('exit from the VM menu (guest halted)' in l for l in after)),
        ('without -dipsw: port 31h is the host value with bit 7 (SW2-8 OFF, GDC 2.5MHz) set, nothing else changed',
         h31 != 0 and b['p31'] == (h31 | 0x80)),
        ('without -dipsw: work area 054Dh bit 5 (5MHz allowed) is 0', (b['prxdupd'] & 0x20) == 0),
        ('without -dipsw: the start-up output says SW2-8 is shown as OFF', any('with SW2-8 OFF (GDC 2.5MHz)' in l for l in after)),
        ('IRQ9 (vector 11h) taken by the TSR: open before, masked for the guest after, other slave IRQs unchanged',
         (a['imr_s'] & 0x02) == 0 and (b['imr_s'] & 0x02) == 0x02 and (b['imr_s'] | 0x02) == (a['imr_s'] | 0x02)),
        ('a keyboard hook that cannot be traced: INT 09h is redirected, yet the keyboard IRQ stays open for the guest',
         c['ran'] and any('redirected:' in l and ' 09' in l.split('redirected:')[1] for l in third) and (c['imr_m'] & 0x02) == 0),
        ('the keyboard hook that cannot be traced is reported with a warning; without the TSR there is no warning',
         any('warning: INT 09h' in l for l in third) and
         not any('warning' in l for l in imgtests.read_lines(work, 'HOOK1.OUT') or ['warning'])),
    )
    ok = True
    for name, c in checks:
        print('%s %s' % ('ok  ' if c else 'FAIL', name))
        ok = ok and c
    print('横取りされたホスト: %s' % ('通過' if ok else '失敗'))
    return ok


def test_msdos(work):
    """実物の MS-DOS (VBM_MSDOS の起動ディスクから起動) の上での動作。HIMEM.SYS だけの構成では起動試験の IPL が動くこと、
    MS-DOS の EMM386.EXE を読み込んだ構成 (NEC 版は既定で VCPI を提供しない) では、案内を出して止まることを見る。
    FreeDOS とは常駐物とベクタの様子が違う"""
    if dosenv.name() != 'np21w' or not dosenv.msdos_image():
        print('MS-DOS: NP21/W で、VBM_MSDOS に MS-DOS の起動ディスクのイメージを指定したときだけ走らせる')
        return True
    with open(os.path.join(BUILT, 'IPL.BIN'), 'rb') as f:
        ipl = f.read()
    pattern = bytes((i * 13 + 8) & 0xFF for i in range(1024))
    want_sum = word_sum(pattern)
    ok = True
    ver6 = False
    for emm in (False, True):
        tag = 'EMM386' if emm else 'HIMEM'
        img = bytearray(77 * 2 * 8 * 1024)
        img[0:1024] = ipl
        img[1024:2048] = pattern
        with open(os.path.join(work, 'E.IMG'), 'wb') as f:
            f.write(img)
        out = os.path.join(work, 'MSDOS.OUT')
        if os.path.exists(out):
            os.remove(out)
        # EMM386 を引数なしで実行すると状態 (EMS・UMB・VCPI が使えるか) を表示する。切り分けの材料として残す
        status = ['A:\\EMM386 >> MSDOS.OUT'] if emm else []
        finished = dosenv.run_batch(['VER > MSDOS.OUT'] + status +
                                    ['VBM98.EXE -fdd0 E.IMG -trace -menukeys 04,15 >> MSDOS.OUT'],
                                    180, core='normal', emm=emm, msdos=True)
        lines = imgtests.read_lines(work, 'MSDOS.OUT') or []
        for line in lines:
            if 'tvram row' not in line:
                print('  ' + line)
        ver6 = ver6 or any('MS-DOS' in l and ' 6.' in l for l in lines)
        with open(os.path.join(work, 'E.IMG'), 'rb') as f:
            rec = f.read()[2048:3072]
        if emm:
            # この EMM386.EXE は既定では VCPI を提供しない。VBM98 は案内を出して止まり、ゲストを起動しない
            checks = (
                ('batch finished', finished),
                ('EMM386 is active (its status report is in the output)', any('EMM386' in l and '動作中' in l for l in lines)),
                ('VBM98 reported a V86 monitor without VCPI and stopped', any('V86 monitor without VCPI' in l for l in lines)),
                ('VBM98 did not start the guest', not any('booting from drive' in l for l in lines) and rec[0x300:0x308] != b'VBM98IPL'),
            )
        else:
            # MS-DOS の IO.SYS は INT 1Ah を横取りし、ROM の入口の 3 命令を自分で実行してから入口 + 19h へ飛び込む。
            # ゲストに渡すベクタが (その飛び込み先でも、横取り印のページでもなく) ROM の入口になっていること。
            # 起動試験の IPL は INT 1Ah を 1 回呼ぶので、入口として使えない番地が渡されていれば IPL は最後まで走らない
            hook = hook_page(lines)
            v1a_seg = int.from_bytes(rec[0x33C:0x33E], 'little')
            traced = [l for l in lines if 'traced to their ROM entries' in l]
            checks = (
                ('batch finished', finished),
                ('VBM98 saw real mode (no V86 monitor)', not any('V86 monitor' in l for l in lines)),
                ('guest halted and VBM98 returned to DOS', any('halted' in l for l in lines) and any('back to DOS' in l for l in lines)),
                ('IPL ran (after its own reset) and wrote itself to sector 3', rec[0x300:0x308] == b'VBM98IPL' and rec[0x31D] == 1),
                ('sector 2 contents arrived in the guest', int.from_bytes(rec[0x30A:0x30C], 'little') == want_sum),
                ('INT 1Ah hooked by IO.SYS: VBM98 traced it to a ROM entry, by the jump past the entry (c)',
                 any(' 1A=' in l and '(c)' in l.split(' 1A=')[1][:12] for l in traced)),
                ('INT 1Ah hooked by IO.SYS: the guest vector is in the ROM, not in the hook page',
                 hook is not None and v1a_seg >= 0xE800 and v1a_seg != hook),
            )
        for name, c in checks:
            print('%s MS-DOS + %s: %s' % ('ok  ' if c else 'FAIL', tag, name))
            ok = ok and c
    # EMM386.EXE が /DPMI で VCPI を提供するのは MS-DOS 6 から。版は VER の出力で決める (VBM98 が VCPI を見つけたかで
    # 決めると、見つけられなくなる不具合が「走らせなかった」に化ける)
    if ver6:
        ok = msdos_umb(work, ipl, pattern) and ok
    else:
        print('MS-DOS + EMM386 の UMB: 見ていない (起動ディスクが MS-DOS 6 ではない。この版の EMM386.EXE は VCPI を提供しない)')
    print('MS-DOS: %s' % ('通過' if ok else '失敗'))
    return ok


def remapped_ranges(lines):
    """VBM98 が出した 'upper memory remapped by the EMM driver:' の行の範囲 (先頭と末尾の番地の組)。行がなければ None"""
    for line in lines:
        if 'remapped by the EMM driver:' in line:
            return [tuple(int(h, 16) for h in part.split('-'))
                    for part in line.split('driver:')[1].split() if '-' in part]
    return None


def msdos_umb(work, ipl, pattern):
    """MS-DOS 6.2 の EMM386.EXE に /UMB /HIGHSCAN /MOVEHDBIOS /DPMI を付けた構成 (実機の報告にあった書き方)。/HIGHSCAN は
    BASIC ROM の領域 (E8000h〜) にも UMB を作り、LH で読み込んだ常駐物はそこに入る。ゲストにはその番地の実物
    (ROM) が見えるので、そこの常駐物を指すベクタをホストの RAM として扱うこと (ROM の入口まで追う、印へ向ける) を見る。
    /MOVEHDBIOS はディスク BIOS の ROM を別の番地 (A5000h〜) へ移す。そこは EMM ドライバが写し替えた、書けないメモリ。
    E8000h 未満なので、そこを指すベクタはホストのものとして印へ向けることも見る (ゲストにはその番地の実物が見える)。
    呼ぶのは起動ディスクが MS-DOS 6 のときだけ (それより前の版の EMM386.EXE は VCPI を提供しない)"""
    img = bytearray(77 * 2 * 8 * 1024)
    img[0:1024] = ipl
    img[1024:2048] = pattern
    with open(os.path.join(work, 'E.IMG'), 'wb') as f:
        f.write(img)
    shutil.copy2(os.path.join(BUILT, 'HOSTTSR.COM'), os.path.join(work, 'HOSTTSR.COM'))
    out = os.path.join(work, 'MSDOS.OUT')
    if os.path.exists(out):
        os.remove(out)
    # HOSTTSR.COM M は、常駐せずに INT 0Bh のベクタを A500:0000 (移されたディスク BIOS の先頭) に向ける
    finished = dosenv.run_batch(['VER > MSDOS.OUT', 'LH HOSTTSR.COM >> MSDOS.OUT', 'HOSTTSR.COM M',
                                 'VBM98.EXE -fdd0 E.IMG -trace -menukeys 04,15 >> MSDOS.OUT'],
                                180, core='normal', emm=True, msdos=True,
                                msdos_config=['DEVICE=EMM386.EXE /E=DC00-DFFF /P=512 /UMB /HIGHSCAN /MOVEHDBIOS /DPMI',
                                              'DOS=HIGH,UMB'])
    lines = imgtests.read_lines(work, 'MSDOS.OUT') or []
    for line in lines:
        if 'tvram row' not in line:
            print('  ' + line)
    r = boot_rec(os.path.join(work, 'E.IMG'))
    ranges = remapped_ranges(lines) or []
    high = [x for x in ranges if x[0] >= 0xE8000]
    tsr = [int(l.split()[2], 16) << 4 for l in lines if l.startswith('HOSTTSR at ')]
    traced = ' '.join(l for l in lines if 'traced to their ROM entries' in l)
    hook = hook_page(lines)

    def in_rom(v):
        seg, off = (int(h, 16) for h in v.split(':'))
        at = seg * 16 + off
        return 0xE8000 <= at < 0x100000 and not any(a <= at <= b for a, b in ranges)

    checks = (
        ('batch finished', finished),
        ('VBM98 runs under the V86 monitor with VCPI', any('V86 monitor (VCPI' in l for l in lines)),
        ('EMM386 made a UMB at or above E8000h, and VBM98 shows that range as remapped', bool(high)),
        ('the TSR was loaded into that UMB', bool(tsr) and any(a <= tsr[0] <= b for a, b in high)),
        ('INT 09h and INT 1Ah hooked from that UMB are traced on to their ROM entries (b) (c)',
         ('09=%s(b)' % r['v09']) in traced and ('1A=%s(c)' % r['v1a']) in traced),
        ('the guest vectors for INT 09h and INT 1Ah are in the ROM, outside the remapped ranges',
         in_rom(r['v09']) and in_rom(r['v1a'])),
        ('INT 89h pointing into that UMB: the guest gets the IRET in the hook page',
         hook is not None and r['v89'] == '%04X:0300' % hook),
        ('IRQ9 (vector 11h) taken from that UMB is masked for the guest', (r['imr_s'] & 0x02) == 0x02),
        ('the IPL ran to its end (it calls INT 1Ah once) and VBM98 returned to DOS',
         r['ran'] and any('back to DOS' in l for l in lines)),
        ('EMM386 moved the disk BIOS: a remapped range below C0000h is shown', any(b < 0xC0000 for a, b in ranges)),
        ('a vector into that moved ROM (INT 0Bh, set to A500:0000; read-only memory below E8000h) is treated as '
         'the host\'s: redirected, and no note about read-only remapped memory is shown',
         any('redirected:' in l and ' 0B' in l.split('redirected:')[1] for l in lines) and
         not any('note: vectors into read-only memory' in l for l in lines)),
    )
    ok = True
    for name, c in checks:
        print('%s MS-DOS + EMM386 UMB: %s' % ('ok  ' if c else 'FAIL', name))
        ok = ok and c
    return ok


def test_nfdid(work):
    """NFD r1 のイメージから起動する。2 本: トラック 0 の R=1 の ID の C が 1 になっているもの (エミュレータ上で吸い出した
    イメージに出る形。C を除いて照合して起動し、その旨を表示する) と、R=1 の収録ステータスが D0h のもの (IPL が読めず、
    切り分けのためにトラック 0 の R=1 の ID を表示して終わる)"""
    with open(os.path.join(BUILT, 'IPL.BIN'), 'rb') as f:
        ipl = f.read()
    pattern = bytes((i * 13 + 8) & 0xFF for i in range(1024))
    want_sum = word_sum(pattern)
    data_at = 0
    for name, c1, status1 in (('N1.NFD', 1, 0), ('N2.NFD', 0, 0xD0)):
        disk = imgtests.mkimg.uniform('nb', 77, 2, 8, 3)
        disk[0].sects[0].c = c1
        disk[0].sects[0].status = status1
        blob = bytearray(imgtests.mkimg.write_nfd1(disk, 0x90)[0])
        # データ部の先頭がトラック 0 の R=1、続いて R=2、R=3
        data_at = int.from_bytes(blob[0x110:0x114], 'little')
        blob[data_at:data_at + 1024] = ipl
        blob[data_at + 1024:data_at + 2048] = pattern
        with open(os.path.join(work, name), 'wb') as f:
            f.write(blob)
    for name in ('NFD1.OUT', 'NFD2.OUT'):
        if os.path.exists(os.path.join(work, name)):
            os.remove(os.path.join(work, name))
    finished = dosenv.run_batch(['VBM98.EXE -fdd0 N1.NFD -menukeys 04,15 > NFD1.OUT',
                                 'VBM98.EXE -fdd0 N2.NFD -menukeys 04,15 > NFD2.OUT'], 180, core='normal')
    out = {}
    for name in ('NFD1.OUT', 'NFD2.OUT'):
        out[name] = imgtests.read_lines(work, name) or []
        for line in out[name]:
            if 'tvram row' not in line:
                print('  %s: %s' % (name[:4], line))
    a, b = out['NFD1.OUT'], out['NFD2.OUT']
    with open(os.path.join(work, 'N1.NFD'), 'rb') as f:
        rec = f.read()[data_at + 2048:data_at + 3072]
    checks = (
        ('batch finished', finished),
        ('R=1 with C=1: booted, and the note about the cylinder number is shown', any('matched without it' in l for l in a)),
        ('R=1 with C=1: the IPL ran (after its own reset) and wrote itself to sector 3',
         rec[0x300:0x308] == b'VBM98IPL' and rec[0x31D] == 1),
        ('R=1 with C=1: sector 2 contents arrived in the guest', int.from_bytes(rec[0x30A:0x30C], 'little') == want_sum),
        ('R=1 with C=1: the count of such sectors is reported at exit',
         any('sectors matched without the cylinder number in their ID: 2' in l for l in a)),
        ('R=1 recorded with status D0h: the IPL cannot be read', any('cannot read the IPL (status D0)' in l for l in b)),
        ('R=1 recorded with status D0h: the IDs with R=1 on track 0 are listed',
         any('track 0 has 8 sector IDs' in l and l.rstrip().endswith(': 00/00/03/D0') for l in b)),
        ('R=1 recorded with status D0h: the guest did not run and VBM98 returned to DOS',
         not any('halted' in l for l in b) and any('back to DOS' in l for l in b)),
    )
    ok = True
    for name, c in checks:
        print('%s %s' % ('ok  ' if c else 'FAIL', name))
        ok = ok and c
    print('NFD の ID: %s' % ('通過' if ok else '失敗'))
    return ok


def fdmem_run(work, sub, extra, keys='01,3D,3D,3D,1C,1C,00,04,15'):
    """試験用の IPL (tests/boot/memipl.S) を、イメージ 2 枚 (A.IMG から起動し、途中で VM メニューから B.IMG に入れ替える) で
    走らせる。一覧に何が並ぶかを決めるため、sub のフォルダで走らせる (一覧は「取り出す」、「..」、A.IMG、B.IMG の順。
    「..」が出ない環境でも、下へ 3 回で B.IMG に止まる)。返すのは (判定の表, 通ったか)"""
    with open(os.path.join(BUILT, 'MEMIPL.BIN'), 'rb') as f:
        ipl = f.read()
    # A: R=2 に pat_a、R=5 に pat_d (奇数長の読み込み)、R=6 に pat_e (奇数長の書き込みの下敷き)。R=4 は 0 (IPL が書く)
    # B: R=2 に pat_b、R=4 に pat_c (A に書いたものが残っていれば、これが読めない)
    # 中身は種を決めた乱数 (規則的なパターンは語の和が似た値になり、取り違えを見分けられない)
    import random
    rnd = random.Random(9801)
    pat_a, pat_b, pat_c, pat_d, pat_e = (bytes(rnd.getrandbits(8) for _ in range(1024)) for _ in range(5))
    wrote = b''.join(((0x0101 + 3 * i) & 0xFFFF).to_bytes(2, 'little') for i in range(512))
    odd = wrote[:1023] + pat_e[1023:]
    sums = [word_sum(p) for p in (pat_a, pat_b, pat_c, pat_d[:1022], wrote, odd)]
    assert len(ipl) == 1024 and wrote[1022] != pat_d[1022] and wrote[1023] != pat_e[1023] and len(set(sums)) == len(sums)
    a = bytearray(77 * 2 * 8 * 1024)
    a[0:1024] = ipl
    a[1024:2048] = pat_a
    a[4096:5120] = pat_d
    a[5120:6144] = pat_e
    b = bytearray(77 * 2 * 8 * 1024)
    b[1024:2048] = pat_b
    b[3072:4096] = pat_c
    d = os.path.join(work, sub)
    os.makedirs(d, exist_ok=True)
    for name in os.listdir(d):
        os.remove(os.path.join(d, name))
    for name, blob in (('A.IMG', a), ('B.IMG', b)):
        with open(os.path.join(d, name), 'wb') as f:
            f.write(blob)
    shutil.copy2(os.path.join(BUILT, 'VBM98.EXE'), os.path.join(d, 'VBM98.EXE'))
    # -stopafter は、入れ替わりを IPL が見つけられずに回り続けたときの打ち切り。DOS のコマンド行は 126 文字まで
    cmd = 'VBM98 -fdd0 A.IMG %s -tick -menuat 50 -menukeys %s -stopafter 9000 -log M.LOG > M.OUT' % (extra, keys)
    assert len(cmd) <= 126
    finished = dosenv.run_batch(['CD ' + sub, cmd, 'CD ..'], 300, core='normal')
    log = imgtests.read_lines(d, 'M.LOG') or []
    for line in log:
        if line.startswith('VBM98: drive') or 'stopped after' in line or 'halted' in line:
            print('  %s: %s' % (sub, line))
    with open(os.path.join(d, 'A.IMG'), 'rb') as f:
        fa = f.read()
    with open(os.path.join(d, 'B.IMG'), 'rb') as f:
        fb = f.read()
    rec = fb[2048:3072]

    def w(off):
        return int.from_bytes(rec[off:off + 2], 'little')

    print('  %s: record %s' % (sub, rec[0x300:0x321].hex(' ')))
    checks = [
        ('batch finished, and the IPL halted and VBM98 returned to DOS',
         finished and any('halted' in l for l in log) and any('back to DOS' in l for l in log)),
        ('the IPL ran from image A and read its sector 2', rec[0x300:0x308] == b'VBM98MEM' and rec[0x309] == 0 and w(0x30A) == word_sum(pat_a)),
        ('a sector the guest wrote reads back as written', rec[0x30C] == 0 and rec[0x30D] == 0 and w(0x30E) == word_sum(wrote)),
        ('the same write is in the image file', fa[3072:4096] == wrote),
        ('odd length read (1023 bytes): the bytes arrive, including the last one', rec[0x310] == 0 and w(0x312) == word_sum(pat_d[:1022]) and rec[0x311] == pat_d[1022]),
        ('odd length write (1023 bytes): reads back as written, with byte 1023 of the sector left as it was',
         rec[0x314] == 0 and rec[0x315] == 0 and w(0x316) == word_sum(odd)),
        ('the same odd length write is in the image file', fa[5120:6144] == odd),
        ('after the image was changed from the menu, sector 2 reads as image B', rec[0x318] == 1 and w(0x31C) == word_sum(pat_b)),
        ('and the sector the guest wrote to image A reads as image B', rec[0x319] == 0 and w(0x31E) == word_sum(pat_c)),
        # IO.SYS のメディアチェックは、この ST0 の上位 2 ビットが 11 のときだけ見分け直す (design.md §12)。
        # 入れ替えの前の読み込みは ST0 = ユニット (0) を残すので、OR で積んだ値は C0h + ユニットちょうどになるはず
        ("after the change, the guest saw ST0 = C0h + unit (ready changed) in the disk BIOS's result area before its next read",
         rec[0x318] == 1 and rec[0x320] == 0xC0 | (rec[0x308] & 3)),
        ('the record went to image B, not to image A', fa[2048:3072] == bytes(1024)),
    ]
    return log, checks


def test_fdmem(work):
    """イメージの写しを拡張メモリに持つ経路 (design.md §8)。ディスクイメージ層と INT 1Bh の意味論の試験を、写しを通す版
    (IMGDUMPM.EXE、FDBTESTM.EXE) で走らせ、本体では、読み出しがファイルに触れないこと、書き込みが写しとファイルの
    両方に入ること、ディスク交換で写しが入れ替わることを見る。写しを取らない設定 (-nocache。置き場が取れないときと
    同じ経路) と、同じファイルを 2 つのドライブに入れたときも見る"""
    for name in ('IMGDUMPM.EXE', 'FDBTESTM.EXE'):
        if work != BUILT:
            shutil.copy2(os.path.join(BUILT, name), os.path.join(work, name))
    ok = test_img(work, 'IMGDUMPM.EXE')
    ok = test_fdb(work, 'FDBTESTM.EXE') and ok

    def mem_lines(log, unit):
        return [l for l in log if l.startswith('VBM98: drive %d: reading the image into memory (1232 KB)' % unit)]

    def at_exit(log, unit):
        return next((l for l in log if l.startswith('VBM98: drive %d: image ' % unit)), '')

    log, checks = fdmem_run(work, 'FDM', '')
    checks += [
        ('in memory: the image was read into memory at the start and again after the change', len(mem_lines(log, 0)) == 2),
        ('in memory: no reads from the image file after it was read into memory', at_exit(log, 0).endswith('image in memory, 0 file reads')),
    ]
    log, more = fdmem_run(work, 'FDN', '-nocache')
    reads = at_exit(log, 0).split()
    checks += [('-nocache: ' + n, c) for n, c in more]
    checks += [
        ('-nocache: the image is not read into memory, and the log says so each time an image is put in',
         not mem_lines(log, 0) and len([l for l in log if l.startswith('VBM98: drive 0: -nocache;')]) == 2),
        ('-nocache: the sectors are read from the image file', 'not in memory,' in at_exit(log, 0) and len(reads) > 2 and reads[-3].isdigit() and int(reads[-3]) > 0),
    ]
    # 同じファイルを 2 つのドライブに (書き方を変えて)。どちらも写しを持たない。途中でドライブ 0 を入れ替えると、
    # ドライブ 0 は写しを持ち、ドライブ 1 は持たないまま。NP21/W では見ない: ホストのフォルダを見せるドライブ (HOSTDRV) が
    # 同じファイルを 2 回開かせないので、2 つ目のドライブに入れる所で「開けない」になる
    if dosenv.name() == 'dosboxx':
        log, more = fdmem_run(work, 'FDS', '-fdd1 .\\A.IMG')
        checks += [('same file in both drives: ' + n, c) for n, c in more]
        checks += [
            ('same file in both drives: neither is read into memory at the start, and the log says why',
             any(l.startswith('VBM98: drive 0: the same file is in drive 1;') for l in log) and
             any(l.startswith('VBM98: drive 1: the same file is in drive 0;') for l in log) and not mem_lines(log, 1)),
            ('same file in both drives: after drive 0 is changed to another image, that one is read into memory',
             len(mem_lines(log, 0)) == 1 and at_exit(log, 0).endswith('image in memory, 0 file reads') and
             'not in memory,' in at_exit(log, 1)),
        ]
    else:
        print('  同じファイルを 2 つのドライブに入れる項目は見ていない (DOSBox-X だけ)')
    for name, c in checks:
        print('%s %s' % ('ok  ' if c else 'FAIL', name))
        ok = ok and c
    print('イメージの写し: %s' % ('通過' if ok else '失敗'))
    return ok


def media_dir(work, sub, images):
    """media の 1 場面のフォルダを作る。images は {名前: 中身}"""
    d = os.path.join(work, sub)
    os.makedirs(d, exist_ok=True)
    for name in os.listdir(d):
        os.remove(os.path.join(d, name))
    for name, blob in images.items():
        with open(os.path.join(d, name), 'wb') as f:
            f.write(blob)
    shutil.copy2(os.path.join(BUILT, 'VBM98.EXE'), os.path.join(d, 'VBM98.EXE'))
    return d


def test_media(work):
    """VM メニューでドライブの中身を変えたことが、実物と同じく FDC の割り込みとしてゲストに届くか (design.md §9)。
    試験用の IPL (tests/boot/mediaipl.S) が INT 12h・13h の回数と、そのときの結果領域の ST0 を記録する。場面ごとに
    フォルダを分け (ファイル選択の一覧を決めるため)、1 本のバッチで続けて走らせる"""
    with open(os.path.join(BUILT, 'MEDIAIPL.BIN'), 'rb') as f:
        ipl = f.read()
    with open(os.path.join(BUILT, 'MEDIAOWN.BIN'), 'rb') as f:
        own = f.read()
    assert len(ipl) == len(own) == 512 and ipl[2] == own[2] == 0
    shutil.copy2(os.path.join(BUILT, 'HOSTTSR.COM'), os.path.join(work, 'HOSTTSR.COM'))

    def hd(boot, mode=0):
        img = bytearray(77 * 2 * 8 * 1024)
        if boot:
            img[0:512] = ipl[:2] + bytes((mode,)) + ipl[3:]
        return img

    def dd(boot):
        img = bytearray(80 * 2 * 8 * 512)
        if boot:
            img[0:512] = ipl
        return img

    def with_own(img):
        img[0:512] = own
        return img

    # 一覧は「取り出す」、「..」、A.IMG、B.IMG の順。下へ 3 回で B.IMG
    pick_b, eject = '3D,3D,3D,1C,1C', '1C,1C'
    # 名前、説明、イメージ、起動時にドライブ 1 に入れるか、キー、記録が入るイメージ、期待する割り込み (ベクタ、ST0)
    two = {'A.IMG': hd(True), 'B.IMG': hd(False)}
    scenes = (
        ('MDA', 'drive 0 changed', two, False, '01,' + pick_b, 'B.IMG', [(0x13, 0xC8), (0x13, 0xC0)]),
        ('MDB', 'drive 1 ejected', two, True, '02,' + eject, 'A.IMG', [(0x13, 0xC9)]),
        ('MDC', 'a disk put into the empty drive 1', two, False, '02,' + pick_b, 'A.IMG', [(0x13, 0xC1)]),
        ('MDD', 'drive 1 ejected and drive 0 changed in one menu', two, True, '02,' + eject + ',01,' + pick_b, 'B.IMG',
         [(0x13, 0xC8), (0x13, 0xC0), (0x13, 0xC9)]),
        ('MDE', 'nothing changed (the menu opened, ESC in the disk list, closed)', two, True, '02,00', 'A.IMG', []),
        ('MDF', 'the empty drive 1 "ejected"', two, False, '02,' + eject, 'A.IMG', []),
        ('MDG', 'drive 0 changed while the guest keeps the interrupt masked', {'A.IMG': hd(True, 1), 'B.IMG': hd(False)},
         False, '01,' + pick_b, 'B.IMG', [(0x13, 0xC8), (0x13, 0xC0)]),
        ('MDH', 'booted from 2DD (640KB interface), drive 0 changed', {'A.IMG': dd(True), 'B.IMG': dd(False)},
         False, '01,' + pick_b, 'B.IMG', [(0x12, 0xC8), (0x12, 0xC0)]),
        # ハンドラが元の BIOS を呼ばず、自分で FDC に割り込みの理由を尋ねるソフト。640KB インタフェースのポートは、
        # DOSBox-X には無い (FFh に読める)。両用の FDC が 1MB 側になっている実機でも、同じになるはず (推測)
        ('MDJ', 'a handler that asks the FDC itself, drive 0 changed', {'A.IMG': with_own(hd(False)), 'B.IMG': hd(False)},
         False, '01,' + pick_b, 'B.IMG', [(0x13, 0xC8), (0x13, 0xC0)]),
        ('MDK', 'a handler that asks the FDC itself, booted from 2DD, drive 0 changed',
         {'A.IMG': with_own(dd(False)), 'B.IMG': dd(False)}, False, '01,' + pick_b, 'B.IMG', [(0x12, 0xC8), (0x12, 0xC0)]),
        # B.IMG はイメージとして読めないファイル。入れようとして失敗すると、前に入っていたものは出ている
        ('MDI', 'a file that is not a disk image picked for drive 1', {'A.IMG': hd(True), 'B.IMG': bytes(5000), 'C.IMG': hd(False)},
         'C.IMG', '02,' + pick_b + ',00', 'A.IMG', [(0x13, 0xC9)]),
        ('MDT', 'INT 13h hooked in the host, drive 0 changed', two, False, '01,' + pick_b, 'B.IMG', [(0x13, 0xC8), (0x13, 0xC0)]),
    )
    # NP21/W では、EMM386 (VCPI) の下でも同じ 2 場面 (元の BIOS を呼ぶハンドラと、自分で FDC に尋ねるハンドラ)
    emm = ()
    if dosenv.name() == 'np21w':
        emm = tuple((e, 'under EMM386: ' + s[1]) + s[2:] for e, s in
                    (('MEA', scenes[0]), ('MEK', next(s for s in scenes if s[0] == 'MDK'))))
    else:
        print('  EMM386 の下の場面は見ていない (NP21/W だけ)')
    batches = {False: [], True: []}
    for sub, _, images, second, keys, _, _ in scenes + emm:
        batch = batches[sub.startswith('ME')]
        media_dir(work, sub, images)
        if sub == 'MDT':
            batch.append('HOSTTSR.COM F')
        fdd1 = ' -fdd1 %s' % (second if isinstance(second, str) else 'B.IMG') if second else ''
        # 閉じたあと、IPL が止まるとまたメニューが開くので「4 (終了)、Y」と答える
        batch += ['CD ' + sub,
                  'VBM98 -fdd0 A.IMG%s -tick -menuat 50 -menukeys %s,00,04,15 -log M.LOG > M.OUT' % (fdd1, keys), 'CD ..']
        assert len(batch[-2]) <= 117
    checks = [('batch finished', dosenv.run_batch(batches[False], 300, core='normal'))]
    if emm:
        checks.append(('batch finished under EMM386', dosenv.run_batch(batches[True], 120, core='normal', emm=True)))
    for sub, what, _, _, _, where, want in scenes + emm:
        d = os.path.join(work, sub)
        log = imgtests.read_lines(d, 'M.LOG') or []
        with open(os.path.join(d, where), 'rb') as f:
            data = f.read()
        rec = data[512:1024] if sub in ('MDH', 'MDK', 'MEK') else data[1024:1536]
        asks = sub in ('MDJ', 'MDK', 'MEK')
        ran = rec[0x1C0:0x1C8] == b'VBM98FDC'
        n = rec[0x1CC]
        got = []
        for i in range(min(n, 8)):
            e = rec[0x1CD + i * 5:0x1CD + i * 5 + 5]
            # 何のドライブの割り込みかは、期待する ST0 のユニット番号の欄で見る
            unit = (want[i][1] & 3) if i < len(want) else 0
            got.append((e[0], e[1] if asks else e[(3 if e[0] == 0x12 else 1) + unit]))
        count = next((l for l in log if l.startswith('VBM98: FDC interrupts:')), '')
        print('  %s %s: mask %02X, %d before the sense, %d in all: %s' % (
            sub, what, rec[0x1C9], rec[0x1CA], n, ' '.join('%02X:%02X' % g for g in got) or '-'))
        if count:
            print('  %s   %s' % (sub, count))
        checks.append(('%s: %s' % (what, 'the guest got %s' % ', then '.join('INT %02Xh with ST0 %02Xh' % w for w in want)
                                   if want else 'the guest got no FDC interrupt'), ran and got == want))
        checks.append(('%s: calling the original INT 13h handler comes back, and VBM98 returned to DOS' % what,
                       ran and rec[0x1CB] == 1 and any('back to DOS' in l for l in log)))
        if asks:
            ev = [rec[0x1CD + i * 5:0x1CD + i * 5 + 5] for i in range(len(want))]
            print('  %s   answers (vector, ST0, result bytes, 80h at the end): %s' % (sub, ' | '.join(e[:4].hex(' ') for e in ev)))
            checks.append(('%s: each answer was ST0 and one more byte, then "no more" (80h)' % what,
                           ran and all(e[2] == 2 and e[3] == 1 for e in ev)))
        checks.append(('%s: port C8h reads the same after the interrupts as before them' % what,
                       ran and rec[0x1F5] == rec[0x1F6]))
        if sub.startswith('ME'):
            checks.append(('%s: VBM98 ran through VCPI' % what, any('VCPI' in l for l in log)))
        if sub == 'MDG':
            checks.append(('%s: none came while it was masked' % what, ran and rec[0x1CA] == 0))
        elif want:
            checks.append(('%s: they came right after the menu was closed, not only at the next INT 1Bh' % what,
                           ran and rec[0x1CA] == len(want)))
        if sub == 'MDT':
            checks.append(('%s: the interrupt is masked at the start, and the original handler is the hook page' % what,
                           ran and (rec[0x1C9] & 0x08) != 0 and any(' 13=1' in l for l in log if 'redirected vector hits' in l)))
        else:
            checks.append(('%s: an INT 13h that VBM98 did not give goes on to the ROM' % what,
                           ran and count.endswith('from the hardware, passed to the ROM: 1')))
    ok = True
    for name, c in checks:
        print('%s %s' % ('ok  ' if c else 'FAIL', name))
        ok = ok and c
    print('媒体の入れ替えの割り込み: %s' % ('通過' if ok else '失敗'))
    return ok


TESTS = (('img', 'IMGDUMP.EXE', test_img), ('fdb', 'FDBTEST.EXE', test_fdb), ('fdmem', 'VBM98.EXE', test_fdmem), ('media', 'VBM98.EXE', test_media), ('mon', 'MONPROBE.EXE', test_mon), ('boot', 'VBM98.EXE', test_boot),
         ('hook', 'VBM98.EXE', test_hook), ('msdos', 'VBM98.EXE', test_msdos), ('nfdid', 'VBM98.EXE', test_nfdid),
         ('boot2dd', 'VBM98.EXE', test_boot2dd), ('d88', 'VBM98.EXE', test_d88), ('blank', 'VBM98.EXE', test_blank), ('profile', 'VBM98.EXE', test_profile),
         ('shot', 'VBM98.EXE', test_shot), ('con', 'VBM98.EXE', test_con), ('isr', 'VBM98.EXE', test_isr), ('cpu', 'VBM98.EXE', test_cpu), ('menu', 'VBM98.EXE', test_menu), ('vsync', 'VBM98.EXE', test_vsync), ('page0', 'VBM98.EXE', test_page0), ('wrap', 'VBM98.EXE', test_wrap), ('kdefer', 'VBM98.EXE', test_kdefer),
         ('hotmod', 'VBM98.EXE', test_hotmod),
         ('keys', 'VBM98.EXE', test_keys), ('hotkey', 'VBM98.EXE', test_hotkey),
         ('v86', 'VBM98.EXE', test_v86))


def main(argv):
    wanted = argv[1:] or [name for name, _, _ in TESTS]
    if [w for w in wanted if w not in [name for name, _, _ in TESTS]]:
        sys.stderr.write(__doc__)
        return 2
    if not dosenv.available():
        sys.stderr.write('DOS の実行環境が未指定。%s のいずれかを設定する\n' % dosenv.variables())
        return 2
    work = dosenv.workdir()
    os.makedirs(work, exist_ok=True)
    print('実行環境: %s' % dosenv.name())
    ok = True
    for name, exe, test in TESTS:
        if name not in wanted:
            continue
        built = os.path.join(BUILT, exe)
        if not os.path.exists(built):
            sys.stderr.write('build/dos/%s がない。先に tools/build16.sh を実行する\n' % exe)
            return 2
        if work != BUILT:
            shutil.copy2(built, os.path.join(work, exe))
        ok = test(work) and ok
    return 0 if ok else 1


if __name__ == '__main__':
    sys.exit(main(sys.argv))
