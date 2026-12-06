// Built-in fixes of the game's own data, made at start from the player's files (runtime/datafix.c).
#pragma once

// The host folder to layer over the game's RomFS before the mods (services/fs.c), holding the fixed entries as partial
// archives; NULL when no fix is on or none applies. romfs_dir: the game's romfs folder. Makes them on a first start
// (or when a fix's setting or its source changed), finds them after.
const char *datafix_layer(const char *romfs_dir);
