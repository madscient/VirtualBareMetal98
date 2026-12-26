#!/bin/sh
# DOS 向け (gcc-ia16) のビルド。ia16-elf-gcc に PATH が通った環境で実行する。
#   build/dos/IMGDUMP.EXE    ディスクイメージ層の試験プログラム (IMGDUMPM.EXE・FDBTESTM.EXE は、イメージの写しを通す版)
#   build/dos/MONPROBE.EXE   モニタ核の試験プログラム
#   build/dos/VBM98.EXE      本体
#   build/dos/IPL.BIN        起動の試験に使う IPL (1024 バイトの生のバイナリ)
#   build/dos/SHOTIPL.BIN    スクリーンショットの試験に使う IPL (同上)
#   build/dos/HDBIPL.BIN     HDB (単密のトラック 0) からの起動の試験に使う IPL (512 バイト)
#   build/dos/VBM98.DOC      PC-98 で読める利用者向けの文書 (README.md から作る。Shift-JIS)。同じく
#                            STATUS.DOC (STATUS.md から) と CHANGES.DOC (CHANGELOG.md から)
set -e
root=$(cd "$(dirname "$0")/.." && pwd)
out="$root/build/dos"
mkdir -p "$out"
# 前のビルドの実行ファイルを先に消す。途中で失敗したとき古いものが残っていると、試験がそれで黙って走る
# (run_dos_tests.py は実行ファイルが無ければ止まる)
rm -f "$out/IMGDUMP.EXE" "$out/FDBTEST.EXE" "$out/IMGDUMPM.EXE" "$out/FDBTESTM.EXE" "$out/MONPROBE.EXE" "$out/VBM98.EXE"

# アセンブリの式に / を書くと、この GNU as は / から行末までをコメントとして捨てる (警告は出ない)。
# C のコメントの外に / がある行があれば止める
awk 'FNR == 1 { inc = 0 }
{
    line = $0; code = ""
    while (length(line)) {
        if (inc) {
            i = index(line, "*/")
            if (i) { line = substr(line, i + 2); inc = 0 } else line = ""
        } else {
            i = index(line, "/*")
            if (i) { code = code substr(line, 1, i - 1); line = substr(line, i + 2); inc = 1 }
            else { code = code line; line = "" }
        }
    }
    if (code ~ /\//) { print FILENAME ":" FNR ": " $0; bad = 1 }
}
END { exit bad }' "$root"/src/dos/*.S "$root"/src/mon/*.S "$root"/tests/boot/*.S "$root"/tests/monprobe/*.S || {
    echo "アセンブリの式に / がある (行末までコメントになる。2 のべきで割るなら >> を使う)" >&2
    exit 1
}

# 関数とデータを節に分け、リンク時に参照されないものを捨てる (--gc-sections)。small モデルのコードセグメントは
# 64KB で、本体はその近くまで使っている
model="-mcmodel=small -march=i80286 -Os -std=gnu99 -ffunction-sections -fdata-sections"
ldflags="-Wl,--gc-sections"
# スタックに残っていなければならない量 (link の検査)。本体が試験の環境で使うのは 0.8KB ほど。ホスト側の割り込みも
# このスタックで処理されるので、余裕を大きく取る (docs/worklog.md の残作業 9)
min_stack=16384
strict="-Wall -Wextra -Wconversion -Wshadow -Werror"
loose="-Wall -Wextra -Werror"
inc="-I $root/src/core -I $root/src/dos -I $root/src/mon -I $root/tests/imgdump -I $root/tests/monprobe -I $out"
# libi86 (dos.h, i86.h) をパッケージとして入れていない環境では、展開した場所を IA16_LIBI86 で渡す。
# -isystem にするのは、ヘッダ内のインライン関数が -Werror の警告に引っかからないようにするため
libs="-li86"
if [ -n "$IA16_LIBI86" ]; then
    inc="$inc -isystem $IA16_LIBI86/include"
    libs="-L $IA16_LIBI86/lib $libs"
fi

objs=""
cc() {
    o="$out/$(basename "${1%.*}").o"
    # shellcheck disable=SC2086
    ia16-elf-gcc $model $2 $inc -c "$root/$1" -o "$o"
    objs="$objs $o"
}

# ring 0 (保護モード) で動く C。通常の設定で出るコードはセグメントレジスタを値の置き場に
# 使うので、保護モード向けの設定でコンパイルする。C ライブラリやコンパイラの補助関数も
# 同じ理由で呼べないため、外部への参照が mon_ で始まる名前だけであることを確かめる。
cc_r0() {
    cc "$1" "$strict -mprotected-mode"
    bad=$(ia16-elf-nm -u "$o" | awk '{print $NF}' | grep -v '^mon_' || true)
    if [ -n "$bad" ]; then
        echo "$1: ring 0 から呼べない外部名を参照している:" $bad >&2
        exit 1
    fi
}

link() {
    map="$out/${1%.*}.map"
    # shellcheck disable=SC2086
    ia16-elf-gcc $model $ldflags -Wl,-Map="$map" -o "$out/$1" $objs $libs
    # shellcheck disable=SC2086
    ia16-elf-size $objs
    # リンカ自身の検査は .text の大きさが 64KB 以下かしか見ない。実行時の CS は EXE ヘッダ (20h バイト) の先頭を指すので、
    # コードの番地はマップの値そのままで、使えるのは 10000h まで。そこを越えたぶんは 64KB で折り返して、いちばん後ろの
    # 関数 (main) が壊れる。リンクは通ってしまうので、マップの __etext で確かめて止める
    etext=$(awk '$2 == "__etext" {print $1; exit}' "$map")
    if [ -z "$etext" ] || [ $((etext)) -gt $((0x10000)) ]; then
        echo "$1: コードセグメントが 64KB を越えた (__etext = ${etext:-不明})" >&2
        exit 1
    fi
    # データセグメント (初期値つきのデータ + .bss + スタック) も 64KB。スタックは上端 (SP = 0) から下へ伸び、使えるのは
    # .bss の終わりまで。静的な置き場を足すと、そのぶんスタックが黙って減る。リンカは残りが 300h バイトを切るまで
    # 止めないので、ここで見る
    ebss=$(awk '$2 == "__ebss" {print $1; exit}' "$map")
    if [ -z "$ebss" ] || [ $((0x10000 - ebss)) -lt "$min_stack" ]; then
        echo "$1: スタックに残る量が $min_stack バイトを切った (__ebss = ${ebss:-不明})" >&2
        exit 1
    fi
    ls -l "$out/$1" | awk -v n="$1" -v free=$((0x10000 - etext)) -v stack=$((0x10000 - ebss)) \
        '{print $5, "bytes ", n, " (code segment:", free, "bytes free, stack:", stack, "bytes)"}'
    objs=""
}

cc src/core/dimg.c "$strict"
cc src/dos/dosio.c "$strict"
cc tests/imgdump/imgdump.c "$loose"
cc tests/imgdump/plat_dos.c "$loose"
link IMGDUMP.EXE

cc src/core/dimg.c "$strict"
cc src/core/fdbios.c "$strict"
cc src/dos/dosio.c "$strict"
cc tests/fdbios/fdbtest.c "$loose"
link FDBTEST.EXE

# 同じ 2 本を、イメージの写しを XMS に持つ入出力 (imgcache) を通す形で (試験 fdmem)
cc src/core/dimg.c "$strict"
cc src/dos/dosio.c "$strict"
cc src/dos/imgcache.c "$strict"
cc src/dos/xms.c "$strict"
cc src/dos/xmsasm.S ""
cc tests/imgdump/imgdump.c "$loose"
cc tests/imgdump/plat_dos.c "$loose -DIMG_IN_MEMORY"
link IMGDUMPM.EXE

cc src/core/dimg.c "$strict"
cc src/core/fdbios.c "$strict"
cc src/dos/dosio.c "$strict"
cc src/dos/imgcache.c "$strict"
cc src/dos/xms.c "$strict"
cc src/dos/xmsasm.S ""
cc tests/fdbios/fdbtest.c "$loose -DIMG_IN_MEMORY"
link FDBTESTM.EXE

cc src/mon/mon.c "$strict"
cc src/mon/monmem.c "$strict"
cc_r0 src/mon/mon_r0.c
cc_r0 src/mon/v30_r0.c
cc src/mon/monasm.S ""
cc src/dos/xms.c "$strict"
cc src/dos/xmsasm.S ""
cc tests/monprobe/monprobe.c "$loose"
cc_r0 tests/monprobe/probe_r0.c
cc tests/monprobe/guest.S ""
cc tests/monprobe/hosthelp.S ""
link MONPROBE.EXE

cc src/core/dimg.c "$strict"
cc src/core/fdbios.c "$strict"
cc src/dos/dosio.c "$strict"
cc src/dos/imgcache.c "$strict"
cc src/dos/xms.c "$strict"
cc src/dos/xmsasm.S ""
cc src/dos/pio.S ""
cc src/dos/romtrace.S ""
cc src/dos/kbdtap.S ""
cc src/mon/mon.c "$strict"
cc src/mon/monmem.c "$strict"
cc_r0 src/mon/mon_r0.c
cc_r0 src/mon/v30_r0.c
cc src/mon/monasm.S ""
cc_r0 src/dos/vbm_r0.c
cc src/core/png.c "$strict"
cc src/core/jis.c "$strict"
cc src/core/optval.c "$strict"
cc src/dos/shot.c "$strict"
# UI の文言 (UTF-8) を Shift-JIS のヘッダにする。生成物は $out に置き、-I $out で見つける
python3 "$root/tools/mktext.py" "$root/src/dos/ui_text.txt" "$out/ui_text.h"
cc src/dos/ui.c "$strict"
cc src/dos/menu.c "$strict"
cc src/dos/log.c "$strict"
cc src/dos/vbm98.c "$strict"
link VBM98.EXE

ia16-elf-gcc -c "$root/tests/boot/ipl.S" -o "$out/ipl.o"
ia16-elf-ld -Ttext=0 --oformat=binary -o "$out/IPL.BIN" "$out/ipl.o"
ls -l "$out/IPL.BIN" | awk '{print $5, "bytes  IPL.BIN"}'
ia16-elf-gcc -c -DIPL_2DD "$root/tests/boot/ipl.S" -o "$out/ipl2dd.o"
ia16-elf-ld -Ttext=0 --oformat=binary -o "$out/IPL2DD.BIN" "$out/ipl2dd.o"
ls -l "$out/IPL2DD.BIN" | awk '{print $5, "bytes  IPL2DD.BIN"}'
ia16-elf-gcc -c "$root/tests/boot/hdbipl.S" -o "$out/hdbipl.o"
ia16-elf-ld -Ttext=0 --oformat=binary -o "$out/HDBIPL.BIN" "$out/hdbipl.o"
ls -l "$out/HDBIPL.BIN" | awk '{print $5, "bytes  HDBIPL.BIN"}'
ia16-elf-gcc -c "$root/tests/boot/hosttsr.S" -o "$out/hosttsr.o"
ia16-elf-ld -Ttext=0x100 --oformat=binary -o "$out/HOSTTSR.COM" "$out/hosttsr.o"
ls -l "$out/HOSTTSR.COM" | awk '{print $5, "bytes  HOSTTSR.COM"}'
ia16-elf-gcc -c "$root/tests/boot/dmard.S" -o "$out/dmard.o"
ia16-elf-ld -Ttext=0x100 --oformat=binary -o "$out/DMARD.COM" "$out/dmard.o"
ls -l "$out/DMARD.COM" | awk '{print $5, "bytes  DMARD.COM"}'
ia16-elf-gcc -c "$root/tests/boot/pageset.S" -o "$out/pageset.o"
ia16-elf-ld -Ttext=0x100 --oformat=binary -o "$out/PAGESET.COM" "$out/pageset.o"
ls -l "$out/PAGESET.COM" | awk '{print $5, "bytes  PAGESET.COM"}'
ia16-elf-gcc -c "$root/tests/boot/tvdump.S" -o "$out/tvdump.o"
ia16-elf-ld -Ttext=0x100 --oformat=binary -o "$out/TVDUMP.COM" "$out/tvdump.o"
ls -l "$out/TVDUMP.COM" | awk '{print $5, "bytes  TVDUMP.COM"}'
ia16-elf-gcc -c "$root/tests/boot/faultipl.S" -o "$out/faultipl.o"
ia16-elf-ld -Ttext=0 --oformat=binary -o "$out/FAULTIPL.BIN" "$out/faultipl.o"
ls -l "$out/FAULTIPL.BIN" | awk '{print $5, "bytes  FAULTIPL.BIN"}'
ia16-elf-gcc -c "$root/tests/boot/isripl.S" -o "$out/isripl.o"
ia16-elf-ld -Ttext=0 --oformat=binary -o "$out/ISRIPL.BIN" "$out/isripl.o"
ls -l "$out/ISRIPL.BIN" | awk '{print $5, "bytes  ISRIPL.BIN"}'
ia16-elf-gcc -c -DHALT "$root/tests/boot/isripl.S" -o "$out/isrhlt.o"
ia16-elf-ld -Ttext=0 --oformat=binary -o "$out/ISRHLT.BIN" "$out/isrhlt.o"
ls -l "$out/ISRHLT.BIN" | awk '{print $5, "bytes  ISRHLT.BIN"}'
ia16-elf-gcc -c -DRESET "$root/tests/boot/isripl.S" -o "$out/isrrst.o"
ia16-elf-ld -Ttext=0 --oformat=binary -o "$out/ISRRST.BIN" "$out/isrrst.o"
ls -l "$out/ISRRST.BIN" | awk '{print $5, "bytes  ISRRST.BIN"}'
ia16-elf-gcc -c -DFAULT "$root/tests/boot/isripl.S" -o "$out/isrflt.o"
ia16-elf-ld -Ttext=0 --oformat=binary -o "$out/ISRFLT.BIN" "$out/isrflt.o"
ls -l "$out/ISRFLT.BIN" | awk '{print $5, "bytes  ISRFLT.BIN"}'
ia16-elf-gcc -c "$root/tests/boot/keyipl.S" -o "$out/keyipl.o"
ia16-elf-ld -Ttext=0 --oformat=binary -o "$out/KEYIPL.BIN" "$out/keyipl.o"
ls -l "$out/KEYIPL.BIN" | awk '{print $5, "bytes  KEYIPL.BIN"}'
ia16-elf-gcc -c "$root/tests/boot/page0ipl.S" -o "$out/page0ipl.o"
ia16-elf-ld -Ttext=0 --oformat=binary -o "$out/PAGE0IPL.BIN" "$out/page0ipl.o"
ls -l "$out/PAGE0IPL.BIN" | awk '{print $5, "bytes  PAGE0IPL.BIN"}'
ia16-elf-gcc -c "$root/tests/boot/deferipl.S" -o "$out/deferipl.o"
ia16-elf-ld -Ttext=0 --oformat=binary -o "$out/DEFERIPL.BIN" "$out/deferipl.o"
ls -l "$out/DEFERIPL.BIN" | awk '{print $5, "bytes  DEFERIPL.BIN"}'
ia16-elf-gcc -c "$root/tests/boot/vsyncipl.S" -o "$out/vsyncipl.o"
ia16-elf-ld -Ttext=0 --oformat=binary -o "$out/VSYNCIPL.BIN" "$out/vsyncipl.o"
ls -l "$out/VSYNCIPL.BIN" | awk '{print $5, "bytes  VSYNCIPL.BIN"}'
ia16-elf-gcc -c -DONCE "$root/tests/boot/vsyncipl.S" -o "$out/vsync1.o"
ia16-elf-ld -Ttext=0 --oformat=binary -o "$out/VSYNC1.BIN" "$out/vsync1.o"
ls -l "$out/VSYNC1.BIN" | awk '{print $5, "bytes  VSYNC1.BIN"}'
ia16-elf-gcc -c -DONCE -DLATE "$root/tests/boot/vsyncipl.S" -o "$out/vsyncl.o"
ia16-elf-ld -Ttext=0 --oformat=binary -o "$out/VSYNCL.BIN" "$out/vsyncl.o"
ls -l "$out/VSYNCL.BIN" | awk '{print $5, "bytes  VSYNCL.BIN"}'
ia16-elf-gcc -c -DHOLD "$root/tests/boot/vsyncipl.S" -o "$out/vsynch.o"
ia16-elf-ld -Ttext=0 --oformat=binary -o "$out/VSYNCH.BIN" "$out/vsynch.o"
ls -l "$out/VSYNCH.BIN" | awk '{print $5, "bytes  VSYNCH.BIN"}'
ia16-elf-gcc -c -DHOLD -DKEYED "$root/tests/boot/vsyncipl.S" -o "$out/vsynck.o"
ia16-elf-ld -Ttext=0 --oformat=binary -o "$out/VSYNCK.BIN" "$out/vsynck.o"
ls -l "$out/VSYNCK.BIN" | awk '{print $5, "bytes  VSYNCK.BIN"}'
ia16-elf-gcc -c "$root/tests/boot/vswait.S" -o "$out/vswait.o"
ia16-elf-ld -Ttext=0x100 --oformat=binary -o "$out/VSWAIT.COM" "$out/vswait.o"
ls -l "$out/VSWAIT.COM" | awk '{print $5, "bytes  VSWAIT.COM"}'
ia16-elf-gcc -c "$root/tests/boot/wrapipl.S" -o "$out/wrapipl.o"
ia16-elf-ld -Ttext=0 --oformat=binary -o "$out/WRAPIPL.BIN" "$out/wrapipl.o"
ls -l "$out/WRAPIPL.BIN" | awk '{print $5, "bytes  WRAPIPL.BIN"}'
ia16-elf-gcc -c "$root/tests/boot/vramipl.S" -o "$out/vramipl.o"
ia16-elf-ld -Ttext=0 --oformat=binary -o "$out/VRAMIPL.BIN" "$out/vramipl.o"
ls -l "$out/VRAMIPL.BIN" | awk '{print $5, "bytes  VRAMIPL.BIN"}'
ia16-elf-gcc -c "$root/tests/boot/shotipl.S" -o "$out/shotipl.o"
ia16-elf-ld -Ttext=0 --oformat=binary -o "$out/SHOTIPL.BIN" "$out/shotipl.o"
ls -l "$out/SHOTIPL.BIN" | awk '{print $5, "bytes  SHOTIPL.BIN"}'
ia16-elf-gcc -c -DDIRECT400 "$root/tests/boot/shotipl.S" -o "$out/shot400.o"
ia16-elf-ld -Ttext=0 --oformat=binary -o "$out/SHOT400.BIN" "$out/shot400.o"
ls -l "$out/SHOT400.BIN" | awk '{print $5, "bytes  SHOT400.BIN"}'
ia16-elf-gcc -c -DPAGE1 "$root/tests/boot/shotipl.S" -o "$out/shotpg1.o"
ia16-elf-ld -Ttext=0 --oformat=binary -o "$out/SHOTPG1.BIN" "$out/shotpg1.o"
ls -l "$out/SHOTPG1.BIN" | awk '{print $5, "bytes  SHOTPG1.BIN"}'
ia16-elf-gcc -c -DTCR "$root/tests/boot/shotipl.S" -o "$out/shottcr.o"
ia16-elf-ld -Ttext=0 --oformat=binary -o "$out/SHOTTCR.BIN" "$out/shottcr.o"
ls -l "$out/SHOTTCR.BIN" | awk '{print $5, "bytes  SHOTTCR.BIN"}'
ia16-elf-gcc -c -DTCR -DTCRKEEP "$root/tests/boot/shotipl.S" -o "$out/shottcrk.o"
ia16-elf-ld -Ttext=0 --oformat=binary -o "$out/SHOTTCRK.BIN" "$out/shottcrk.o"
ls -l "$out/SHOTTCRK.BIN" | awk '{print $5, "bytes  SHOTTCRK.BIN"}'
ia16-elf-gcc -c -DKAC "$root/tests/boot/shotipl.S" -o "$out/shotkac.o"
ia16-elf-ld -Ttext=0 --oformat=binary -o "$out/SHOTKAC.BIN" "$out/shotkac.o"
ls -l "$out/SHOTKAC.BIN" | awk '{print $5, "bytes  SHOTKAC.BIN"}'
ia16-elf-gcc -c -DFONT6 "$root/tests/boot/shotipl.S" -o "$out/shotf6.o"
ia16-elf-ld -Ttext=0 --oformat=binary -o "$out/SHOTF6.BIN" "$out/shotf6.o"
ls -l "$out/SHOTF6.BIN" | awk '{print $5, "bytes  SHOTF6.BIN"}'
ia16-elf-gcc -c -DMONO "$root/tests/boot/shotipl.S" -o "$out/shotmono.o"
ia16-elf-ld -Ttext=0 --oformat=binary -o "$out/SHOTMONO.BIN" "$out/shotmono.o"
ls -l "$out/SHOTMONO.BIN" | awk '{print $5, "bytes  SHOTMONO.BIN"}'
ia16-elf-gcc -c "$root/tests/boot/textipl.S" -o "$out/text20.o"
ia16-elf-ld -Ttext=0 --oformat=binary -o "$out/TEXT20.BIN" "$out/text20.o"
ls -l "$out/TEXT20.BIN" | awk '{print $5, "bytes  TEXT20.BIN"}'
ia16-elf-gcc -c -DDIRECT "$root/tests/boot/textipl.S" -o "$out/text20d.o"
ia16-elf-ld -Ttext=0 --oformat=binary -o "$out/TEXT20D.BIN" "$out/text20d.o"
ls -l "$out/TEXT20D.BIN" | awk '{print $5, "bytes  TEXT20D.BIN"}'
ia16-elf-gcc -c "$root/tests/boot/memipl.S" -o "$out/memipl.o"
ia16-elf-ld -Ttext=0 --oformat=binary -o "$out/MEMIPL.BIN" "$out/memipl.o"
ls -l "$out/MEMIPL.BIN" | awk '{print $5, "bytes  MEMIPL.BIN"}'
ia16-elf-gcc -c "$root/tests/boot/mediaipl.S" -o "$out/mediaipl.o"
ia16-elf-ld -Ttext=0 --oformat=binary -o "$out/MEDIAIPL.BIN" "$out/mediaipl.o"
ls -l "$out/MEDIAIPL.BIN" | awk '{print $5, "bytes  MEDIAIPL.BIN"}'
ia16-elf-gcc -c -DOWN "$root/tests/boot/mediaipl.S" -o "$out/mediaown.o"
ia16-elf-ld -Ttext=0 --oformat=binary -o "$out/MEDIAOWN.BIN" "$out/mediaown.o"
ls -l "$out/MEDIAOWN.BIN" | awk '{print $5, "bytes  MEDIAOWN.BIN"}'
ia16-elf-gcc -c "$root/tests/boot/planerd.S" -o "$out/planerd.o"
ia16-elf-ld -Ttext=0x100 --oformat=binary -o "$out/PLANERD.COM" "$out/planerd.o"
ls -l "$out/PLANERD.COM" | awk '{print $5, "bytes  PLANERD.COM"}'
ia16-elf-gcc -c "$root/tests/boot/clkipl.S" -o "$out/clkipl.o"
ia16-elf-ld -Ttext=0 --oformat=binary -o "$out/CLKIPL.BIN" "$out/clkipl.o"
ls -l "$out/CLKIPL.BIN" | awk '{print $5, "bytes  CLKIPL.BIN"}'
ia16-elf-gcc -c "$root/tests/boot/clkrd.S" -o "$out/clkrd.o"
ia16-elf-ld -Ttext=0x100 --oformat=binary -o "$out/CLKRD.COM" "$out/clkrd.o"
ls -l "$out/CLKRD.COM" | awk '{print $5, "bytes  CLKRD.COM"}'
python3 "$root/tools/mkdoc.py" "$root/README.md" "$root/src/dos/vbm98.c" "$out/VBM98.DOC"
ls -l "$out/VBM98.DOC" | awk '{print $5, "bytes  VBM98.DOC"}'
python3 "$root/tools/mkdoc.py" "$root/STATUS.md" "$root/src/dos/vbm98.c" "$out/STATUS.DOC"
ls -l "$out/STATUS.DOC" | awk '{print $5, "bytes  STATUS.DOC"}'
python3 "$root/tools/mkdoc.py" "$root/CHANGELOG.md" "$root/src/dos/vbm98.c" "$out/CHANGES.DOC"
ls -l "$out/CHANGES.DOC" | awk '{print $5, "bytes  CHANGES.DOC"}'
