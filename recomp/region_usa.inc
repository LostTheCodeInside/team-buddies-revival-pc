// region_usa.inc - the recompiler's patch tables for the USA build of the game (SLUS-00869): the addresses of
// the code they change and the immediates they look for are this build's. Included by recomp.cpp (namespace
// usa); region_pal.inc is the same for the European build, made from this file by tools/region_pal.py.

// Runtime hooks called when a game function returns (declared in runtime/rec.h), for port options that change
// what the game computes. ENG 800AAA14 builds the view frustum's planes; the widescreen hack opens the side ones.
static const RetHook k_return_hooks[] = {
    {"ENG", 0x800AAA14u, "rt_hook_frustum_planes"},
};

// More than four players (runtime/six.cpp, switch g_six). The game's tables hold four, so its code is patched
// here: with g_six off every patched statement computes what the game's own code does (offline: also the two
// bases_online lines, which act only online).
// A patch changes the C emitted for one instruction: `from` (once in it) becomes `to`; without `from`, `to` runs
// after the instruction.
static Patch k_patches[] = {
    // neutral teams start at 6 instead of 4
    {"ENG", 0x8006D108u, "+ 4u", "+ (g_six ? 6u : 4u)"},
    {"ENG", 0x8006D290u, "+ 4u", "+ (g_six ? 6u : 4u)"},
    {"ENG", 0x8006D514u, "+ 4u", "+ (g_six ? 6u : 4u)"},
    {"ENG", 0x8006D554u, "+ 4u", "+ (g_six ? 6u : 4u)"},
    {"ENG", 0x8006D2BCu, "- 20504u", "- (g_six ? 20048u : 20504u)"},
    {"ENG", 0x8006D348u, "- 20504u", "- (g_six ? 20048u : 20504u)"},
    {"ENG", 0x8006D2C0u, "- 912u", "- (g_six ? 1368u : 912u)"},
    // CAPTURE: two neutral groups (six.cpp six_groups): the count the teams are set up with, the loop over the groups,
    // the units of the level kept (groups below this number), and the other kinds' entries of the groups left out
    {"ENG", 0x8006D100u, "(u32)mem_read16(c->r[22])", "(g_six ? six_groups(mem_read16(c->r[22])) : (u32)mem_read16(c->r[22]))"},
    {"ENG", 0x8006D318u, "(u32)mem_read16(c->r[22])", "(g_six ? six_groups(mem_read16(c->r[22])) : (u32)mem_read16(c->r[22]))"},
    {"ENG", 0x8006D3A8u, "mem_read32((c->r[2] - 15584u))", "(g_six ? six_groups(mem_read32((c->r[2] - 15584u))) : mem_read32((c->r[2] - 15584u)))"},
    {"ENG", 0x8006D500u, nullptr, "if (g_six && six_dropped(mem_read8(c->r[17] + 2u))) goto L_8006D55C;"},
    // and the zones of the groups: the team a unit is checked with (s2, team +52), as with four players
    {"GAME", 0x800EA4F0u, nullptr, "if (g_six) c->r[18] = six_zone_team(c->r[18]);"},
    // BATTLE SELECT's list of maps is in: online with 3-6 players Battle Hill too (six.cpp)
    {"MNU", 0x800CC0E4u, nullptr, "six_menu_maps(); maps_table();"},
    {"SYS", 0x8003C508u, nullptr, "cd_dat_load(c->r[16]);"},   // 8003C4E0 loads BUDDIES.DAT entry s0 (cdrom.cpp)
    // the map's bases and the teams' first units: copies with a base and a row for every team (also on Battle Hill
    // online with 3 or 4 teams: six_hill, set at the level's objects by six_hill_level)
    {"GAME", 0x800E2F58u, nullptr, "if (g_six || six_hill()) six_bases(c);"},
    {"ENG", 0x8006EC10u, nullptr, "if (g_six) six_perm(c);"},
    // online, every battle: the order in which the teams get the bases (six.cpp: bases_online); 8006EC18 is on the way
    // of every battle type, 8006ED48 after the loop over the teams
    {"ENG", 0x8006EC18u, nullptr, "if (netplay_active()) bases_online(c);"},
    {"ENG", 0x8006ED48u, nullptr, "if (netplay_active()) bases_online_end(c);"},
    // the ground's animation records: room for the pads of 6 added bases (4 records of 16 bytes each)
    {"ENG", 0x800A6138u, nullptr, "if (g_six || six_hill()) c->r[4] = c->r[4] + 384u;"},
    // the level's objects: a house and a flag pole for every added base
    {"ENG", 0x800A5BC0u, nullptr, "if (g_six || six_hill_level()) six_objects(c);"},
    {"ENG", 0x800A5CB8u, "c->r[16] =", "if (g_six || six_hill()) six_record(c); c->r[16] ="},
    {"ENG", 0x800A5DF4u, "c->r[4] =", "if (g_six || six_hill()) six_records_end(c); c->r[4] ="},
    {"ENG", 0x800A61FCu, nullptr, "if (g_six || six_hill()) six_ground();"},
    {"GAME", 0x800E3214u, nullptr, "if (g_six || six_hill()) six_house(c);"},
    // the level's crate drop zones: one for every added base, where the map gives each of its own one
    {"GAME", 0x800E2034u, nullptr, "if (g_six) c->r[18] = six_zones(c->r[2]);"},
    // the count of player teams at a battle's start
    {"ENG", 0x800A2424u, "0x2u", "(g_six ? 0x6u : 0x2u)"},
    {"ENG", 0x800A243Cu, "mem_write32(", "if (!g_six) mem_write32("},
    // loops over players, cameras, views and kill rows
    {"ENG", 0x8009D0FCu, "0x4u", "(g_six ? 0x6u : 0x4u)"},
    {"ENG", 0x8009E5C8u, "0x3u", "(g_six ? 0x5u : 0x3u)"},
    {"ENG", 0x8009F6FCu, "0x4u", "(g_six ? 0x6u : 0x4u)"},
    {"ENG", 0x800AA7E4u, "0x2Du", "(g_six ? 0x3Fu : 0x2Du)"},
    {"ENG", 0x800A4D68u, "0x4u", "(g_six ? 0x6u : 0x4u)"},
    {"ENG", 0x80078360u, "< 4)", "< (g_six ? 6 : 4))"},
    {"ENG", 0x800783DCu, "< 4)", "< (g_six ? 6 : 4))"},
    {"ENG", 0x800784D8u, "< 4)", "< (g_six ? 6 : 4))"},
    {"ENG", 0x80078DB4u, "< 4)", "< (g_six ? 6 : 4))"},
    // a kill row holds four victims: teams 5 and 6 as victims have a table of their own
    {"ENG", 0x8007840Cu, "c->r[2] =", "if (g_six) six_kill(c); c->r[2] ="},
    {"ENG", 0x800A4228u, "(u32)mem_read16(c->r[17])", "(g_six ? six_kills(c) : (u32)mem_read16(c->r[17]))"},
    // the awards: the game's hold four teams, six.cpp's six
    {"ENG", 0x80078600u, "c->r[29] = c->r[29] - 224u;", "if (g_six) { six_awards(c->r[4]); return; } c->r[29] = c->r[29] - 224u;"},
    // pads
    {"SYS", 0x80040A04u, "c->r[2] =", "if (g_six) six_pads(); c->r[2] ="},
    // the options of a player (button layout, vibration, cameras): players 5 and 6 have their own copy
    {"SYS", 0x80042968u, "c->r[2] + 12u", "c->r[2] + 12u + (g_six ? six_options(c->r[4]) : 0u)"},
    {"SYS", 0x800427C8u, nullptr, "if (g_six) six_options_init();"},
    {"SYS", 0x80042CF4u, "< 0x4u", "< (g_six ? 6u : 4u)"},
    {"SYS", 0x80042D08u, "c->r[2] + c->r[5]", "c->r[2] + c->r[5] + (g_six ? six_options(c->r[5]) : 0u)"},
    {"SYS", 0x80042D14u, nullptr, "if (g_six) six_camera_all(c->r[4]);"},
    // a battle's start puts every player's camera back to normal (ENG 800A1FD4 loop): players 5 and 6 too, or
    // they keep the results' end camera (letterbox, no HUD) for the whole next battle
    {"ENG", 0x800A2128u, "(s32)c->r[17] < 4", "(s32)c->r[17] < (g_six ? 6 : 4)"},
    {"ENG", 0x8009DAF8u, "c->r[3] + c->r[2]", "c->r[3] + c->r[2] + (g_six ? six_options(c->r[2] >> 2) : 0u)"},
    {"ENG", 0x8009E530u, "c->r[3] + c->r[2]", "c->r[3] + c->r[2] + (g_six ? six_options(c->r[2]) : 0u)"},
    {"ENG", 0x8009E574u, "c->r[2] + c->r[3]", "c->r[2] + c->r[3] + (g_six ? six_options(c->r[3]) : 0u)"},
    {"ENG", 0x800ACED0u, "c->r[30] + c->r[2]", "c->r[30] + c->r[2] + (g_six ? six_options(c->r[30]) : 0u)"},
    {"ENG", 0x800AD00Cu, "c->r[30] + c->r[2]", "c->r[30] + c->r[2] + (g_six ? six_options(c->r[30]) : 0u)"},
    {"ENG", 0x800AD040u, "c->r[2] + c->r[30]", "c->r[2] + c->r[30] + (g_six ? six_options(c->r[30]) : 0u)"},
    {"ENG", 0x800AD068u, "c->r[2] + c->r[30]", "c->r[2] + c->r[30] + (g_six ? six_options(c->r[30]) : 0u)"},
    {"ENG", 0x800AD7B0u, "c->r[30] << 2", "(c->r[30] << 2) + (g_six ? six_options(c->r[30]) : 0u)"},
    // the end of a battle and its set-up stop the motors of four pads
    {"GAME", 0x800EE744u, nullptr, "if (g_six) six_motors_off();"},
    {"ENG", 0x800A2658u, nullptr, "if (g_six) six_motors_off();"},
    // a crate with a buddy: the 24 places for units (below) are shared by five or six teams
    {"ENG", 0x800713C4u, nullptr, "if (g_six && !six_room(c->r[17])) c->r[3] = 0;"},
    // a team filled up (BOMB-BALL: 3 at the start and after a goal) gets its share of the 24 places at most, and no unit
    // comes out of an object (ENG 80064B18) when no place is left
    {"ENG", 0x800779E8u, "c->r[5] + 0u", "(g_six ? six_fill(c) : c->r[5] + 0u)"},
    {"ENG", 0x80064D08u, nullptr, "if (g_six && six_full()) goto L_80064D54;"},
    {"ENG", 0x80064D44u, nullptr, "if (g_six && six_full()) goto L_80064D54;"},
    // Four Fords, a 47th map (file 46) in BATTLE SELECT (runtime/cdrom.cpp: built at start from the disc): the map list
    // wraps after it for death match (the other types' lists end at 45 as before), and wherever the menu looks a map
    // up (its levels, whether it is open, its name) file 46 is Quarry's (file 6), death match only; picking it stores
    // file 6 and has Quarry's level read from the built one
    {"MNU", 0x800C926Cu, "0x2Du", "extra_last_menu()"},
    {"MNU", 0x800C98F8u, "0x2Du", "extra_last_menu()"},
    {"MNU", 0x800C9994u, "0x2Du", "extra_last_menu()"},
    {"MNU", 0x800CC18Cu, "0x2Du", "extra_last(c->r[5])"},   // 800CC158 / 800CC280: the next / previous map of type a1
    {"MNU", 0x800CC268u, "0x2Du", "extra_last(c->r[5])"},
    {"MNU", 0x800CC2B8u, "0x2Du", "extra_last(c->r[5])"},
    {"MNU", 0x800CC260u, "0x2Eu", "(extra_last(c->r[5]) + 1u)"},
    {"MNU", 0x800CC384u, "0x2Eu", "(extra_last(c->r[5]) + 1u)"},
    {"MNU", 0x800CC19Cu, "c->r[7] << 2", "extra_rec(c->r[7]) << 2"},
    {"MNU", 0x800CC2C0u, "c->r[7] << 2", "extra_rec(c->r[7]) << 2"},
    {"MNU", 0x800CC1A8u, "c->r[7] + c->r[17]", "extra_file(c->r[7]) + c->r[17]"},
    {"MNU", 0x800CC2CCu, "c->r[7] + c->r[17]", "extra_file(c->r[7]) + c->r[17]"},
    {"MNU", 0x800CC1ECu, "(u32)mem_read8((c->r[3] + 1u))", "extra_type(c->r[7], (u32)mem_read8((c->r[3] + 1u)))"},
    {"MNU", 0x800CC310u, "(u32)mem_read8((c->r[3] + 1u))", "extra_type(c->r[7], (u32)mem_read8((c->r[3] + 1u)))"},
    {"MNU", 0x800CC0FCu, "c->r[4] << 2", "extra_rec(c->r[4]) << 2"},
    {"MNU", 0x800C9444u, "(u32)mem_read16((c->r[30] - 3182u))", "extra_file((u32)mem_read16((c->r[30] - 3182u)))"},
    {"MNU", 0x800C94F0u, "mem_write16(", "if (g_extra) extra_pick(c); mem_write16("},
    {"ENG", 0x8006DDD0u, "c->r[16] = c->r[5] + 0u;", "zones_levels(c); c->r[16] = c->r[5] + 0u;"},   // a custom level's crate zones
    {"MNU", 0x800C9E44u, nullptr, "if (g_extra) extra_label(c);"},
    {"EXE", 0x8001A1DCu, "mem_write16(", "if (g_extra) extra_off(); mem_write16("},
    {"SYS", 0x8004253Cu, "mem_write16(", "if (g_extra) extra_off(); mem_write16("},
    {"MNU", 0x800C3660u, "mem_write16(", "if (g_extra) extra_off(); mem_write16("},
    {"MNU", 0x800C4ED8u, "mem_write16(", "if (g_extra) extra_off(); mem_write16("},
    {"MNU", 0x800CB40Cu, "mem_write16(", "if (g_extra) extra_off(); mem_write16("},
    {"ROT", 0x800C26FCu, "mem_write16(", "if (g_extra) extra_off(); mem_write16("},
    {"ROT", 0x800C2750u, "mem_write16(", "if (g_extra) extra_off(); mem_write16("},
    {"ROT", 0x800C282Cu, "mem_write16(", "if (g_extra) extra_off(); mem_write16("},
    {"ROT", 0x800C87D0u, "mem_write16(", "if (g_extra) extra_off(); mem_write16("},
    // the units (buddies and ghosts): the game has 16 places at 80110058 and no RAM after them, so with g_six they live
    // at SIX_UNITS (runtime/rec.h), 24 places: six teams of four. Every function that finds a unit from its place number
    // (unit = 80110058 + place * 932) gets the new address; the list gets 24 places, the units 8 more colour tables
    // (CLUTs), and the loops that make and unmake them at the start and end of the game run over 24.
    {"ENG", 0x80089550u, "c->r[2] + 88u", "(g_six ? SIX_UNITS : c->r[2] + 88u)"},
    {"ENG", 0x80089CACu, "c->r[2] + 88u", "(g_six ? SIX_UNITS : c->r[2] + 88u)"},
    {"GAME", 0x800E0FB0u, "c->r[2] + 88u", "(g_six ? SIX_UNITS : c->r[2] + 88u)"},
    {"GAME", 0x800E11ACu, "c->r[4] + 88u", "(g_six ? SIX_UNITS : c->r[4] + 88u)"},
    {"GAME", 0x800E145Cu, "c->r[3] + 88u", "(g_six ? SIX_UNITS : c->r[3] + 88u)"},
    {"GAME", 0x800E1520u, "c->r[2] + 88u", "(g_six ? SIX_UNITS : c->r[2] + 88u)"},
    {"GAME", 0x800E1914u, "c->r[3] + 88u", "(g_six ? SIX_UNITS : c->r[3] + 88u)"},
    {"GAME", 0x800E1BF8u, "c->r[2] + 88u", "(g_six ? SIX_UNITS : c->r[2] + 88u)"},
    {"GAME", 0x800E1E1Cu, "c->r[2] + 88u", "(g_six ? SIX_UNITS : c->r[2] + 88u)"},
    {"GAME", 0x800E1E70u, "c->r[2] + 88u", "(g_six ? SIX_UNITS : c->r[2] + 88u)"},
    {"TUTO", 0x80119EA0u, "c->r[2] + 88u", "(g_six ? SIX_UNITS : c->r[2] + 88u)"},
    {"TUTO", 0x8011A04Cu, "c->r[2] + 88u", "(g_six ? SIX_UNITS : c->r[2] + 88u)"},
    {"TUTO", 0x8011AEBCu, "c->r[2] + 88u", "(g_six ? SIX_UNITS : c->r[2] + 88u)"},
    {"TUTO", 0x8011B1DCu, "c->r[2] + 88u", "(g_six ? SIX_UNITS : c->r[2] + 88u)"},
    {"GAME", 0x800E0F50u, "0x10u", "(g_six ? SIX_UNIT_PLACES : 0x10u)"},
    {"GAME", 0x800E0FA0u, "0x21u", "((g_six ? SIX_UNIT_PLACES : 0x10u) + 8u + NPC_PLACES)"},   // and the placed units' (below)
    {"GAME", 0x800E0FA8u, "0xFu", "(g_six ? SIX_UNIT_PLACES - 1u : 0xFu)"},
    {"GAME", 0x800E1E20u, "0xFu", "(g_six ? SIX_UNIT_PLACES - 1u : 0xFu)"},
    {"GAME", 0x800E1E7Cu, "14912u", "(g_six ? SIX_UNIT_PLACES * 932u : 14912u)"},
    // online: the radar's mark functions (entry hooks below) before they return
    {"ENG", 0x80088F6Cu, nullptr, "online_radar_mark_end();"},
    {"ENG", 0x80089234u, nullptr, "online_radar_mark_end();"},
    // hud_style = modern: the battle HUD's routines just before they return, and the text a number was formatted into
    // (hud_source.cpp; their entries are in k_entry_hooks)
    {"ENG", 0x80079A08u, nullptr, "hud_src_leave(HUD_SRC_ICON);"},
    {"ENG", 0x8007A038u, nullptr, "hud_src_leave(HUD_SRC_PODS);"},
    {"ENG", 0x80091BD4u, nullptr, "hud_src_leave(HUD_SRC_STATS);"},
    {"ENG", 0x80092650u, nullptr, "hud_src_leave(HUD_SRC_STATS_ICON);"},
    {"ENG", 0x80092000u, nullptr, "hud_src_leave(HUD_SRC_TIMER);"},
    {"ENG", 0x80091FD0u, nullptr, "hud_src_text(c->r[29] + 24u);"},
    {"ENG", 0x80091EA8u, nullptr, "hud_src_text(c->r[16] + 40u);"},
    // Placed units (PLD block 6): the pool of buddies, humans and mechs a level places (types 7, 8, 10, 13, 18, 35,
    // 46-48, 51-53, 56, 57; GAME 800E0F5C: 9 places of 904 bytes at 8010E090) has NPC_PLACES at NPC_UNITS (rec.h), in
    // every build, for custom levels with many: its base in the 10 functions that find a unit from its place, the cap
    // the pool is made with, the two loops over every place and the end of a third. Its ids are in the block above.
    {"ENG", 0x800896E8u, "c->r[2] - 8048u", "NPC_UNITS"},
    {"ENG", 0x80089E54u, "c->r[2] - 8048u", "NPC_UNITS"},
    {"ENG", 0x800930E8u, "c->r[2] - 8048u", "NPC_UNITS"},
    {"GAME", 0x800E10E8u, "c->r[2] - 8048u", "NPC_UNITS"},
    {"GAME", 0x800E1244u, "c->r[4] - 8048u", "NPC_UNITS"},
    {"GAME", 0x800E14CCu, "c->r[3] - 8048u", "NPC_UNITS"},
    {"GAME", 0x800E163Cu, "c->r[2] - 8048u", "NPC_UNITS"},
    {"GAME", 0x800E19E4u, "c->r[3] - 8048u", "NPC_UNITS"},
    {"GAME", 0x800E1DF8u, "c->r[19] - 8048u", "NPC_UNITS"},
    {"GAME", 0x800E1EB8u, "c->r[19] - 8048u", "NPC_UNITS"},
    {"GAME", 0x800E0F60u, "0x9u", "NPC_PLACES"},
    {"GAME", 0x800E10E0u, "0x8u", "(NPC_PLACES - 1u)"},
    {"GAME", 0x800E1DFCu, "0x8u", "(NPC_PLACES - 1u)"},
    {"GAME", 0x800E1EC0u, "c->r[4] + 8136u", "c->r[4] + NPC_PLACES * 904u"},
    // ... and when a pool is full all the same, the unit is left out (the game would take the full pool's 0x8000 for a
    // place), and a unit type's 9th spawn point is not written past its 8 (into the type's objective list)
    {"ENG", 0x8006D3C8u, "c->r[4] = c->r[6] + 0u;", "if (unit_pools_full()) { c->r[17] = c->r[17] + 8u; goto L_8006D560; } c->r[4] = c->r[6] + 0u;"},
    {"ENG", 0x8006D4BCu, "c->r[2] = (u32)mem_read16((c->r[18] + 98u));", "if (mem_read16(c->r[18] + 98u) >= 8u) goto L_8006D4F4; c->r[2] = (u32)mem_read16((c->r[18] + 98u));"},
    // GAME 800E06F4, the units a level needs, before it loads: a list of 20 on the stack, one entry per placed unit and
    // no check. The frame is 88 bytes bigger, so the list holds 64 (the saved registers move up).
    {"GAME", 0x800E06F4u, "- 80u", "- 168u"},
    {"GAME", 0x800E09F4u, "+ 80u", "+ 168u"},
    {"GAME", 0x800E06F8u, "+ 72u", "+ 160u"},
    {"GAME", 0x800E0700u, "+ 60u", "+ 148u"},
    {"GAME", 0x800E0708u, "+ 64u", "+ 152u"},
    {"GAME", 0x800E0710u, "+ 56u", "+ 144u"},
    {"GAME", 0x800E0720u, "+ 76u", "+ 164u"},
    {"GAME", 0x800E0724u, "+ 68u", "+ 156u"},
    {"GAME", 0x800E09D8u, "+ 76u", "+ 164u"},
    {"GAME", 0x800E09DCu, "+ 72u", "+ 160u"},
    {"GAME", 0x800E09E0u, "+ 68u", "+ 156u"},
    {"GAME", 0x800E09E4u, "+ 64u", "+ 152u"},
    {"GAME", 0x800E09E8u, "+ 60u", "+ 148u"},
    {"GAME", 0x800E09ECu, "+ 56u", "+ 144u"},
};
// code run at a function's entry, and after the call (jal) at an address
static Hook k_entry_hooks[] = {
    {"ENG", 0x8006E050u, "if (g_six) six_crates(c);"},
    {"ENG", 0x8006E230u, "if (g_six) six_before_spawn(c);"},
    {"ENG", 0x80078D0Cu, "if (g_six) six_kill_reset();"},
    {"ENG", 0x800A1FD4u, "if (g_six) six_humans(c);"},
    {"ENG", 0x800A2758u, "if (g_six) six_pad_index(c);"},
    {"GAME", 0x800E118Cu, "if (g_six) six_unit();"},
    {"GAME", 0x800EE51Cu, "if (g_six && six_not_over(c)) return;"}, // a Death Match ends with one team left
    // online TEAM SELECT: no strength stars (full strength for all); with 5 or 6 players the screen's panels and
    // arrows make way for the port's six (online_menu.cpp: flow_draw)
    {"MNU", 0x800C8B14u, "if (online_no_stars()) return;"},
    {"MNU", 0x800CAB78u, "if (online_ts_hide(c->r[31])) return;"},
    {"MNU", 0x800CB4B8u, "if (online_ts_hide(c->r[31])) return;"},
    // online: a mark on the radar (2 players, 3 or more); the other players' units are left out (online_view.cpp)
    {"ENG", 0x80088A28u, "online_radar_mark(c->r[31], c->r[7]);"},
    {"ENG", 0x80088F78u, "online_radar_mark(c->r[31], c->r[5]);"},
    // the battle HUD: the build icon and the pods, a counter (health or ammo) and its icon, a number or the timer
    // (hud_source.cpp: their primitives are found by these, hud_style = modern draws its own)
    {"ENG", 0x80079510u, "hud_src_enter(HUD_SRC_ICON, c->r[4]);"},
    {"ENG", 0x80079A14u, "hud_src_enter(HUD_SRC_PODS, c->r[4]);"},
    {"ENG", 0x80091B3Cu, "hud_src_enter(HUD_SRC_STATS, c->r[4]);"},
    {"ENG", 0x8009200Cu, "hud_src_enter(HUD_SRC_STATS_ICON, c->r[4]);"},
    {"ENG", 0x80091F58u, "hud_src_enter(HUD_SRC_TIMER, c->r[4]);"},
};
static Hook k_call_hooks[] = {
    {"ENG", 0x8006E274u, "if (g_six || six_hill()) six_spawn(c);"},
    // more land (six.cpp, Chocks Wahay! only, g_six or a hidden run's TB_MORE_LAND=1): after the zone map, the cliffs at
    // the map's edge become ground; the heights' bounds and the light are worked out again
    {"ENG", 0x800A5A88u, "six_more_land(c);"},
};
// Tables with room for four, moved to free RAM (layout: runtime/six.cpp): in every function that holds one of `at`,
// "register + imm" (the table's address, its upper half in the register) becomes the new address.
static const MoveImm k_move_imm[] = {
    {0, -22684, 0x8000A400u}, {0, -22514, 0x8000A4AAu}, {0, -22664, 0x8000A414u},              // players
    {1, -8884, 0x8000AC00u},                                                                    // cameras
    {2, -8152, 0x8000AF00u},                                                                    // views
    {3, -19588, 0x8000B000u}, {3, -19584, 0x8000B004u}, {3, -19580, 0x8000B008u},              // view, camera, player
    {4, -25748, 0x8000B080u}, {4, -25740, 0x8000B088u}, {4, -25728, 0x8000B094u}, {4, -25710, 0x8000B0A6u}, // kill rows
};
static Move k_moves[] = {
    {"ENG", 0, {0x8006DD14u, 0x8006E600u, 0x80077BB8u, 0x8009D0ACu, 0x8009DBB8u, 0x8009DED4u, 0x8009E5C4u, 0x800A280Cu, 0x800A2CBCu}},
    {"MNU", 0, {0x800C7B58u, 0x800C93A8u}},
    {"SYS", 0, {0x80039DB4u, 0x80039DC0u, 0x80039DE8u, 0x80039EC4u}},
    {"TUTO", 0, {0x80118D40u, 0x801194CCu, 0x80119FE0u}},
    {"ENG", 1, {0x8009F6B8u, 0x8009F73Cu}},
    {"ENG", 2, {0x800AA7DCu, 0x800AA82Cu}},
    {"ENG", 3, {0x800619CCu, 0x80061C3Cu, 0x8006FEA4u, 0x80070398u, 0x800A09E8u, 0x800A25E0u, 0x800A27ACu, 0x800A4D64u}},
    {"GAME", 3, {0x800EEAD0u, 0x800EECC0u, 0x800EF0BCu, 0x800EF168u}},
    {"SYS", 3, {0x80040EACu}},
    {"ENG", 4, {0x80078374u, 0x800783E8u, 0x800784F0u, 0x80078534u, 0x80078658u, 0x800786ECu, 0x800788D0u, 0x80078BB4u,
                0x80078BF0u, 0x80078D14u, 0x800A3BDCu, 0x800A3EA0u, 0x800A40F4u, 0x800A41B0u}},
    {"GAME", 4, {0x800EFC48u, 0x800EFC5Cu, 0x800EFCC0u, 0x800EFD00u}},
};
// ENG code with the same numbers for other tables: must not share a function with a moved one
static const u32 k_move_keep[] = {0x8006D22Cu, 0x8006D5A4u, 0x8006D638u, 0x8006D664u, 0x8006D6D8u, 0x8008E9DCu, 0x8008FEECu, 0x8009AAF4u};
