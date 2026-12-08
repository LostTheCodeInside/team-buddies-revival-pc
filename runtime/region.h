// region.h - the game's RAM and code addresses the runtime names, by the build of the game this program was
// recompiled from. The runtime's sources name the USA build's addresses (SLUS-00869); ra() gives the same place
// in the build at hand: itself on the USA build, the European build's otherwise (SCES-02986: region_pal.inc,
// SCES-01923: region_sces01923.inc). rec_region.h is written by the recompiler next to the recompiled code
// (TB_REGION_PAL, TB_REGION_TABLE: the table's file; code recompiled before it named one is SCES-02986's).
#pragma once
#include "rec.h"
#include "rec_region.h"

#if TB_REGION_PAL
#ifndef TB_REGION_TABLE
#define TB_REGION_TABLE "region_pal.inc"
#endif
struct RegionAddr { u32 usa, here; };
static constexpr RegionAddr k_region_addrs[] = {
#include TB_REGION_TABLE
};
constexpr u32 ra(u32 usa) {
    for (const RegionAddr& r : k_region_addrs)
        if (r.usa == usa) return r.here;
    return usa;
}
#else
constexpr u32 ra(u32 usa) { return usa; }
#endif
