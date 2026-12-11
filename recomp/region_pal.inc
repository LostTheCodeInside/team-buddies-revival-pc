// region_pal.inc - the recompiler's patch tables for the European build of the game (SCES-02986): the USA tables
// (region_usa.inc) with every address and immediate carried over to that build by tools/region_pal.py, from the
// matcher's maps of the two builds. Lines marked CHECK were not confirmed instruction by instruction.

// Runtime hooks called when a game function returns (declared in runtime/rec.h), for port options that change
// what the game computes. ENG 800AAA14 builds the view frustum's planes; the widescreen hack opens the side ones.
static const RetHook k_return_hooks[] = {
    {"ENG", 0x800ACF08u, "rt_hook_frustum_planes"},
};

// More than four players (runtime/six.cpp, switch g_six). The game's tables hold four, so its code is patched
// here: with g_six off every patched statement computes what the game's own code does (offline: also the two
// bases_online lines, which act only online).
// A patch changes the C emitted for one instruction: `from` (once in it) becomes `to`; without `from`, `to` runs
// after the instruction.
static Patch k_patches[] = {
    // neutral teams start at 6 instead of 4
    {"ENG", 0x8006F634u, "+ 4u", "+ (g_six ? 6u : 4u)"},
    {"ENG", 0x8006F7BCu, "+ 4u", "+ (g_six ? 6u : 4u)"},
    {"ENG", 0x8006FA40u, "+ 4u", "+ (g_six ? 6u : 4u)"},
    {"ENG", 0x8006FA80u, "+ 4u", "+ (g_six ? 6u : 4u)"},
    {"ENG", 0x8006F7E8u, "- 11044u", "- (g_six ? 10588u : 11044u)"},
    {"ENG", 0x8006F874u, "- 11044u", "- (g_six ? 10588u : 11044u)"},
    {"ENG", 0x8006F7ECu, "- 912u", "- (g_six ? 1368u : 912u)"},
    // CAPTURE: two neutral groups (six.cpp six_groups): the count the teams are set up with, the loop over the groups,
    // the units of the level kept (groups below this number), and the other kinds' entries of the groups left out
    {"ENG", 0x8006F62Cu, "(u32)mem_read16(c->r[22])", "(g_six ? six_groups(mem_read16(c->r[22])) : (u32)mem_read16(c->r[22]))"},
    {"ENG", 0x8006F844u, "(u32)mem_read16(c->r[22])", "(g_six ? six_groups(mem_read16(c->r[22])) : (u32)mem_read16(c->r[22]))"},
    {"ENG", 0x8006F8D4u, "mem_read32((c->r[2] - 6124u))", "(g_six ? six_groups(mem_read32((c->r[2] - 6124u))) : mem_read32((c->r[2] - 6124u)))"},
    {"ENG", 0x8006FA2Cu, nullptr, "if (g_six && six_dropped(mem_read8(c->r[17] + 2u))) goto L_8006FA88;"},
    // and the zones of the groups: the team a unit is checked with (s2, team +52), as with four players
    {"GAME", 0x800EC9BCu, nullptr, "if (g_six) c->r[18] = six_zone_team(c->r[18]);"},
    // BATTLE SELECT's list of maps is in: online with 3-6 players Battle Hill too (six.cpp)
    {"MNU", 0x800CE5D8u, nullptr, "six_menu_maps(); maps_table();"},
    {"SYS", 0x8003D25Cu, nullptr, "cd_dat_load(c->r[16]);"},   // 8003C4E0 loads BUDDIES.DAT entry s0 (cdrom.cpp)
    // the map's bases and the teams' first units: copies with a base and a row for every team (also on Battle Hill
    // online with 3 or 4 teams: six_hill, set at the level's objects by six_hill_level)
    {"GAME", 0x800E5424u, nullptr, "if (g_six || six_hill()) six_bases(c);"},
    {"ENG", 0x8007113Cu, nullptr, "if (g_six) six_perm(c);"},
    // online, every battle: the order in which the teams get the bases (six.cpp: bases_online); 8006EC18 is on the way
    // of every battle type, 8006ED48 after the loop over the teams
    {"ENG", 0x80071144u, nullptr, "if (netplay_active()) bases_online(c);"},
    {"ENG", 0x80071274u, nullptr, "if (netplay_active()) bases_online_end(c);"},
    // the ground's animation records: room for the pads of 6 added bases (4 records of 16 bytes each)
    {"ENG", 0x800A862Cu, nullptr, "if (g_six || six_hill()) c->r[4] = c->r[4] + 384u;"},
    // the level's objects: a house and a flag pole for every added base
    {"ENG", 0x800A80B4u, nullptr, "if (g_six || six_hill_level()) six_objects(c);"},
    {"ENG", 0x800A81ACu, "c->r[16] =", "if (g_six || six_hill()) six_record(c); c->r[16] ="},
    {"ENG", 0x800A82E8u, "c->r[4] =", "if (g_six || six_hill()) six_records_end(c); c->r[4] ="},
    {"ENG", 0x800A86F0u, nullptr, "if (g_six || six_hill()) six_ground();"},
    {"GAME", 0x800E56E0u, nullptr, "if (g_six || six_hill()) six_house(c);"},
    // the level's crate drop zones: one for every added base, where the map gives each of its own one
    {"GAME", 0x800E44F8u, nullptr, "if (g_six) c->r[18] = six_zones(c->r[2]);"},
    // the count of player teams at a battle's start
    {"ENG", 0x800A49B8u, "0x2u", "(g_six ? 0x6u : 0x2u)"},
    {"ENG", 0x800A49D0u, "mem_write32(", "if (!g_six) mem_write32("},
    // loops over players, cameras, views and kill rows
    {"ENG", 0x8009F690u, "0x4u", "(g_six ? 0x6u : 0x4u)"},
    {"ENG", 0x800A0B5Cu, "0x3u", "(g_six ? 0x5u : 0x3u)"},
    {"ENG", 0x800A1C90u, "0x4u", "(g_six ? 0x6u : 0x4u)"},
    {"ENG", 0x800ACCD8u, "0x2Du", "(g_six ? 0x3Fu : 0x2Du)"},
    {"ENG", 0x800A7278u, "0x4u", "(g_six ? 0x6u : 0x4u)"},
    {"ENG", 0x8007A8F4u, "< 4)", "< (g_six ? 6 : 4))"},
    {"ENG", 0x8007A970u, "< 4)", "< (g_six ? 6 : 4))"},
    {"ENG", 0x8007AA6Cu, "< 4)", "< (g_six ? 6 : 4))"},
    {"ENG", 0x8007B348u, "< 4)", "< (g_six ? 6 : 4))"},
    // a kill row holds four victims: teams 5 and 6 as victims have a table of their own
    {"ENG", 0x8007A9A0u, "c->r[2] =", "if (g_six) six_kill(c); c->r[2] ="},
    {"ENG", 0x800A6738u, "(u32)mem_read16(c->r[17])", "(g_six ? six_kills(c) : (u32)mem_read16(c->r[17]))"},
    // the awards: the game's hold four teams, six.cpp's six
    {"ENG", 0x8007AB94u, "c->r[29] = c->r[29] - 224u;", "if (g_six) { six_awards(c->r[4]); return; } c->r[29] = c->r[29] - 224u;"},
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
    {"ENG", 0x800A46BCu, "(s32)c->r[17] < 4", "(s32)c->r[17] < (g_six ? 6 : 4)"},
    {"ENG", 0x800A008Cu, "c->r[3] + c->r[2]", "c->r[3] + c->r[2] + (g_six ? six_options(c->r[2] >> 2) : 0u)"},
    {"ENG", 0x800A0AC4u, "c->r[3] + c->r[2]", "c->r[3] + c->r[2] + (g_six ? six_options(c->r[2]) : 0u)"},
    {"ENG", 0x800A0B08u, "c->r[2] + c->r[3]", "c->r[2] + c->r[3] + (g_six ? six_options(c->r[3]) : 0u)"},
    {"ENG", 0x800AF3C4u, "c->r[30] + c->r[2]", "c->r[30] + c->r[2] + (g_six ? six_options(c->r[30]) : 0u)"},
    {"ENG", 0x800AF500u, "c->r[30] + c->r[2]", "c->r[30] + c->r[2] + (g_six ? six_options(c->r[30]) : 0u)"},
    {"ENG", 0x800AF534u, "c->r[2] + c->r[30]", "c->r[2] + c->r[30] + (g_six ? six_options(c->r[30]) : 0u)"},
    {"ENG", 0x800AF55Cu, "c->r[2] + c->r[30]", "c->r[2] + c->r[30] + (g_six ? six_options(c->r[30]) : 0u)"},
    {"ENG", 0x800AFCA4u, "c->r[30] << 2", "(c->r[30] << 2) + (g_six ? six_options(c->r[30]) : 0u)"},
    // the end of a battle and its set-up stop the motors of four pads
    {"GAME", 0x800F0C08u, nullptr, "if (g_six) six_motors_off();"},
    {"ENG", 0x800A4BECu, nullptr, "if (g_six) six_motors_off();"},
    // a crate with a buddy: the 24 places for units (below) are shared by five or six teams
    {"ENG", 0x800738F0u, nullptr, "if (g_six && !six_room(c->r[17])) c->r[3] = 0;"},
    // a team filled up (BOMB-BALL: 3 at the start and after a goal) gets its share of the 24 places at most, and no unit
    // comes out of an object (ENG 80064B18) when no place is left
    {"ENG", 0x80079F7Cu, "c->r[5] + 0u", "(g_six ? six_fill(c) : c->r[5] + 0u)"},
    {"ENG", 0x80067234u, nullptr, "if (g_six && six_full()) goto L_80067280;"},
    {"ENG", 0x80067270u, nullptr, "if (g_six && six_full()) goto L_80067280;"},
    // Four Fords, a 47th map (file 46) in BATTLE SELECT (runtime/cdrom.cpp: built at start from the disc): the map list
    // wraps after it for death match (the other types' lists end at 45 as before), and wherever the menu looks a map
    // up (its levels, whether it is open, its name) file 46 is Quarry's (file 6), death match only; picking it stores
    // file 6 and has Quarry's level read from the built one
    {"MNU", 0x800CB760u, "0x2Du", "extra_last_menu()"},
    {"MNU", 0x800CBDECu, "0x2Du", "extra_last_menu()"},
    {"MNU", 0x800CBE88u, "0x2Du", "extra_last_menu()"},
    {"MNU", 0x800CE680u, "0x2Du", "extra_last(c->r[5])"},   // 800CC158 / 800CC280: the next / previous map of type a1
    {"MNU", 0x800CE75Cu, "0x2Du", "extra_last(c->r[5])"},
    {"MNU", 0x800CE7ACu, "0x2Du", "extra_last(c->r[5])"},
    {"MNU", 0x800CE754u, "0x2Eu", "(extra_last(c->r[5]) + 1u)"},
    {"MNU", 0x800CE878u, "0x2Eu", "(extra_last(c->r[5]) + 1u)"},
    {"MNU", 0x800CE690u, "c->r[7] << 2", "extra_rec(c->r[7]) << 2"},
    {"MNU", 0x800CE7B4u, "c->r[7] << 2", "extra_rec(c->r[7]) << 2"},
    {"MNU", 0x800CE69Cu, "c->r[7] + c->r[17]", "extra_file(c->r[7]) + c->r[17]"},
    {"MNU", 0x800CE7C0u, "c->r[7] + c->r[17]", "extra_file(c->r[7]) + c->r[17]"},
    {"MNU", 0x800CE6E0u, "(u32)mem_read8((c->r[3] + 1u))", "extra_type(c->r[7], (u32)mem_read8((c->r[3] + 1u)))"},
    {"MNU", 0x800CE804u, "(u32)mem_read8((c->r[3] + 1u))", "extra_type(c->r[7], (u32)mem_read8((c->r[3] + 1u)))"},
    {"MNU", 0x800CE5F0u, "c->r[4] << 2", "extra_rec(c->r[4]) << 2"},
    {"MNU", 0x800CB938u, "(u32)mem_read16((c->r[30] + 6278u))", "extra_file((u32)mem_read16((c->r[30] + 6278u)))"},
    {"MNU", 0x800CB9E4u, "mem_write16(", "if (g_extra) extra_pick(c); mem_write16("},
    {"ENG", 0x800702FCu, "c->r[16] = c->r[5] + 0u;", "zones_levels(c); c->r[16] = c->r[5] + 0u;"},   // a custom level's crate zones
    {"MNU", 0x800CC338u, nullptr, "if (g_extra) extra_label(c);"},
    {"EXE", 0x8001A234u, "mem_write16(", "if (g_extra) extra_off(); mem_write16("},
    {"SYS", 0x800432DCu, "mem_write16(", "if (g_extra) extra_off(); mem_write16("},
    {"MNU", 0x800C5B54u, "mem_write16(", "if (g_extra) extra_off(); mem_write16("},
    {"MNU", 0x800C73CCu, "mem_write16(", "if (g_extra) extra_off(); mem_write16("},
    {"MNU", 0x800CD900u, "mem_write16(", "if (g_extra) extra_off(); mem_write16("},
    {"ROT", 0x800C4BF0u, "mem_write16(", "if (g_extra) extra_off(); mem_write16("},
    {"ROT", 0x800C4C44u, "mem_write16(", "if (g_extra) extra_off(); mem_write16("},
    {"ROT", 0x800C4D20u, "mem_write16(", "if (g_extra) extra_off(); mem_write16("},
    {"ROT", 0x800CAD24u, "mem_write16(", "if (g_extra) extra_off(); mem_write16("},
    // the units (buddies and ghosts): the game has 16 places at 80110058 and no RAM after them, so with g_six they live
    // at SIX_UNITS (runtime/rec.h), 24 places: six teams of four. Every function that finds a unit from its place number
    // (unit = 80110058 + place * 932) gets the new address; the list gets 24 places, the units 8 more colour tables
    // (CLUTs), and the loops that make and unmake them at the start and end of the game run over 24.
    {"ENG", 0x8008BAF0u, "c->r[2] + 9452u", "(g_six ? SIX_UNITS : c->r[2] + 9452u)"},
    {"ENG", 0x8008C24Cu, "c->r[2] + 9452u", "(g_six ? SIX_UNITS : c->r[2] + 9452u)"},
    {"GAME", 0x800E3474u, "c->r[2] + 9452u", "(g_six ? SIX_UNITS : c->r[2] + 9452u)"},
    {"GAME", 0x800E3670u, "c->r[4] + 9452u", "(g_six ? SIX_UNITS : c->r[4] + 9452u)"},
    {"GAME", 0x800E3920u, "c->r[3] + 9452u", "(g_six ? SIX_UNITS : c->r[3] + 9452u)"},
    {"GAME", 0x800E39E4u, "c->r[2] + 9452u", "(g_six ? SIX_UNITS : c->r[2] + 9452u)"},
    {"GAME", 0x800E3DD8u, "c->r[3] + 9452u", "(g_six ? SIX_UNITS : c->r[3] + 9452u)"},
    {"GAME", 0x800E40BCu, "c->r[2] + 9452u", "(g_six ? SIX_UNITS : c->r[2] + 9452u)"},
    {"GAME", 0x800E42E0u, "c->r[2] + 9452u", "(g_six ? SIX_UNITS : c->r[2] + 9452u)"},
    {"GAME", 0x800E4334u, "c->r[2] + 9452u", "(g_six ? SIX_UNITS : c->r[2] + 9452u)"},
    {"TUTO", 0x8011C340u, "c->r[2] + 9452u", "(g_six ? SIX_UNITS : c->r[2] + 9452u)"},
    {"TUTO", 0x8011C4ECu, "c->r[2] + 9452u", "(g_six ? SIX_UNITS : c->r[2] + 9452u)"},
    {"TUTO", 0x8011D35Cu, "c->r[2] + 9452u", "(g_six ? SIX_UNITS : c->r[2] + 9452u)"},
    {"TUTO", 0x8011D67Cu, "c->r[2] + 9452u", "(g_six ? SIX_UNITS : c->r[2] + 9452u)"},
    {"GAME", 0x800E3414u, "0x10u", "(g_six ? SIX_UNIT_PLACES : 0x10u)"},
    {"GAME", 0x800E3464u, "0x21u", "((g_six ? SIX_UNIT_PLACES : 0x10u) + 8u + NPC_PLACES)"},   // and the placed units' (below)
    {"GAME", 0x800E346Cu, "0xFu", "(g_six ? SIX_UNIT_PLACES - 1u : 0xFu)"},
    {"GAME", 0x800E42E4u, "0xFu", "(g_six ? SIX_UNIT_PLACES - 1u : 0xFu)"},
    {"GAME", 0x800E4340u, "14912u", "(g_six ? SIX_UNIT_PLACES * 932u : 14912u)"},
    // online: the radar's mark functions (entry hooks below) before they return
    {"ENG", 0x8008B50Cu, nullptr, "online_radar_mark_end();"},
    {"ENG", 0x8008B7D4u, nullptr, "online_radar_mark_end();"},
    // hud_style = modern: the battle HUD's routines just before they return, and the text a number was formatted into
    // (hud_source.cpp; their entries are in k_entry_hooks)
    {"ENG", 0x8007BF9Cu, nullptr, "hud_src_leave(HUD_SRC_ICON);"},
    {"ENG", 0x8007C5CCu, nullptr, "hud_src_leave(HUD_SRC_PODS);"},
    {"ENG", 0x80094170u, nullptr, "hud_src_leave(HUD_SRC_STATS);"},
    {"ENG", 0x80094BECu, nullptr, "hud_src_leave(HUD_SRC_STATS_ICON);"},
    {"ENG", 0x8009459Cu, nullptr, "hud_src_leave(HUD_SRC_TIMER);"},
    {"ENG", 0x8009456Cu, nullptr, "hud_src_text(c->r[29] + 24u);"},
    {"ENG", 0x80094444u, nullptr, "hud_src_text(c->r[16] + 40u);"},
    // Placed units (PLD block 6): the pool of buddies, humans and mechs a level places (types 7, 8, 10, 13, 18, 35,
    // 46-48, 51-53, 56, 57; GAME 800E0F5C: 9 places of 904 bytes at 8010E090) has NPC_PLACES at NPC_UNITS (rec.h), in
    // every build, for custom levels with many: its base in the 10 functions that find a unit from its place, the cap
    // the pool is made with, the two loops over every place and the end of a third. Its ids are in the block above.
    {"ENG", 0x8008BC88u, "c->r[2] + 1316u", "NPC_UNITS"},
    {"ENG", 0x8008C3F4u, "c->r[2] + 1316u", "NPC_UNITS"},
    {"ENG", 0x80095684u, "c->r[2] + 1316u", "NPC_UNITS"},
    {"GAME", 0x800E35ACu, "c->r[2] + 1316u", "NPC_UNITS"},
    {"GAME", 0x800E3708u, "c->r[4] + 1316u", "NPC_UNITS"},
    {"GAME", 0x800E3990u, "c->r[3] + 1316u", "NPC_UNITS"},
    {"GAME", 0x800E3B00u, "c->r[2] + 1316u", "NPC_UNITS"},
    {"GAME", 0x800E3EA8u, "c->r[3] + 1316u", "NPC_UNITS"},
    {"GAME", 0x800E42BCu, "c->r[19] + 1316u", "NPC_UNITS"},
    {"GAME", 0x800E437Cu, "c->r[19] + 1316u", "NPC_UNITS"},
    {"GAME", 0x800E3424u, "0x9u", "NPC_PLACES"},
    {"GAME", 0x800E35A4u, "0x8u", "(NPC_PLACES - 1u)"},
    {"GAME", 0x800E42C0u, "0x8u", "(NPC_PLACES - 1u)"},
    {"GAME", 0x800E4384u, "c->r[4] + 8136u", "c->r[4] + NPC_PLACES * 904u"},
    // ... and when a pool is full all the same, the unit is left out (the game would take the full pool's 0x8000 for a
    // place), and a unit type's 9th spawn point is not written past its 8 (into the type's objective list)
    {"ENG", 0x8006F8F4u, "c->r[4] = c->r[6] + 0u;", "if (unit_pools_full()) { c->r[17] = c->r[17] + 8u; goto L_8006FA8C; } c->r[4] = c->r[6] + 0u;"},
    {"ENG", 0x8006F9E8u, "c->r[2] = (u32)mem_read16((c->r[18] + 98u));", "if (mem_read16(c->r[18] + 98u) >= 8u) goto L_8006FA20; c->r[2] = (u32)mem_read16((c->r[18] + 98u));"},
    // GAME 800E06F4, the units a level needs, before it loads: a list of 20 on the stack, one entry per placed unit and
    // no check. The frame is 88 bytes bigger, so the list holds 64 (the saved registers move up).
    {"GAME", 0x800E2BB8u, "- 80u", "- 168u"},
    {"GAME", 0x800E2EB8u, "+ 80u", "+ 168u"},
    {"GAME", 0x800E2BBCu, "+ 72u", "+ 160u"},
    {"GAME", 0x800E2BC4u, "+ 60u", "+ 148u"},
    {"GAME", 0x800E2BCCu, "+ 64u", "+ 152u"},
    {"GAME", 0x800E2BD4u, "+ 56u", "+ 144u"},
    {"GAME", 0x800E2BE4u, "+ 76u", "+ 164u"},
    {"GAME", 0x800E2BE8u, "+ 68u", "+ 156u"},
    {"GAME", 0x800E2E9Cu, "+ 76u", "+ 164u"},
    {"GAME", 0x800E2EA0u, "+ 72u", "+ 160u"},
    {"GAME", 0x800E2EA4u, "+ 68u", "+ 156u"},
    {"GAME", 0x800E2EA8u, "+ 64u", "+ 152u"},
    {"GAME", 0x800E2EACu, "+ 60u", "+ 148u"},
    {"GAME", 0x800E2EB0u, "+ 56u", "+ 144u"},
};
// code run at a function's entry, and after the call (jal) at an address
static Hook k_entry_hooks[] = {
    {"ENG", 0x8007057Cu, "if (g_six) six_crates(c);"},
    {"ENG", 0x8007075Cu, "if (g_six) six_before_spawn(c);"},
    {"ENG", 0x8007B2A0u, "if (g_six) six_kill_reset();"},
    {"ENG", 0x800A4568u, "if (g_six) six_humans(c);"},
    {"ENG", 0x800A4CECu, "if (g_six) six_pad_index(c);"},
    {"GAME", 0x800E3650u, "if (g_six) six_unit();"},
    {"GAME", 0x800F09E0u, "if (g_six && six_not_over(c)) return;"}, // a Death Match ends with one team left
    // online TEAM SELECT: no strength stars (full strength for all); with 5 or 6 players the screen's panels and
    // arrows make way for the port's six (online_menu.cpp: flow_draw)
    {"MNU", 0x800CB008u, "if (online_no_stars()) return;"},
    {"MNU", 0x800CD06Cu, "if (online_ts_hide(c->r[31])) return;"},
    {"MNU", 0x800CD9ACu, "if (online_ts_hide(c->r[31])) return;"},
    // online: a mark on the radar (2 players, 3 or more); the other players' units are left out (online_view.cpp)
    {"ENG", 0x8008AFC8u, "online_radar_mark(c->r[31], c->r[7]);"},
    {"ENG", 0x8008B518u, "online_radar_mark(c->r[31], c->r[5]);"},
    // the battle HUD: the build icon and the pods, a counter (health or ammo) and its icon, a number or the timer
    // (hud_source.cpp: their primitives are found by these, hud_style = modern draws its own)
    {"ENG", 0x8007BAA4u, "hud_src_enter(HUD_SRC_ICON, c->r[4]);"},
    {"ENG", 0x8007BFA8u, "hud_src_enter(HUD_SRC_PODS, c->r[4]);"},
    {"ENG", 0x800940D8u, "hud_src_enter(HUD_SRC_STATS, c->r[4]);"},
    {"ENG", 0x800945A8u, "hud_src_enter(HUD_SRC_STATS_ICON, c->r[4]);"},
    {"ENG", 0x800944F4u, "hud_src_enter(HUD_SRC_TIMER, c->r[4]);"},
    // the language screen (LNG's main, called by the boot): with a language set (rt_language) it is not shown; the
    // choice goes where that screen keeps it (the word its last store writes), and is its answer too
    {"LNG", 0x800C4250u, "if (rt_language() >= 0) { c->r[2] = (u32)rt_language(); mem_write32(0x8004CEF8u, c->r[2]); return; }"},
};
static Hook k_call_hooks[] = {
    {"ENG", 0x800707A0u, "if (g_six || six_hill()) six_spawn(c);"},
    // more land (six.cpp, Chocks Wahay! only, g_six or a hidden run's TB_MORE_LAND=1): after the zone map, the cliffs at
    // the map's edge become ground; the heights' bounds and the light are worked out again
    {"ENG", 0x800A7F7Cu, "six_more_land(c);"},
};
// Tables with room for four, moved to free RAM (layout: runtime/six.cpp): in every function that holds one of `at`,
// "register + imm" (the table's address, its upper half in the register) becomes the new address.
static const MoveImm k_move_imm[] = {
    {0, -13224, 0x8000A400u}, {0, -13054, 0x8000A4AAu}, {0, -13204, 0x8000A414u},              // players
    {1, 576, 0x8000AC00u},                                                                    // cameras
    {2, 1308, 0x8000AF00u},                                                                    // views
    {3, -10128, 0x8000B000u}, {3, -10124, 0x8000B004u}, {3, -10120, 0x8000B008u},              // view, camera, player
    {4, -16288, 0x8000B080u}, {4, -16280, 0x8000B088u}, {4, -16268, 0x8000B094u}, {4, -16250, 0x8000B0A6u}, // kill rows
};
static Move k_moves[] = {
    {"ENG", 0, {0x80070240u, 0x80070B2Cu, 0x8007A14Cu, 0x8009F640u, 0x800A014Cu, 0x800A0468u, 0x800A0B58u, 0x800A4DA0u, 0x800A5250u}},
    {"MNU", 0, {0x800CA04Cu, 0x800CB89Cu}},
    {"SYS", 0, {0x8003A9ECu, 0x8003A9F8u, 0x8003AA20u, 0x8003AAFCu}},
    {"TUTO", 0, {0x8011B1D4u, 0x8011B96Cu, 0x8011C480u}},
    {"ENG", 1, {0x800A1C4Cu, 0x800A1CD0u}},
    {"ENG", 2, {0x800ACCD0u, 0x800ACD20u}},
    {"ENG", 3, {0x80063EF8u, 0x80064168u, 0x800723D0u, 0x800728C4u, 0x800A2F80u, 0x800A4B74u, 0x800A4D40u, 0x800A7274u}},
    {"GAME", 3, {0x800F0F94u, 0x800F1184u, 0x800F1580u, 0x800F162Cu}},
    {"SYS", 3, {0x80041C4Cu}},
    {"ENG", 4, {0x8007A908u, 0x8007A97Cu, 0x8007AA84u, 0x8007AAC8u, 0x8007ABECu, 0x8007AC80u, 0x8007AE64u, 0x8007B148u,
                0x8007B184u, 0x8007B2A8u, 0x800A60ECu, 0x800A63B0u, 0x800A6604u, 0x800A66C0u}},
    {"GAME", 4, {0x800F20DCu, 0x800F20F0u, 0x800F2154u, 0x800F2194u}},
};
// ENG code with the same numbers for other tables: must not share a function with a moved one
static const u32 k_move_keep[] = {0x8006F758u, 0x8006FAD0u, 0x8006FB64u, 0x8006FB90u, 0x8006FC04u, 0x80090F7Cu, 0x8009248Cu, 0x8009D08Cu};
