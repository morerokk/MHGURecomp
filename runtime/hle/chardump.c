// (debug) Every F10 dump also logs how the hunters should look, next to what exec.c logs of what was drawn ("[dump] char"):
// their colours and the lights the game made for them. For issues #569 (hunters and Palicos far too dark in Ruined Pinnacle)
// and #619 (dyes, hair and fur white in Verdant Hills), which only show up on some players' machines.
//
// A hunter's colours: 9 x RGBA in the hunter's record at +0x4e0 (5 skin, 6 hair; black: none chosen). The game turns them into one
// colour per armour piece when it sets the model up and doesn't write them again, an area change included.
// Our own hunter (Palicos with it) has lights of its own, apart from the stage's and the monsters': two directional ones and a
// sky one, made with the stage. Each update they move towards one of the area's light sets, by the hunter's +0x1061 (0 in the
// sun, 1 in the shade). The sets come from the area's uStageDataSet, linked once (0x73d4cc, 0x73ce54): without the link the
// lights stay as they were.
#include "../hle.h"

#define G_SPLAYER     0x1a85b58u  // sPlayer *: +0x1c the 4 player slots
#define G_GAMECONTROL 0x1a8ca48u  // sGameControl *: +0x48 stage, +0x49 area
#define G_SQUEST      0x1a8ad90u  // sQuest *: +0xa4 the running quest's data, +0x8 its number
#define G_STAGE_QUEST 0x1a977a0u  // the stage object in a quest, and in a town: +0x178 the hunter's three lights
#define G_STAGE_TOWN  0x1a979f0u

static bool sane(uint32_t a) { return a >= 0x08000000u && a < 0xF0000000u && !(a & 3); }

void chardump_log(void) {
    uint32_t gc = LD32(G_GAMECONTROL), sp = LD32(G_SPLAYER), sq = LD32(G_SQUEST), qd = sane(sq) ? LD32(sq + 0xa4) : 0;
    if (!sane(gc) || !sane(sp)) return;
    LOG("[dump] characters: quest %u, stage %u, area %u\n", sane(qd) ? LD32(qd + 8) : 0, LD8(gc + 0x48), LD8(gc + 0x49));
    for (uint32_t s = 0; s < 4; s++) {
        uint32_t pl = LD32(sp + 0x1c + 4 * s), info = sane(pl) ? LD32(pl + 0x13c4) : 0;
        if (!sane(info)) continue;
        char col[9 * 9 + 1] = "";
        for (int i = 0; i < 9; i++)
            snprintf(col + 9 * i, 10, " %02x%02x%02x  ", LD8(info + 0x4e0 + 4 * i), LD8(info + 0x4e1 + 4 * i), LD8(info + 0x4e2 + 4 * i));
        LOG("[dump] hunter %u: area %u, light set %u, colours%s\n", s + 1, LD8(pl + 0x1054), LD8(pl + 0x1061), col);
    }
    static const uint32_t stages[2] = {G_STAGE_QUEST, G_STAGE_TOWN};
    for (int t = 0; t < 2; t++) {
        uint32_t st = LD32(stages[t]);
        if (!sane(st)) continue;
        for (int i = 0; i < 3; i++) {  // (0, 1 directional, 2 sky: its links lie 0x10 / 0xc further)
            uint32_t l = LD32(st + 0x178 + 4 * i);
            if (!sane(l)) continue;
            LOG("[dump] %s light %d: %.3f %.3f %.3f, balance %.2f, hunter %08x, area's sets %s\n", t ? "town" : "quest", i + 1,
                LDF(l + 0x50), LDF(l + 0x54), LDF(l + 0x58), LDF(l + 0x38), LD32(l + (i == 2 ? 0x3e0 : 0x3d0)),
                LD32(l + (i == 2 ? 0x3e4 : 0x3d8)) ? "linked" : "NOT LINKED");
        }
    }
}
