// region_sces01923.inc - the recompiler's patch tables for the European build of the game (SCES-01923): the USA tables
// (region_usa.inc) with every address and immediate carried over to that build by tools/region_pal.py, from the
// matcher's maps of the two builds. Lines marked CHECK were not confirmed instruction by instruction.

// Runtime hooks called when a game function returns (declared in runtime/rec.h), for port options that change
// what the game computes. ENG 800AAA14 builds the view frustum's planes; the widescreen hack opens the side ones.
static const RetHook k_return_hooks[] = {
    {"ENG", 0x800ACD28u, "rt_hook_frustum_planes"},
};

// More than four players (runtime/six.cpp, switch g_six). The game's tables hold four, so its code is patched
// here: with g_six off every patched statement computes what the game's own code does (offline: also the two
// bases_online lines, which act only online).
// A patch changes the C emitted for one instruction: `from` (once in it) becomes `to`; without `from`, `to` runs
// after the instruction.
static Patch k_patches[] = {
    // neutral teams start at 6 instead of 4
    {"ENG", 0x8006F454u, "+ 4u", "+ (g_six ? 6u : 4u)"},
    {"ENG", 0x8006F5DCu, "+ 4u", "+ (g_six ? 6u : 4u)"},
    {"ENG", 0x8006F860u, "+ 4u", "+ (g_six ? 6u : 4u)"},
    {"ENG", 0x8006F8A0u, "+ 4u", "+ (g_six ? 6u : 4u)"},
    {"ENG", 0x8006F608u, "- 11524u", "- (g_six ? 11068u : 11524u)"},
    {"ENG", 0x8006F694u, "- 11524u", "- (g_six ? 11068u : 11524u)"},
    {"ENG", 0x8006F60Cu, "- 912u", "- (g_six ? 1368u : 912u)"},
    // CAPTURE: two neutral groups (six.cpp six_groups): the count the teams are set up with, the loop over the groups,
    // the units of the level kept (groups below this number), and the other kinds' entries of the groups left out
    {"ENG", 0x8006F44Cu, "(u32)mem_read16(c->r[22])", "(g_six ? six_groups(mem_read16(c->r[22])) : (u32)mem_read16(c->r[22]))"},
    {"ENG", 0x8006F664u, "(u32)mem_read16(c->r[22])", "(g_six ? six_groups(mem_read16(c->r[22])) : (u32)mem_read16(c->r[22]))"},
    {"ENG", 0x8006F6F4u, "mem_read32((c->r[2] - 6604u))", "(g_six ? six_groups(mem_read32((c->r[2] - 6604u))) : mem_read32((c->r[2] - 6604u)))"},
    {"ENG", 0x8006F84Cu, nullptr, "if (g_six && six_dropped(mem_read8(c->r[17] + 2u))) goto L_8006F8A8;"},
    // and the zones of the groups: the team a unit is checked with (s2, team +52), as with four players
    {"GAME", 0x800EC7DCu, nullptr, "if (g_six) c->r[18] = six_zone_team(c->r[18]);"},
    // BATTLE SELECT's list of maps is in: online with 3-6 players Battle Hill too (six.cpp)
    {"MNU", 0x800CE3F8u, nullptr, "six_menu_maps();"},
    // the map's bases and the teams' first units: copies with a base and a row for every team (also on Battle Hill
    // online with 3 or 4 teams: six_hill, set at the level's objects by six_hill_level)
    {"GAME", 0x800E5244u, nullptr, "if (g_six || six_hill()) six_bases(c);"},
    {"ENG", 0x80070F5Cu, nullptr, "if (g_six) six_perm(c);"},
    // online, every battle: the order in which the teams get the bases (six.cpp: bases_online); 8006EC18 is on the way
    // of every battle type, 8006ED48 after the loop over the teams
    {"ENG", 0x80070F64u, nullptr, "if (netplay_active()) bases_online(c);"},
    {"ENG", 0x80071094u, nullptr, "if (netplay_active()) bases_online_end(c);"},
    // the ground's animation records: room for the pads of 6 added bases (4 records of 16 bytes each)
    {"ENG", 0x800A844Cu, nullptr, "if (g_six || six_hill()) c->r[4] = c->r[4] + 384u;"},
    // the level's objects: a house and a flag pole for every added base
    {"ENG", 0x800A7ED4u, nullptr, "if (g_six || six_hill_level()) six_objects(c);"},
    {"ENG", 0x800A7FCCu, "c->r[16] =", "if (g_six || six_hill()) six_record(c); c->r[16] ="},
    {"ENG", 0x800A8108u, "c->r[4] =", "if (g_six || six_hill()) six_records_end(c); c->r[4] ="},
    {"ENG", 0x800A8510u, nullptr, "if (g_six || six_hill()) six_ground();"},
    {"GAME", 0x800E5500u, nullptr, "if (g_six || six_hill()) six_house(c);"},
    // the level's crate drop zones: one for every added base, where the map gives each of its own one
    {"GAME", 0x800E4318u, nullptr, "if (g_six) c->r[18] = six_zones(c->r[2]);"},
    // the count of player teams at a battle's start
    {"ENG", 0x800A47D8u, "0x2u", "(g_six ? 0x6u : 0x2u)"},
    {"ENG", 0x800A47F0u, "mem_write32(", "if (!g_six) mem_write32("},
    // loops over players, cameras, views and kill rows
    {"ENG", 0x8009F4B0u, "0x4u", "(g_six ? 0x6u : 0x4u)"},
    {"ENG", 0x800A097Cu, "0x3u", "(g_six ? 0x5u : 0x3u)"},
    {"ENG", 0x800A1AB0u, "0x4u", "(g_six ? 0x6u : 0x4u)"},
    {"ENG", 0x800ACAF8u, "0x2Du", "(g_six ? 0x3Fu : 0x2Du)"},
    {"ENG", 0x800A7098u, "0x4u", "(g_six ? 0x6u : 0x4u)"},
    {"ENG", 0x8007A714u, "< 4)", "< (g_six ? 6 : 4))"},
    {"ENG", 0x8007A790u, "< 4)", "< (g_six ? 6 : 4))"},
    {"ENG", 0x8007A88Cu, "< 4)", "< (g_six ? 6 : 4))"},
    {"ENG", 0x8007B168u, "< 4)", "< (g_six ? 6 : 4))"},
    // a kill row holds four victims: teams 5 and 6 as victims have a table of their own
    {"ENG", 0x8007A7C0u, "c->r[2] =", "if (g_six) six_kill(c); c->r[2] ="},
    {"ENG", 0x800A6558u, "(u32)mem_read16(c->r[17])", "(g_six ? six_kills(c) : (u32)mem_read16(c->r[17]))"},
    // the awards: the game's hold four teams, six.cpp's six
    {"ENG", 0x8007A9B4u, "c->r[29] = c->r[29] - 224u;", "if (g_six) { six_awards(c->r[4]); return; } c->r[29] = c->r[29] - 224u;"},
    // pads
    {"SYS", 0x800417A4u, "c->r[2] =", "if (g_six) six_pads(); c->r[2] ="},
    // the options of a player (button layout, vibration, cameras): players 5 and 6 have their own copy
    {"SYS", 0x80043708u, "c->r[2] + 12u", "c->r[2] + 12u + (g_six ? six_options(c->r[4]) : 0u)"},
    {"SYS", 0x80043568u, nullptr, "if (g_six) six_options_init();"},
    {"SYS", 0x80043AA0u, "< 0x4u", "< (g_six ? 6u : 4u)"},
    {"SYS", 0x80043AB4u, "c->r[2] + c->r[5]", "c->r[2] + c->r[5] + (g_six ? six_options(c->r[5]) : 0u)"},
    {"SYS", 0x80043AC0u, nullptr, "if (g_six) six_camera_all(c->r[4]);"},
    // a battle's start puts every player's camera back to normal (ENG 800A1FD4 loop): players 5 and 6 too, or
    // they keep the results' end camera (letterbox, no HUD) for the whole next battle
    {"ENG", 0x800A44DCu, "(s32)c->r[17] < 4", "(s32)c->r[17] < (g_six ? 6 : 4)"},
    {"ENG", 0x8009FEACu, "c->r[3] + c->r[2]", "c->r[3] + c->r[2] + (g_six ? six_options(c->r[2] >> 2) : 0u)"},
    {"ENG", 0x800A08E4u, "c->r[3] + c->r[2]", "c->r[3] + c->r[2] + (g_six ? six_options(c->r[2]) : 0u)"},
    {"ENG", 0x800A0928u, "c->r[2] + c->r[3]", "c->r[2] + c->r[3] + (g_six ? six_options(c->r[3]) : 0u)"},
    {"ENG", 0x800AF1E4u, "c->r[30] + c->r[2]", "c->r[30] + c->r[2] + (g_six ? six_options(c->r[30]) : 0u)"},
    {"ENG", 0x800AF320u, "c->r[30] + c->r[2]", "c->r[30] + c->r[2] + (g_six ? six_options(c->r[30]) : 0u)"},
    {"ENG", 0x800AF354u, "c->r[2] + c->r[30]", "c->r[2] + c->r[30] + (g_six ? six_options(c->r[30]) : 0u)"},
    {"ENG", 0x800AF37Cu, "c->r[2] + c->r[30]", "c->r[2] + c->r[30] + (g_six ? six_options(c->r[30]) : 0u)"},
    {"ENG", 0x800AFAC4u, "c->r[30] << 2", "(c->r[30] << 2) + (g_six ? six_options(c->r[30]) : 0u)"},
    // the end of a battle and its set-up stop the motors of four pads
    {"GAME", 0x800F0A28u, nullptr, "if (g_six) six_motors_off();"},
    {"ENG", 0x800A4A0Cu, nullptr, "if (g_six) six_motors_off();"},
    // a crate with a buddy: the 24 places for units (below) are shared by five or six teams
    {"ENG", 0x80073710u, nullptr, "if (g_six && !six_room(c->r[17])) c->r[3] = 0;"},
    // a team filled up (BOMB-BALL: 3 at the start and after a goal) gets its share of the 24 places at most, and no unit
    // comes out of an object (ENG 80064B18) when no place is left
    {"ENG", 0x80079D9Cu, "c->r[5] + 0u", "(g_six ? six_fill(c) : c->r[5] + 0u)"},
    {"ENG", 0x80067054u, nullptr, "if (g_six && six_full()) goto L_800670A0;"},
    {"ENG", 0x80067090u, nullptr, "if (g_six && six_full()) goto L_800670A0;"},
    // Four Fords, a 47th map (file 46) in BATTLE SELECT (runtime/cdrom.cpp: built at start from the disc): the map list
    // wraps after it for death match (the other types' lists end at 45 as before), and wherever the menu looks a map
    // up (its levels, whether it is open, its name) file 46 is Quarry's (file 6), death match only; picking it stores
    // file 6 and has Quarry's level read from the built one
    {"MNU", 0x800CB580u, "0x2Du", "extra_last_menu()"},
    {"MNU", 0x800CBC0Cu, "0x2Du", "extra_last_menu()"},
    {"MNU", 0x800CBCA8u, "0x2Du", "extra_last_menu()"},
    {"MNU", 0x800CE4A0u, "0x2Du", "extra_last(c->r[5])"},   // 800CC158 / 800CC280: the next / previous map of type a1
    {"MNU", 0x800CE57Cu, "0x2Du", "extra_last(c->r[5])"},
    {"MNU", 0x800CE5CCu, "0x2Du", "extra_last(c->r[5])"},
    {"MNU", 0x800CE574u, "0x2Eu", "(extra_last(c->r[5]) + 1u)"},
    {"MNU", 0x800CE698u, "0x2Eu", "(extra_last(c->r[5]) + 1u)"},
    {"MNU", 0x800CE4B0u, "c->r[7] << 2", "extra_file(c->r[7]) << 2"},
    {"MNU", 0x800CE5D4u, "c->r[7] << 2", "extra_file(c->r[7]) << 2"},
    {"MNU", 0x800CE4BCu, "c->r[7] + c->r[17]", "extra_file(c->r[7]) + c->r[17]"},
    {"MNU", 0x800CE5E0u, "c->r[7] + c->r[17]", "extra_file(c->r[7]) + c->r[17]"},
    {"MNU", 0x800CE500u, "(u32)mem_read8((c->r[3] + 1u))", "extra_type(c->r[7], (u32)mem_read8((c->r[3] + 1u)))"},
    {"MNU", 0x800CE624u, "(u32)mem_read8((c->r[3] + 1u))", "extra_type(c->r[7], (u32)mem_read8((c->r[3] + 1u)))"},
    {"MNU", 0x800CE410u, "c->r[4] << 2", "extra_file(c->r[4]) << 2"},
    {"MNU", 0x800CB758u, "(u32)mem_read16((c->r[30] + 5798u))", "extra_file((u32)mem_read16((c->r[30] + 5798u)))"},
    {"MNU", 0x800CB804u, "mem_write16(", "if (g_extra) extra_pick(c); mem_write16("},
    {"MNU", 0x800CC158u, nullptr, "if (g_extra) extra_label(c);"},
    {"EXE", 0x8001A234u, "mem_write16(", "if (g_extra) extra_off(); mem_write16("},
    {"SYS", 0x800432DCu, "mem_write16(", "if (g_extra) extra_off(); mem_write16("},
    {"MNU", 0x800C5974u, "mem_write16(", "if (g_extra) extra_off(); mem_write16("},
    {"MNU", 0x800C71ECu, "mem_write16(", "if (g_extra) extra_off(); mem_write16("},
    {"MNU", 0x800CD720u, "mem_write16(", "if (g_extra) extra_off(); mem_write16("},
    {"ROT", 0x800C4A10u, "mem_write16(", "if (g_extra) extra_off(); mem_write16("},
    {"ROT", 0x800C4A64u, "mem_write16(", "if (g_extra) extra_off(); mem_write16("},
    {"ROT", 0x800C4B40u, "mem_write16(", "if (g_extra) extra_off(); mem_write16("},
    {"ROT", 0x800CAB44u, "mem_write16(", "if (g_extra) extra_off(); mem_write16("},
    // the units (buddies and ghosts): the game has 16 places at 80110058 and no RAM after them, so with g_six they live
    // at SIX_UNITS (runtime/rec.h), 24 places: six teams of four. Every function that finds a unit from its place number
    // (unit = 80110058 + place * 932) gets the new address; the list gets 24 places, the units 8 more colour tables
    // (CLUTs), and the loops that make and unmake them at the start and end of the game run over 24.
    {"ENG", 0x8008B910u, "c->r[2] + 8972u", "(g_six ? SIX_UNITS : c->r[2] + 8972u)"},
    {"ENG", 0x8008C06Cu, "c->r[2] + 8972u", "(g_six ? SIX_UNITS : c->r[2] + 8972u)"},
    {"GAME", 0x800E3294u, "c->r[2] + 8972u", "(g_six ? SIX_UNITS : c->r[2] + 8972u)"},
    {"GAME", 0x800E3490u, "c->r[4] + 8972u", "(g_six ? SIX_UNITS : c->r[4] + 8972u)"},
    {"GAME", 0x800E3740u, "c->r[3] + 8972u", "(g_six ? SIX_UNITS : c->r[3] + 8972u)"},
    {"GAME", 0x800E3804u, "c->r[2] + 8972u", "(g_six ? SIX_UNITS : c->r[2] + 8972u)"},
    {"GAME", 0x800E3BF8u, "c->r[3] + 8972u", "(g_six ? SIX_UNITS : c->r[3] + 8972u)"},
    {"GAME", 0x800E3EDCu, "c->r[2] + 8972u", "(g_six ? SIX_UNITS : c->r[2] + 8972u)"},
    {"GAME", 0x800E4100u, "c->r[2] + 8972u", "(g_six ? SIX_UNITS : c->r[2] + 8972u)"},
    {"GAME", 0x800E4154u, "c->r[2] + 8972u", "(g_six ? SIX_UNITS : c->r[2] + 8972u)"},
    {"TUTO", 0x8011C160u, "c->r[2] + 8972u", "(g_six ? SIX_UNITS : c->r[2] + 8972u)"},
    {"TUTO", 0x8011C30Cu, "c->r[2] + 8972u", "(g_six ? SIX_UNITS : c->r[2] + 8972u)"},
    {"TUTO", 0x8011D17Cu, "c->r[2] + 8972u", "(g_six ? SIX_UNITS : c->r[2] + 8972u)"},
    {"TUTO", 0x8011D49Cu, "c->r[2] + 8972u", "(g_six ? SIX_UNITS : c->r[2] + 8972u)"},
    {"GAME", 0x800E3234u, "0x10u", "(g_six ? SIX_UNIT_PLACES : 0x10u)"},
    {"GAME", 0x800E3284u, "0x21u", "(g_six ? SIX_UNIT_PLACES + 17u : 0x21u)"},
    {"GAME", 0x800E328Cu, "0xFu", "(g_six ? SIX_UNIT_PLACES - 1u : 0xFu)"},
    {"GAME", 0x800E4104u, "0xFu", "(g_six ? SIX_UNIT_PLACES - 1u : 0xFu)"},
    {"GAME", 0x800E4160u, "14912u", "(g_six ? SIX_UNIT_PLACES * 932u : 14912u)"},
    // online: the radar's mark functions (entry hooks below) before they return
    {"ENG", 0x8008B32Cu, nullptr, "online_radar_mark_end();"},
    {"ENG", 0x8008B5F4u, nullptr, "online_radar_mark_end();"},
};
// code run at a function's entry, and after the call (jal) at an address
static Hook k_entry_hooks[] = {
    {"ENG", 0x8007039Cu, "if (g_six) six_crates(c);"},
    {"ENG", 0x8007057Cu, "if (g_six) six_before_spawn(c);"},
    {"ENG", 0x8007B0C0u, "if (g_six) six_kill_reset();"},
    {"ENG", 0x800A4388u, "if (g_six) six_humans(c);"},
    {"ENG", 0x800A4B0Cu, "if (g_six) six_pad_index(c);"},
    {"GAME", 0x800E3470u, "if (g_six) six_unit();"},
    {"GAME", 0x800F0800u, "if (g_six && six_not_over(c)) return;"}, // a Death Match ends with one team left
    // online TEAM SELECT: no strength stars (full strength for all); with 5 or 6 players the screen's panels and
    // arrows make way for the port's six (online_menu.cpp: flow_draw)
    {"MNU", 0x800CAE28u, "if (online_no_stars()) return;"},
    {"MNU", 0x800CCE8Cu, "if (online_ts_hide(c->r[31])) return;"},
    {"MNU", 0x800CD7CCu, "if (online_ts_hide(c->r[31])) return;"},
    // online: a mark on the radar (2 players, 3 or more); the other players' units are left out (online_view.cpp)
    {"ENG", 0x8008ADE8u, "online_radar_mark(c->r[31], c->r[7]);"},
    {"ENG", 0x8008B338u, "online_radar_mark(c->r[31], c->r[5]);"},
};
static Hook k_call_hooks[] = {
    {"ENG", 0x800705C0u, "if (g_six || six_hill()) six_spawn(c);"},
    // more land (six.cpp, Chocks Wahay! only, g_six or a hidden run's TB_MORE_LAND=1): after the zone map, the cliffs at
    // the map's edge become ground; the heights' bounds and the light are worked out again
    {"ENG", 0x800A7D9Cu, "six_more_land(c);"},
};
// Tables with room for four, moved to free RAM (layout: runtime/six.cpp): in every function that holds one of `at`,
// "register + imm" (the table's address, its upper half in the register) becomes the new address.
static const MoveImm k_move_imm[] = {
    {0, -13704, 0x8000A400u}, {0, -13534, 0x8000A4AAu}, {0, -13684, 0x8000A414u},              // players
    {1, 96, 0x8000AC00u},                                                                    // cameras
    {2, 828, 0x8000AF00u},                                                                    // views
    {3, -10608, 0x8000B000u}, {3, -10604, 0x8000B004u}, {3, -10600, 0x8000B008u},              // view, camera, player
    {4, -16768, 0x8000B080u}, {4, -16760, 0x8000B088u}, {4, -16748, 0x8000B094u}, {4, -16730, 0x8000B0A6u}, // kill rows
};
static Move k_moves[] = {
    {"ENG", 0, {0x80070060u, 0x8007094Cu, 0x80079F6Cu, 0x8009F460u, 0x8009FF6Cu, 0x800A0288u, 0x800A0978u, 0x800A4BC0u, 0x800A5070u}},
    {"MNU", 0, {0x800C9E6Cu, 0x800CB6BCu}},
    {"SYS", 0, {0x8003A9ECu, 0x8003A9F8u, 0x8003AA20u, 0x8003AAFCu}},
    {"TUTO", 0, {0x8011AFF4u, 0x8011B78Cu, 0x8011C2A0u}},
    {"ENG", 1, {0x800A1A6Cu, 0x800A1AF0u}},
    {"ENG", 2, {0x800ACAF0u, 0x800ACB40u}},
    {"ENG", 3, {0x80063D18u, 0x80063F88u, 0x800721F0u, 0x800726E4u, 0x800A2DA0u, 0x800A4994u, 0x800A4B60u, 0x800A7094u}},
    {"GAME", 3, {0x800F0DB4u, 0x800F0FA4u, 0x800F13A0u, 0x800F144Cu}},
    {"SYS", 3, {0x80041C4Cu}},
    {"ENG", 4, {0x8007A728u, 0x8007A79Cu, 0x8007A8A4u, 0x8007A8E8u, 0x8007AA0Cu, 0x8007AAA0u, 0x8007AC84u, 0x8007AF68u,
                0x8007AFA4u, 0x8007B0C8u, 0x800A5F0Cu, 0x800A61D0u, 0x800A6424u, 0x800A64E0u}},
    {"GAME", 4, {0x800F1EFCu, 0x800F1F10u, 0x800F1F74u, 0x800F1FB4u}},
};
// ENG code with the same numbers for other tables: must not share a function with a moved one
static const u32 k_move_keep[] = {0x8006F578u, 0x8006F8F0u, 0x8006F984u, 0x8006F9B0u, 0x8006FA24u, 0x80090D9Cu, 0x800922ACu, 0x8009CEACu};
