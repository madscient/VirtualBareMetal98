/* ページ表の構築。リアルモードで動き、far ポインタで表を書く */
#include <i86.h>
#include "mon.h"

#define PTE_FLAGS   7UL        /* 存在・書き込み可・ユーザー */
#define PAGE_SIZE   0x1000UL
#define GUEST_TOP   0xA0000UL

enum { T_PD, T_HOST, T_GUEST, T_ALIAS };

/*
 * ゲストの 100000h〜10FFFFh は 00000h〜0FFFFh と同じページに写す。PC-9801VM の V30 には A20 が無く、FFFF:0010 以上は
 * 0 番地からに当たる。EXEPACK の展開部のように、これに頼るソフトがある (design.md §3・§12)。0〜Fh 番の項を書く所
 * (monmem_build・monmem_map・monmem_page0) は、どれも写し先の項を一緒に書く
 */
#define WRAP_FIRST  0x100
#define WRAP_PAGES  0x10

static u32 tables;

static FARTEXT void __far mirror(u32 __far *pt_guest, u16 n)
{
    if (n < WRAP_PAGES)
        pt_guest[WRAP_FIRST + n] = pt_guest[n];
}

static FARTEXT u32 __far * __far table(u16 n)
{
    u32 p = tables + (u32)n * PAGE_SIZE;

    return MK_FP((u16)(p >> 4), 0);
}

FARTEXT void __far monmem_build(struct mon_paging *pg, u32 tables_phys, u32 guest_phys)
{
    u32 __far *pd;
    u32 __far *pt_host;
    u32 __far *pt_guest;
    u32 __far *pt_alias;
    u32 lin;
    u16 i;

    tables = tables_phys;
    pd = table(T_PD);
    pt_host = table(T_HOST);
    pt_guest = table(T_GUEST);
    pt_alias = table(T_ALIAS);
    for (i = 0; i < 1024; i++) {
        lin = (u32)i << 12;
        pd[i] = 0;
        pt_host[i] = lin | PTE_FLAGS;
        pt_alias[i] = lin | PTE_FLAGS;
        pt_guest[i] = ((guest_phys && lin < GUEST_TOP) ? guest_phys + lin : lin) | PTE_FLAGS;
    }
    for (i = 0; i < WRAP_PAGES; i++)
        mirror(pt_guest, i);
    /* 起動の瞬間は恒等写像。ゲスト向けへの切り替えは monasm.S が行う */
    pd[0] = (tables_phys + T_HOST * PAGE_SIZE) | PTE_FLAGS;
    pd[MON_ALIAS_BASE >> 22] = (tables_phys + T_ALIAS * PAGE_SIZE) | PTE_FLAGS;
    pg->pd_phys = tables_phys;
    pg->pde0_host = (tables_phys + T_HOST * PAGE_SIZE) | PTE_FLAGS;
    pg->pde0_guest = (tables_phys + T_GUEST * PAGE_SIZE) | PTE_FLAGS;
}

FARTEXT void __far monmem_map(u32 lin, u32 phys)
{
    u32 __far *pt_guest = table(T_GUEST);

    pt_guest[(u16)(lin >> 12)] = (phys & ~0xFFFUL) | PTE_FLAGS;
    mirror(pt_guest, (u16)(lin >> 12));
}

FARTEXT void __far monmem_page0(u32 home_phys, u32 save_phys)
{
    u32 __far *pt_host = table(T_HOST);
    u32 __far *pt_guest = table(T_GUEST);

    pt_guest[0] = pt_host[0];
    mirror(pt_guest, 0);
    pt_guest[(u16)(MON_PAGE0_HOME >> 12)] = (home_phys & ~0xFFFUL) | PTE_FLAGS;
    pt_guest[(u16)(MON_PAGE0_SAVE >> 12)] = (save_phys & ~0xFFFUL) | PTE_FLAGS;
}

FARTEXT int __far monmem_host_same(u32 lin)
{
    u32 __far *pt_host = table(T_HOST);

    return (pt_host[(u16)(lin >> 12)] & ~0xFFFUL) == (lin & ~0xFFFUL);
}
