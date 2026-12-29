# Game-action rebinding: implementation notes (M1, the non-hover part of M2, and the Game actions screen)

From the `input-impl` branch (PR 338), written against the author's own research notes ("prototype spec"; not in this
repository). Everything here is **off** unless `[Actions] Enable=1` is in the ini (or it is turned on in the settings
menu, Controls > Game actions): with it off the translators are not hooked and the only changes on the input path are two
mutex-guarded copies in `hle/input.c`. The one hook in place either way is the hunt's pause menu handler, which is only
timed, for the new `[Mouse] MouseCapture = Hunt` (see "Mouse camera" below).

## What it is

The engine builds two views of the pad from one word (the pad's held word, in the engine's own bit layout): `f_5de4b0` (mb1, the
gameplay view: player, town avatar, camera) and `f_5de4f8` (mb2, the ~320 menu readers). `f_5de064` calls them through a vtable
slot and derives cur/prev/trig/rel from the result. Both are pure functions of `r1`. The action layer hooks them (`fnhook_set`, as
`itembar.c` / `mousecam.c` do): `r1 = act_view(view, r1, active actions)`, original, done. Chords, combos and key repeat then come
out of the engine's own edge logic. The Control Type options are never written: the dash action reads `LD8(options+0x446E)` and
delivers R or ZR (the game's own dash role) accordingly.

| file | what |
|---|---|
| `runtime/actions.h`, `actions.c` | registry (50 actions), input names, `[Actions*]` parse / format / save / validate, sampling of the bindings into the active set, `act_view`. Pure C (needs only `config.c`'s key names), host-testable |
| `runtime/hle/input_view.c`, `.h` | the game side: hooks `f_5de064`, `f_5de4b0`, `f_5de4f8`, the player update `f_4a79cc`, the town update `f_48d1f0` and the 15 weapon mappers; context (hunt with the weapon out / away, town), weapon class, current action, the optional pointer feed. `input_view_apply` hooks the first time the layer is on |
| `runtime/settings_panel.cpp` | Controls > Game actions: the bindings as a draft, press-to-bind for the controller and for keyboard / mouse / wheel, saved with the other settings (`act_save`) and in use at once |
| `runtime/hle/input.c`, `.h` | the mailbox: the host stages the action set, `input_set` publishes it with the buttons, `GetNpadState` copies it into the set the game latches (so the buttons the engine saw and the actions come from the same host update) |
| `runtime/host_input.c` | sampler glue: physical state callbacks, the Tier 0 sources of each Switch button, wheel queue, the controller press for the settings menu's capture, control commands `act`, `ptr`, `actstat` |
| `runtime/config.c`, `config_store.c` | skip the `[Actions*]` sections (they are read and written by `actions.c`): no "unknown setting", and saving the settings keeps their lines as they are |
| `tests/test_actions.c`, `make test-actions` | host-only tests (no game files) |

## Actions

Every one of the pad's 16 buttons is an action in each of three contexts (50 actions; `act_order` lists them per context):

* **Hunt** (the gameplay view while a hunter plays): `AttackX` (X), `AttackA` (A, weapon out), `ChordXA` (X and A in one
  frame, no default), `Dodge` (B), `ItemUse` (Y), `Interact` (A, weapon away), `Dash` (the R-role: R, or ZR with the second
  Control Type), `FieldZR` (the other one of R / ZR), `FieldL`, `FieldZL`, `CrossUp/Down/Left/Right` (D-pad), `FieldL3`,
  `FieldR3`, `Pause` (Plus), `Map` (Minus). Besides the buttons, with no default: `Sheathe`, `SheatheRun` and `ChordRXA` (below),
  `HunterArt1-3`, `CameraLeft/Right/Up/Down` (below).
* **Town / Hub** (the gameplay view while the town avatar plays): `TownInteract` (A), `TownCancel` (B), `TownX`, `TownY`,
  `TownRun` (the R-role), `TownZR`, `TownL`, `TownZL`, `TownUp/Down/Left/Right`, `TownL3`, `TownR3`, `TownPlus`, `TownMinus`.
* **Menus** (the menu view, needs `ManageMenus=1`): `MenuConfirm` (A; also `Confirm`), `MenuCancel` (B; also `Cancel`),
  `MenuX`, `MenuY`, `MenuUp/Down/Left/Right`, `MenuTabL/R` (L/R), `MenuPageL/R` (ZL/ZR), `MenuPlus`, `MenuMinus`, `MenuL3`,
  `MenuR3`.

**The principle: rebinding an action never changes a different feature** unless the user merged them, and only the Simple
layout merges (its rows write one binding to several actions explicitly: Confirm = `MenuConfirm` + `TownInteract`, and so on).
So a profile edited in Advanced never moves anything it did not name: the town's actions, the menus', the hunt's, the item
bar's are separate bindings with separate defaults (the game's own button, Tier 0). An earlier version let the town's actions
follow the hunt's and the menus' (`TownCancel` followed `MenuCancel`, then `Dodge`; `TownInteract` followed `MenuConfirm`;
`MenuPlus` followed `Pause`): rebinding Dodge moved the town's B and `Confirm = pad:south` alone moved the town's talk. Those
chains are gone (2026-11-11). What is left follows only **inside one context and one feature**, where the two are the same
game input until the user splits them: `Interact` follows `AttackA` (the hunt's A button), `Crouch` follows `Dodge` (its B
button), `WeaponR` follows `Dash` (the R-role getter). An action with no binding of its own uses the binding of the one it
follows that has one (per device), else its default (Tier 0). An ini that relied on `Confirm = pad:south` also moving the
town's talk needs `TownInteract = pad:south` (the Simple screen writes both).

**The hunt's A button** is one of two actions by the hunter's state, read from `player+0x114C` (u8: 1 weapon out, 0 away;
found by comparing memory snapshots of sheathed / drawn idle, walk, roll and attacks, see Tests): weapon out, A is `AttackA`;
weapon away, A is `Interact` (gather, carve, talk, open). While `Interact` follows `AttackA` they are one button, as in the
game. Once split, `AttackA` with the weapon away presses A only together with `AttackX` or `Dash` (the draw attacks that
need both), or always with `[Actions] SheathedAttackA=1`. The Prowler (no weapon to put away) and a screen that reads the
gameplay view with no hunter get both.

**One input for Interact and other hunt actions** (the quest box with Interact, Dodge and the like on one button). With the
weapon away an input bound to `Interact` and to another hunt action (`Dodge`, `AttackX`, ...) presses A and B (or X) together,
and the game answers the other one: A + B is a roll, so the box never opened. The game does not say beforehand whether
something can be interacted with (the research's flags `P+0x2BF4` / `P+0x1060` do not change near the box: snapshots at the
box and 30 m away, and its Supply Box prompt), so the press is **tried as Interact first** (`act_gate`, game side
`tr_view`; only when the hunter stands still: if the left stick is pushed as the press begins, the roll wins at once and Interact is not tried, so only the standing crouch waits): only A for `[Actions] SharedInteractFrames` updates (default 1, 1..30); if the hunter's action changes in that
time (a common action, not a weapon move: the box opens, `act 1:0x70` came 3-4 updates after the press) it was an
interaction and the other actions stay off for as long as the input is held; if not, they get the press (a roll 1 update
late), and a press that ends sooner still gets a 3-update press of them (a tap is a roll, late). Sharing is decided from the
bindings (`act_interact_share`: the same input, or a chord that holds it, either device, per weapon class): inputs that are not
shared, and the whole of a hunt with the weapon out, are not delayed. Cost: that shared roll starts ~1 update later than a
roll on its own button; the setting trades that against a slow interaction (an NPC that takes longer than that to turn
would be rolled over). `AttackA` is not a contender (with the weapon away it is not delivered).
**Dodge no longer uses this**: with Dodge and Interact on one input the state decides (see "State-scoped actions" above: Dodge
only while the stick is pushed, weapon away), so nothing waits; the gate is kept for Interact sharing with actions that have
no state to tell them apart (`AttackX` ...). At a chest 1 update of waiting was not enough: the hunter crouched.

**Dash and the weapon R-action** are one game input, the R-role getter `f_85f93c` (104 callers). `WeaponR` is the action for
the weapon's side of it; it follows `Dash` until it has a binding of its own. The split is on with
`[Actions] SplitDashWeaponR=1` or as soon as `WeaponR` has a binding (any device or class); off, nothing is added. On: the
translator hook ORs the **virtual bit 0x8000** into the gameplay word while `WeaponR` is active (no pad button gives it;
`Dash` still delivers the real R / ZR), and a hook on `f_85f93c` answers 0x8000 to the weapon's callers and the real role
bit to every other. The callers are told apart by return address (found with the PadRemap mod's getter log and confirmed
here with `MHGU_ACTION_KCLOG=1`, which logs each one once): the 15 classes' code `0x1360000..0x13f0000` and the sites
`0x4a7bb0 0x47d480 0x47d508 0x47d530 0x47d564 0x47cc58 0x47d2fc 0x47d3f8` of the input update; the dash tests
`0x47caa8 0x47cad0 0x47cb48 0x47cc24 0x47cd3c 0x47e7fc` and the two at `0x48d358 / 0x48d3f0` keep the real bit. A mod
that hooks `f_85f93c` before this layer starts keeps Dash and WeaponR one input (log line).

Two places of the input update can't take the virtual bit, and with the split on the HBG never aimed (0.17.1 report: R
did nothing, a ZR given to WeaponR aimed for a frame). Both are `tools/gen.py` PATCHES calling `hle/input_view.c`:
* **The two-button window's saved press** (`0x47d564`, then `and r0, r1, r0, lsl #13` at `0x47d574`): the press that
  opens the window is kept in bits 13..24 of `+0x1444`, gameplay bits 0..11 only, and all twelve are pad buttons (the
  translator's table, main + 0x162aa24: D-pad 1 2 4 8, Y 0x10, X 0x20, R 0x40, B 0x80, A 0x100, ZL 0x200, L 0x400, ZR
  0x800). 0x8000 fell off and the code that closes the window (its getter calls are the dash-classified ones above)
  found no R. `input_view_window_press` keeps it as the real role bit.
* **The R-role hold timer** `f_47e774` (`+0x144c` counting while R is held, `+0x1454` its state: the HBG's quick aim)
  compares the getter's answer with 0x40 to pick R's or ZR's bit from a table: 0x8000 read as ZR. `0x47e7b0` is no
  longer a weapon site, and its two `ldrh r1, [r6]` of the held word (`0x47e7c8`, `0x47e814`) go through
  `input_view_weapon_held`: for the local hunter with the weapon out the role bit there is WeaponR (Dash's R doesn't
  count); with it away it is Dash, as before.
The weapon classes' own 67 calls all use the answer as a bit mask (checked: `and` / `tst` against a held or new word).
Tested with a virtual controller (control file `vpad`) on an HBG: default, `SplitDashWeaponR=1`, and `WeaponR` on L3
(tap: scope, again: out, hold: quick aim; R then aims no more). `hle/combowin.c` (Lenient window) still treats only the
real R / ZR as the modifier: with WeaponR on its own input, R+X+A rolled at high fps gets none of its help (not tested).

**Sprinting sheathes the weapon** (`[Actions] SprintSheathes=1`, off by default; in the settings: Controls > Game
actions, Show: a hunt, *Sprint sheathes the weapon*, Advanced layout, below *Split Dash from weapon R-action*), as in the
later games. A new press of `Dash` while the hunter has the
weapon out (the gameplay view `ACT_VIEW_MB1`, the item bar closed) and `WeaponR` is not active asks for the game's own
sheathe, the walking one when the hunter moves, and the held Dash runs once the weapon is away. The sheathe is asked for
**directly, not with a button**: `act_sprint_sheathe` (actions.c,
host-tested) says so once, in the press's update, from the gameplay translator (`hle/input_view.c` `tr_view`, slot 0),
and an outer hook on the hunter's input update `f_47ca28` (`pl_input`) raises the sheathe's logical keys there:
* How the game sheathes (static research, the generated code and the command tables): the hunter's update `f_4a79cc`
  clears the player's logical keys (held `+0x1414`, pressed `+0x1424`), `f_47ca28` sets them from the buttons, then the
  class mapper adds the weapon's. On a press of Y with the weapon out `f_47ca28` holds keys `0xd` and `0xe` (and `0x1`,
  `0x16`, `0x58` for Y's other uses) and sets bit `0x20000` of `+0x2500`. The command tables (`rPlCmdTblList` in
  `arc\player\quest\w<weapon>_m<style>.arc`, matched by `f_4ecefc`: cmd_type 6 a key held, 7 the stick pushed and a key
  held, 8 a key just pressed) start the standing sheathe `0001:002` on held `0xd` and the walking one `0001:003` on held
  `0xe` with the stick pushed, in every weapon's tables but the Valor style's; nothing else in them is started by those
  held keys (the weapon moves on `0xd` / `0xe` read the pressed set). The game's own "L3 sheathes" option (options
  `+0x43fb == 1`) raises only `0xd`, `0xe` and the `+0x2500` bit, and that is what `pl_input` does, after `f_47ca28`
  (before the mapper, as Y's are), with Valor's `0x5c` (below).
* **The Valor style** has neither of those sheathes (found in the game: Dash did nothing in Valor, sheathed in Guild).
  Its tables (the `_m5` archives, the only ones with these commands) start the Valor sheathe stance `0001:276` (cmd_type
  `0x4006`) on held key `0x5c`. `f_47ca28` holds `0x55`, `0x5b` and `0x5c` while Y is held after a press, in any style:
  its condition is the `0x20000` bit of `+0x2500` (byte `+0x2502` bit 2) that the Y press itself sets, not the style
  (the merged #491 read that bit as "Valor", so a first Sprint after drawing, before any Y, did nothing in Valor); no
  table reads `0x55` or `0x5b`. A Y tap is that stance played out, about 2.2 s standing (1.6 s with the stick pushed,
  then `0002:047`), and the weapon ends up away. Valor's Sword and Shield starts the same stance from a key of its own
  mapper (`0x27`, pressed set, also gated on that bit; `testsave/sns_cmdtables`), not from `0x5c`.
  So `pl_input` raises `0x5c` with `0xd` / `0xe` and the bit (as a Y press does, in any style: only Valor's tables read
  it), and in Valor the stance they start plays out **exactly as after a Y tap**: the shortest Valor sheathe real
  inputs give. Measured (Long Sword, 240 fps, game updates from the press): Y tap standing 522, with the stick 381 then
  `0002:047` (a held R runs from there); Y held into the held stance `0001:277` (after 159) and let go: `0001:280`
  about 42 updates after the release, 508 standing / 367 moving, so only ~0.06 s shorter; B in the stance does
  nothing. Sprint and Sheathe give the tap's numbers (30 fps: 47 updates moving, as Y + R). The held-and-released
  path is not used: it would need a held Y faked for 0.66 s. (c093b54 turned the stance into `0001:280` / `0001:002`
  at once, 0.7 / 1.1 s: faster than Valor ever sheathes, a Guild sheathe on a Valor hunter; reverted.)
  Valor's Sword and Shield starts nothing on these keys: a Valor hunter (equipment info `+0x13c4` -> `+0x4d9`, the
  hunting style 0 Guild .. 5 Valor; `f_6d0788` checks it is <= 5 and tells 2 / 3 apart; 5 on both Valor saves here)
  still drawn and idle (`0001:000`) or walking (`0002:000`) in the next update gets the stance started directly with
  `f_4ab670` (start a player action, as `hle/movelog.c`'s `plact`): the same stance a Y tap gives there (527 updates
  standing, 336 then `0002:047` moving). Nothing here holds or emulates Y, and the stance's hold (its auto-evade, its
  counter) stays on a held Y. In Guild and the other styles the tables start `0001:002` / `0001:003` in the keys' own
  update.
* **Held through a move's recovery**: a move that allows no sheathe yet (a bowgun's shot) ignores the keys, so while Dash
  stays held `pl_input` raises them again each update until a sheathe starts (`0001:002`, `0001:003`, `0001:276`).
  It stops when Dash is let go, the weapon is away, the bar opens or the input is wiped. With `[Actions] Log=1` each
  request logs `sprint sheathe` (or `key sheathe`), and the Valor Sword and Shield's `no sheathe -> 0001:276`.
* So Y is never pressed: no item is used, the Sword and Shield's guard + Y is never reached, and a move that allows no
  sheathe ignores it as it ignores a Y.
* Only where Dash is another input than the weapon R-action, decided per press from the active set: without the split,
  or with `WeaponR` following Dash or bound to Dash's input too, both are active on every Dash press and nothing is asked
  (R stays the guard, the charge, the aim). With the guard held on its own input while Dash is pressed, nothing either.
* Dropped as a button press would be: the hunt's input wiped in that update (a menu open: `pl_no_input` ran just before),
  the quest in state 5, the weapon put away or the bar opened since the press, or no update of the local hunter in that
  frame or the next. The Prowler and "no hunter" (`ACT_VIEW_HUNT_ANY`) get nothing.
* Checked in the game: Guild and Valor sheathe, with the Bow, the Switch Axe (both modes) and a bowgun (#491's author).
  `MHGU_LOG_MOVES=1` logs `is 0001:002` standing, `0001:003` on the move, `0001:276` for Valor's stance. Held through a
  recovery (a Valor bowgun's shot among others): Sprint held at any point of a move sheathes once it ends.
  Valor (2026-11-29, hidden-window rig `scratch-sheathe`, the Valor Long Sword save of `scratch-glav` and
  `testsave/newsave`'s Valor Sword and Shield, 240 and 30 fps): Sprint standing, Sprint with the stick pushed, Sheathe,
  Sprint held through an X attack, a first Sprint right after drawing all give a Y tap's stance, to the update. Not
  checked on a Guild hunter after these changes (no Guild save here; that path is the merged one).

**Sheathe** (`Sheathe = <input>` in `[Actions.Pad]` / `[Actions.Kbm]`; in the settings its own row after *Use item /
sheathe*): sheathing on an input of its own, no default, so nothing changes until it is bound. It presses no button: a
new press with the weapon out (`ACT_VIEW_MB1`) asks for the sheathe as SprintSheathes does (`act_sheathe_key`,
host-tested; `pl_input` raises the keys, again each update while held until a sheathe starts). In Valor it is a Y
tap's stance, as Sprint's (above), held or not: holding the stance stays on Y. Y keeps sheathing as before, on purpose:
with most weapons an item needs the weapon away, so a use-item press (or mashing it) puts it away first, as in the newer
games. Checked in the game: a tap sheathes (Valor: as a Y tap), Y unchanged.

**Sheathe and run, holding the Valor stance** (`SheatheRun = <input>`; in the settings its own row after *Sheathe
weapon*), no default. Asked for in #606: Sprint with SprintSheathes on R1 put a Valor hunter's weapon away at once, where
the player wanted the stance held for as long as the button is. The other two stay as they were, for the binds people have:
* Weapon out, a new press: the sheathe, asked for as `Sheathe` does (`act_sheathe_run_key`, host-tested). It is an action
  of its own, so it needs neither SprintSheathes nor the split; it never presses R with the weapon out (`scopes[]`).
* Weapon away: the dash button (R, or ZR with the second Control Type), so the held input runs once the weapon is away.
  In a town it does nothing (`TownRun` runs there); in the Simple layout, giving it Sprint's input takes only the hunt's
  Sprint, and the town's run keeps it.
* **Valor: the stance is held while the input is.** `f_47ca28` raises key `0x56` in every update Y is not held, and the
  stance's state function reads that key and nothing else for the hold (`0x4e2950` as the action starts, `0x4e29fc` in
  each update of the local hunter): the first one seen latches "let go" (`player+0x6`) and the stance goes on to the
  sheathe. So from a press with the weapon out until the input is let go, `pl_input` clears `0x56` and raises what a held
  Y does: `0x55`, `0x5b`, `0x5c`, the `+0x2500` bit and, for the Sword and Shield without the guard, its mapper's `0x27`
  (pressed set). No button is pressed. With `0x5c` / `0x27` held the tables start the stance again after a move out of
  it, when a held Y would. A menu opened ends the hold, as Y's.
* A run that goes into a draw attack with the input still held does not sheathe: only a new press does.
* Checked in the game (2026-12-29, `scratch-i606`, `MHGU_LOG_MOVES`, 120 and 30 fps), each beside the same input on Y:
  Valor Long Sword and Sword and Shield, a tap, held 3-4 s standing and walking, held from an attack, X out of the stance
  and back into it, the start menu opened in it: the same actions, to 0.04 s (120 fps: 0.01-0.02). Guild (the style byte
  poked): `0001:002`, then the run `0002:002` until the input is let go. Not checked: the stance's auto-evade taking a hit
  with it held, the other weapons in Valor, online.

The table was full at 64 actions (the set was a 64-bit mask): it is `ActMask` now, 128 bits, `ACT_BIT(id)` for one action.
Never `1ull << id`: for an action past 63 that is another action's bit.

**R + X + A on one input** (`ChordRXA = <input>`; in the settings its own row after *X + A together on one input*), no
default. Asked for by a player: with the weapon away, X while moving draws into the moving attack (the Long Sword's
overhead), and only R + X standing or R + X + A gives the other draw (the Long Sword's spirit draw, a shield weapon's
guard), so moving it needed all three buttons at once. It presses no button: a new press in a hunt (weapon out or away,
`ACT_VIEW_MB1` / `ACT_VIEW_SHEATHED`, the bar closed; not the Prowler) leaves in the player what the game's input update
`f_47ca28` leaves in the update it reads R + X + A together, and nothing else:
* `f_47ca28`'s two-button window resolves the three into bit `0x400` of the input bits `+0x1444` (`0x80` R + X, `0x40`
  X + A, bit 0 a window running) and, in that update, holds logical keys `0xf`, `0x10`, `0x12`, `0x13` (`0x47d3a4`;
  R + X gives only `0xf` / `0x10`, R held + X + A the same four). The class mappers run next and read the bit: the
  Lance's raises its weapon key 2 (`0x13775ac`, Guild's charge `0010:003` in table T000), the Hammer's key `0xc`
  (`0x136f48c`). The next update clears bits 1..12 (`0x47d524`).
* `pl_input` (after `f_47ca28`, before the mapper) sets the bit and the four keys for that one update, as the buttons do:
  a move that takes no input then lets it go. A window a real press opened is closed (left running, the bit would
  stay another update). The press is noticed in the gameplay translator (`act_chord_rxa`, host-tested) and dropped where
  a button press would be: the input wiped, quest state 5, the bar open.
* R is not held, so nothing of R's own comes with it (with the weapon out a held R guards; sheathed and moving, it runs).
Checked in the game (240 fps, `scratch-rxa` hidden-window rig, `MHGU_LOG_MOVES`), each against the real R + X + A:
Long Sword (testsave/save_0, Valor) weapon away standing and moving `0010:021` both (X moving `0010:003`, R + X
standing `0010:021`); Lance (the same save's box turned into Lances) away standing and moving `0020:007` both, Valor and
Guild (the style byte poked to 0 in the Pub, `run_guild.sh`); Guild Lance weapon out: the charge `0010:003`, then the
same updates as an 8-frame real press from the same spot (how long a charge runs varies between runs either way; R
held through it guards, `0010:012`). Not checked: the Gunlance, the Hammer and the other weapons' R + X + A, online.

**Camera keys** (`CameraLeft` / `CameraRight` / `CameraUp` / `CameraDown = <input>`; in the settings four rows after
*Hunter Art 3*), no default. Asked for by players who want the camera on the arrow keys: only some of the game's Control
Types turn the camera with the D-pad. They press no button: while held, the hunt camera's own angles turn at
`[Controls] CameraKeySpeed` degrees a second (default 165, 10-720; up and down at 3/8 of it), in `runtime/hle/mousecam.c`
where the mouse turns them (`take_turn`: the quest camera's stick handler `0x2255cc`, and while aiming `0x4a1738`), so
the keys work wherever mouse look does, aiming included, and nowhere else (cutscenes, menus, towns: the handler doesn't
run). Each direction turns as the mouse or the right stick moved that way, with the game's camera invert options (not
`MouseInvertY`). The right stick at full tilt turns about 166 degrees a second across and 62 up and down (measured
2026-12-10, quest 101, 240 fps); the default and the 3/8 match it. To put them on the arrow keys, which Tier 0 gives the
D-pad: in the Simple layout binding a camera row takes the key from the D-pad row (hunt and town); in Advanced bind
`CrossLeft` etc. elsewhere or to `None`. Needs `[Actions] Enable` (on by default). Checked in the game (hidden-window rig
`scratch-cam`): each key against the stick's direction, `act` injection and real keys bound in the ini. Not checked:
aiming, the Prowler, a controller button bound to them.

Weapon classes for per-class overrides: GreatSword SnS Hammer Lance HBG LBG LongSword SwitchAxe Gunlance Bow DualBlades Horn
InsectGlaive ChargeBlade Prowler.

## State-scoped actions (the general mechanism)

The game has few buttons and many consumers: one A press is an attack, an interaction, a menu confirm, a talk, the item bar's
next item. The layer takes them apart by **the state the hunter is in**, not by timing: every action has a *scope* (`scopes[]`
in `actions.c`: flags it requires, flags that forbid it, and the bits it applies to), the translator hook builds the hunter's
state for the frame (`state_of`: weapon out / away, item bar open, left stick pushed or not), and a bit is delivered only by
the actions whose scope matches. Actions with no scope deliver always, so with nothing bound every state gives the word it was
given (the golden test runs over the hunt in each state, the item bar open or not, the town and the menus).

| state flag | where it comes from |
|---|---|
| weapon out / away | `player+0x114C` (u8), as above; the Prowler and "no hunter" count as both |
| item bar open | vfunc `+0x25c(player, 1)` of the hunter (hle/itembar.c: it is true while L is held and the bar may be used), called from the player update hook and latched for the translator: one frame of latency |
| left stick pushed | the engine word's left-stick direction bits `0xf0000` (past half way) at the translator |

| scope | action | what it means |
|---|---|---|
| weapon away only | `Interact` (A) | gather, carve, talk, open; the weapon-out A is `AttackA` |
| not while the bar is open | `AttackA`, `Interact`, `ChordXA` (its A), `ItemUse` (Y) | the bar owns A and Y then; B is not the bar's: `Dodge` and `Crouch` are untouched |
| only while the bar is open | `ItemBarRight` (A), `ItemBarLeft` (Y) | L held: A scrolls right, Y left |
| weapon away, Crouch split | `Dodge` only while the stick is pushed, `Crouch` only while it is not | the roll and the crouch are one game B |

**The item bar.** With L held the hunter's item bar scrolls on A (next item) and Y (previous item): the same bits as attack /
interact / chord (A) and use item (Y), so rebinding any of those used to change how the bar scrolls (`itembar.c` names the
game's actions: `0xa` right, `0x9` left; `0xa` is the attack A's set-C event and `0x9` use item's, so the left is Y, not B:
with the Hammer in quest 101, L + A went `0x28 -> 1 -> 2` and L + B did nothing). Now, while the bar is open, A and Y in
the gameplay word come only from `ItemBarRight` / `ItemBarLeft` (defaults: Tier 0's A and Y, so nothing changes until they
are bound) and `AttackA`, `Interact`, `ChordXA`'s A and `ItemUse` are silent for those two bits; when the bar is closed the
bar's two deliver nothing. B is not the bar's, so `Dodge`, `Crouch` and the town's B are not touched by it. The bar's
inputs are claimed among themselves only (a physical input given to the bar's A is not taken away from the defaults of the
hunt's other actions, and the other way round). In Simple they are two rows after Dodge / Crouch.

**Crouch.** B with the hunter standing still is the crouch, B with the left stick pushed is the roll; one game button. `Crouch`
(default: Dodge's input, so nothing changes) splits them once it has a binding of its own on any device or class, **or**
when `Interact` and `Dodge` are on one input: with the weapon away `Crouch` then delivers B only while the stick is not
pushed and `Dodge` only while it is. Interact and Dodge on one input is therefore a pure interaction standing still (only A:
nothing crouches, nothing waits) and a roll while moving (A and B: the roll wins); a separate Crouch input crouches
standing and does nothing moving. `Crouch` may not share an input with `Interact` (Simple: binding one takes the input off
the other; Advanced: red warning; in play Interact wins standing still and `act_validate` says so). With the weapon out both
deliver B as before, because weapon B-actions (Lance, Switch Axe, Insect Glaive, bowguns, Prowler) are read standing and the
roll / crouch confusion only exists with the weapon away. A stick pushed less than half way counts as standing: a crouch
input still gives the game its B, and the game rolls if it walks.

This replaced the "Interact first" delay for Dodge: it was tried first for `SharedInteractFrames` updates and then the roll
went through, and at a chest 1 update was not enough (the hunter crouched). The gate (`act_gate`, `SharedInteractFrames`) is
kept only for Interact sharing an input with other hunt actions that have no state to tell them apart (`AttackX` ...).

## The open/talk key (`OpenTalk`, `ConfirmTargets`)

One button of the game is many things: with the weapon away A gathers, carves, opens a box, talks, lies in a bed and
starts a climb. The layer had one `Interact` action for all of them, so a player who wants A to be the roll (as in the
later games) cannot also have A open a box: A and B together are the game's roll.

Everything here is in terms of the layer's *actions*, not of the pad's letters: which action a button has is the
player's binding (`[Actions.Pad]`), and a profile that puts Dodge on the bottom button and AttackA on the right one is
as much a case as the game's own.

What the hunter stands by is readable: `player+0x32B4` (u32) is the category of the interactable in range, 0 when there
is none. Found by diffing player memory snapshots (`MHGU_PLSNAP`) taken by a supply box, beds, an NPC and gather points:
every gather point gives 1, the supply boxes 5 and 9, a bed 8, an NPC 13, the carrier 17, and nothing in range 0. Different objects of
one kind give the same value, so it is a category, not an object id.

`[Actions] ConfirmTargets` lists the categories that are "open / talk"; the ones measured so far are the default, so
an ini only needs the line to change them (an empty value turns `OpenTalk` off). They split the one A button in two: at
such a target (with the weapon away) `OpenTalk` presses A and `Interact` is silent; anywhere else `Interact` presses A
(gather, carve, climb, the wall jump) and `OpenTalk` is silent. A category that is not listed keeps the interact key -
the list is a set of exceptions, not a complete map of the game's interactables.

The split is on only while `OpenTalk` has a binding of its own (for either device, base or a weapon class). Without
one there is no open/talk target anywhere: `Interact` presses A at a box as it always did, and `OpenTalk` never does.
So an ini from before `OpenTalk` existed that moved `Interact` to another input keeps opening, talking and sleeping
with it, and an ini with no bindings at all is the game's own. (Merged first without this, PR #417: such an ini lost
the box, the bed and the NPCs, since its `Interact` gave the press up to an `OpenTalk` it had never bound.)

`OpenTalkAlsoInteract=1` is the other way round: at an open/talk target both keys press A, so a player can keep one
interact key working everywhere and only *add* a key for the roll. Off by default: then the two keys are two halves of
one button, which is what makes "A confirms, B gathers" possible.

`TargetLog=1` is how `ConfirmTargets` is filled in: one line each time the category of the interactable in range changes,
and nothing else (it does not need `Log=1`, which writes a line every frame).

```
[target] category 5
```

Walk up to each kind of interactable once and the log has its number; the ones that should open or talk go into
`ConfirmTargets`.

Both are in the settings screen too (Controls > Game actions, Show: a hunt): *Open / talk targets* (the list, typed on
the keyboard) and *Target log* (the log line). Saving applies them at once, without a restart.

`OpenTalk` on an input of its own shares that input with the roll: at an open/talk target `Dodge` and `Crouch` step
aside *when `OpenTalk` is held as well* (the two on one input, the target deciding what the press is), and elsewhere the
roll keeps it. On a separate input the roll is untouched everywhere.

An empty `ConfirmTargets=` (the default is 5,8,9,13,17) changes nothing at all: no category is an open/talk one,
`OpenTalk` never delivers a bit, and `Interact` keeps every input it had.

```ini
[Actions]
; ConfirmTargets: only needed to change the default 5,8,9,13,17 (empty: OpenTalk off)
; OpenTalkAlsoInteract=1: the interact key presses A at an open/talk target too
; TargetLog=1: log the interactable's category as it changes, for filling ConfirmTargets in
[Actions.Pad]
OpenTalk = pad:south   ; A: the box, the bed, the NPC
Dodge    = pad:south   ; A: the roll and the crouch everywhere else
Interact = pad:north   ; B: gather, carve, climb, the wall jump
```

A climbable wall has no category (0), so A there is the roll and `Interact` climbs. The wall's own buttons (B: the slide
and the fast climb; A: the wall jump) are the game's and are not touched.

## Consumer map (hunt and town; what is separable now)

Bits are the engine / hunter-copy ones (INPUTS-MASTER B.1). "Separable now": the layer has an action or state for it. "Gate
known": a state discriminator exists but is not wired. "Not yet": the game reads the shared bit in one place and decides by
internal state we cannot see from the translator. Sources: research docs `INPUTS-MASTER.md`, `ACTIONS.md`, `actions.csv`.

| consumer | bit | what tells it apart | status | what it would take |
|---|---|---|---|---|
| attack A (weapon out) | A | weapon out (`+0x114C`) | **separable now** (`AttackA`) | - |
| interact: gather, carve, talk, open | A | weapon away | **separable now** (`Interact`); chest / NPC / gather never reached in a hunt: only "A reaches the game in the right state" is verified | a hunt at a chest and an NPC to confirm |
| item bar next / previous | A / Y with L held | bar open (vfunc `+0x25c(player, 1) != 0`) | **separable now** (`ItemBarRight/Left`) | - |
| draw weapon | X (sheathed) | weapon away | **separable now** by state: `AttackX` is one action both ways; a scope `AttackX` weapon-away only would give a separate "Draw" | a `Draw` action with scope `req AWAY`, 20 lines |
| attack X | X | weapon out | **separable now** (`AttackX`; draw is the same input) | as above |
| sheathe | Y (held keys 0xd / 0xe; Valor 0x5c) | weapon out | **separable now** (`Sheathe`, `SheatheRun`, raised directly; Y still sheathes) | - |
| use item | Y | weapon out/away | **separable now** (`ItemUse`) | - |
| roll | B + stick | stick pushed, weapon away | **separable now** (`Dodge`, split mode) | - |
| crouch | B standing still | stick not pushed, weapon away | **separable now** (`Crouch`) | - |
| weapon B-actions (Lance guard, SA, IG, HBG / LBG cancel, Prowler commands) | B | weapon class + move | gate known (class `g_var`, move `act_st:act_no`) | a `WeaponB` action: virtual bit like `WeaponR` + the 15 mappers' B tests (`trig16 0x80`) |
| dash / sprint | R-role | by caller of `f_85f93c` | **separable now** (`Dash`, `WeaponR` split) | - |
| weapon R-action: guard, charge, aim | R-role | caller of `f_85f93c` | **separable now** (`WeaponR`); ~80 other callers (prompts / flags) still read the real R | classify the rest of the callers (P16) |
| X+A chord (tackle / special), R+X, R+X+A | X+A / R+X(+A) | the engine's own two-bit test | `ChordXA` and `ChordRXA` (sets the game's result, not the buttons) now; R+X not | an R+X action the same way (bit `0x80`, keys `0xf` / `0x10`) |
| quick action / ammo / coating select | D-pad (RS by Control Type) | weapon class (HBG, LBG, Bow, Prowler read it in the mapper) | **separable now** as `CrossUp..Right` for all; not per use | per-use needs the mapper events (U-5) |
| camera reset / lock-on, town L action | L-role | none seen | **separable now** (`FieldL`); lock-on vs reset not separable | event names (U-5) |
| target camera ZL / ZR roles | ZL / ZR | none | **separable now** (`FieldZL/ZR`) | - |
| left stick click action (flag G) | L3 | Control Type sub-option | **separable now** (`FieldL3`) | - |
| right stick click | R3 | Control Type | **separable now** (`FieldR3`) | - |
| pause menu / map | Plus / Minus (mb1 and mb2) | hunt vs menu | **separable now** (`Pause`/`Map` vs `MenuPlus/Minus`) | - |
| mash / struggle | any of A B X Y L R | none (reads the six bits, mask `0x00FF05F0`) | follows the bits: not separable | a state gate on "struggling" (not found) |
| town: talk, X / Y / B / L actions, run | A X Y B L R | town context | **separable now** (`Town*`, independent) | - |
| town hot buttons (Hunter Search Y, World Map X) | mb2 Y / X | menu view | **separable now** (`MenuY`, `MenuX`) | - |
| village Multiplayer / ZR hot buttons | mb1 ZL / ZR on a menu-like screen | gameplay view with no hunter | `FieldZL/ZR` ("no hunter" = hunt actions) | a menu-like-screen state (`f_6eeb78` pad owner gate) |
| craft viewport zoom / rotate | mb1 ZL / ZR | gameplay view in a menu | same | same |
| menus: confirm, cancel, X, Y, tabs, pages, cursor, Plus, Minus, L3 / R3 | mb2 | menu view | **separable now** (`Menu*`) | per-screen: not yet (a button means the same in every menu) |
| raw-word readers (title ZL+ZR, options L+R, R3) | pad word | bypass both views | not separable | hook the raw readers (4 functions) |
| gestures | via the Plus menu list | - | menu action, not a field one | - |
| event / cutscene skip | A (host `evskip`) | host | follows the host's A, not the action layer | read the actions instead of the Switch A |

**Not yet separable, ranked by what the user likely wants next** (cost and benefit): (1) weapon B-actions apart from the roll,
for the five classes that use B, high value for Lance / Switch Axe / bowgun players, medium cost (a `WeaponB` virtual bit like
`WeaponR`, the 15 mappers read `trig16 0x80` directly); (2) a separate Draw (state is known: weapon out / away;
Sheathe is done, see above), low cost; (3) R+X and R+X+A chords, low cost; (4) the village
ZL / ZR hot buttons and the craft viewport, medium (needs a menu-like-screen state); (5) cutscene skip on the action layer,
low; (6) mash / struggle and the raw-word readers, not worth it.

## ini

```ini
[Actions]
Enable=1                  ; 1 is the default (no section at all too); 0: nothing hooked, bit-for-bit the game's own input
ManageMenus=1             ; the menu view too
SheathedAttackA=0         ; 1: AttackA presses A with the weapon away too (only matters once Interact is bound)
SprintSheathes=0          ; 1: Dash with the weapon out sheathes it (only where Dash is another input than WeaponR)
ConfirmTargets=5,8,9,13,17 ; OpenTalk's targets (the interactable's category, see above), only with OpenTalk bound; empty: off
Pointer=0                 ; feed the engine's (dormant) pointer block: experiment, see P1 below
Log=0                     ; one line per frame (env MHGU_ACTION_LOG=1); env MHGU_ACTIONS=0|1 overrides Enable

[Actions.Pad]             ; pad:south east west north (positions), lshoulder rshoulder ltrigger rtrigger lstick rstick
Dodge   = pad:north       ;   dpup dpdown dpleft dpright start back, guide touchpad rpaddle1 lpaddle1 rpaddle2
                          ;   lpaddle2 misc1..misc6, or pad:#N (SDL_GamepadButton index): the extra buttons work here only
ItemUse = pad:east | pad:lshoulder+pad:rtrigger     ; up to 3 alternatives, '+' for a chord of up to 3 inputs
AttackA = None            ; None: unbound on purpose (an action not listed keeps what Tier 0 gives it)

[Actions.Kbm]             ; key:<SDL name, spaces and case ignored>  mouse:left right middle x1 x2 wheelup wheeldown
Dodge = key:space
MenuConfirm = mouse:left | key:return
MenuCancel  = mouse:right
MenuUp = mouse:wheelup
MenuDown = mouse:wheeldown

Interact = key:f              ; gather / carve / talk on F, Attack A stays where it is

[Actions.Pad.Weapon.Hammer]   ; sparse override for one class, resolution: Weapon.<Class> > base > followed action > default
AttackA = pad:north
```

`sw:A`, `sw:Dash` etc. are also accepted: "what the settings' own controls (Tier 0) give that Switch button".
**Defaults are exactly Tier 0**: an action with no entry reads the Switch button Tier 0 gives it (`sw:` sources of the controller
and of `[Keybinds]`, scripted input included), so `Enable=1` with no bindings plays like `Enable=0` (golden test T0 below). A device
list overrides that device's half only: `[Actions.Pad] Dodge = ...` leaves the keyboard's Dodge on `[Keybinds]`' B. A physical
input bound to an action is **claimed** in that view: the default of the other actions of the same view no longer reads it, so a
swap needs no second line (Dodge on north no longer also attacks with X, which north was).
`act_validate` (at startup, in the log) warns about: two actions on one input in one context (another context is not a
conflict; `AttackA` and `Interact` on one input are not one either), a key the recomp keeps for itself (Esc, F1, Insert,
F7-F12), and notes that Dodge shares its game input with the weapon B-actions (they are rebound together) and, until the
split is on, Dash with the weapon R-action. Every button is an action now, so a controller button given to an
action no longer also reaches the game as its own Switch button in that context.

A scripted press (`MHGU_INPUT`, the control file's `A 8`, quickhunt) is the game's own button whatever is bound: it presses
the actions that deliver that button (so quickhunt still gets through the title with `MenuConfirm` rebound).

## The Game actions screen (settings menu, Controls > Game actions)

The screen shows the bindings of **one control scheme** at a time, named in its title ("Game actions: Controller" /
"Game actions: Keyboard"), and has two layouts. Top rows: Rebind game actions (Enable), Also in the game's menus
(ManageMenus), **Layout** (Simple / Advanced), **Control scheme** (Controller / Keyboard). Both are kept in the ini:
`[Actions] Scheme=Controller|Keyboard`, `Layout=Simple|Advanced`, written only once the player picked them. Without a
`Scheme` the screen opens on the device a button was last pressed on (`host_input_last_device`: the controller if the menu
was opened with Plus + Minus, the keyboard after F1). Without a `Layout` the screen is Advanced (`act_layout`), and Reset game
actions puts it back to Advanced along with the bindings; picking Simple writes `Layout=Simple`, so it stays Simple.

**Advanced** is the screen as it was: Attack A also interacts, Split Dash from weapon R-action, For (All weapons / one
class: then only the hunt's actions), then every action by context (Hunt / Town and Hub / Menus) with what it reads now:
its inputs, `Default`, or the inputs of the action it follows (`same as <Name>`); red with `also: <Name>` when another
action of that context is on the same input (no automatic change).

**Simple** (`ActRow`, `act_row_*` in actions.c: pure, host-tested) lists 30 merged rows in two groups. Hunt and town:
Attack X (+ the town's X), Attack A, X + A, Dodge, Use item (+ the town's Y), **Gather / open / talk, weapon away** (the
hunt's `Interact`, ini name unchanged), **Sprint** (`Dash` + the town's run) and **Weapon action: guard, charge, aim**
(`WeaponR`), always two rows, L / ZL / ZR (+ the town's), the four D-pad directions (+ the town's), L3 and R3 (+ the town's and
the menus'). Menus: **Confirm / talk / examine** (`MenuConfirm` + the town's `TownInteract`), **Cancel / back**
(`MenuCancel` + `TownCancel`), Start menu (+) and Minus (-) (the hunt's, the menus' and the town's), menu X / Y, the four menu
directions, tab left / right and page left / right. Every action is in exactly one row (host test). A row is its head and its
members; setting it writes the head and clears the members so that they keep **following** it (the follow chain), and gives a
copy to a member that does not follow (the menus' L3). A row whose members read something else (edited apart in Advanced)
shows "Custom (differs by context: see Advanced)"; Set overwrites all of them. No per-weapon rows (a note points to
Advanced).

**Taking an input away (Simple only).** After a row is given an input, every other row that is read in a common context
(hunt, town or menus; a row's contexts are its members') and holds that exact input as a single-input alternative loses it;
a row left with no input is **not set** (`None` in the ini; the engine then gets nothing for it). The input is also taken
from a row that reads it **by default** (what Tier 0 gives that Switch button for the scheme: `host_input_sw_sources`, so
Confirm on the bottom button takes Cancel's default). Left alone: rows that follow another (the owner is the one that
changes), and the hunt's `Interact`, which may share an input with other hunt actions by design (the Interact-first gate).
Not set rows are red ("Not set: choose a button"), counted in a red "Actions not set" row at the top, and the choice itself
says which rows lost the button. Save works but warns, in red, when Confirm or Cancel is not set (the menus could not be used
or left with that scheme). Advanced and the engine never see any of this: both layouts write the same per-action keys.

Rows' editing: Set (press the input: any controller button or trigger; a key, mouse button or wheel notch; Esc cancels, the
controller's choice also after 8 s; the button chosen is not also a press in the menu), Add another (up to 3), Not set
(`None` in Advanced), Default. Chords (`a+b`) are ini-only. The bindings are a draft like the other settings: Save writes
the `[Actions*]` sections (every other line of the ini is kept) and they are in use from the next frame; turning Enable on
hooks the game then, with no restart, and turning it off makes the hooks pass the pad through.

**The drawing and the context tabs (phase 2, `runtime/binding_view.*`, `draw_bind_*` in settings_panel.cpp).** A controller
outline (Controller scheme) or a keyboard with the mouse (Keyboard scheme) is drawn from the same bindings as the rows. The
focused row (controller / keyboard focus) or the one just chosen glows its input(s) with a leader arrow to a chip naming the
action; hovering a row rings its input; hovering an input (the key, or its chip) says what is on it; clicking an input while a
row is capturing binds it (the same path as a pressed input: reserved keys such as Esc and the stick's directions are refused
with a message), and clicking an input with a row focused and nothing capturing gives it to that row. The drawing follows the
chosen weapon class (Advanced) and the tab. **Tabs** Hunt / Town / Menus (the Show row, or L1 / R1 on the controller) show
one context at a time, so conflicts are per context; **Keys** shows the keyboard-only inputs (movement, Walk, item bar left /
right on keys and the wheel, chat key). These are not new settings: they edit the existing `[Keybinds]` (`s.draft.binds`) and
the old Keybinds submenu still works on the same values. The Plus + Minus menu chord is a toggle (`menu.chord`) on the
Controller Menus tab.
Layout of the window: **beside** the list when the screen has the room (the list is narrowed to give the drawing about 72
font-heights), **inline** above the rows otherwise; windows at least 50 font-heights tall that are too narrow for beside use
a drawing over the list. Below that (about 800x450) the drawing is inline and scrolls with the rows: still usable, not ideal.
`bv_fit_width` picks the widest drawing that fits the height (chips as side columns or as tiers above and below).
**Held inputs** light up live: pad buttons from the SDL state, keys / mouse buttons / wheel from `ui_keys` / `ui_mouse` in
host_input.c (kept apart from the game's `keys[]` because the overlay swallows the events while the menu is open;
`host_input_held`). In the menu the pad's bottom button is Back, so use the sticks' clicks to test the glow.
Limits: the sticks' four directions are drawn but cannot be bound (BV_STICK_*; stick clicks can); the pad's own wedge areas
of the drawing are hit-tested as polygons, small keys of the keyboard are targets of their own. Hidden-run screenshots:
`build\shots\` (p2*).

## Control commands (control file, `MHGU_CONTROL`)

`act <Name> [frames]` holds the action for that many presented frames (default 8; needs Enable=1), `ptr <x> <y> [0|1]` / `ptr off`
the pointer in the 1280x720 UI space (Pointer=1), `actstat` logs the layer's state (context, weapon class, current action
`act_st:act_no`, dash role, active actions), `wheel <n>` is a wheel (one press per notch for an action bound to the wheel).

## Tests and results (2026-11-09, this machine; vanilla, hidden window, a copy of the save without mod files)

* **Host** (`make test-actions`): 1,835,074 checks, 0 failures. Registry, ini parse / format round trip / unknown names / back-compat
  (no section, Enable=0, other sections ignored), validation, chords and alternatives, per-weapon variants, suppression, injection
  and the **golden property**: for all 65,536 Tier 0 button words x both dash roles x 7 noise words (stick bits, bit 24...),
  `act_view` returns the engine word unchanged in both views. `make test-settings` still passes.
* **T0 golden, in the game** (`Enable=1 ManageMenus=1`, defaults, `Log=1`, scripted presses of A B X Y L R ZL ZR D-pad Plus Minus
  L3 R3 and the stick, in quest 101 with the Hammer and in the village including the Plus menu): the word given to the translators
  equals the one that comes out in every frame, and mb1/mb2 `cur` equals the engine's own translation of it (so the hook is pure,
  P6): quest 2837 frames (381 with input), village and menus 2829 frames (381 with input), 0 mismatches.
* **T1 swap** (`Dodge=pad:north`, `ItemUse=pad:east`, `Dash=pad:west`, `AttackX=pad:south`, `AttackA=pad:rshoulder`, `ChordXA=pad:lshoulder`,
  an SDL virtual controller driven by the control file, so real physical buttons): north (Tier 0's X) gives the game B (log: in
  0x1000, out 0x4000, cur 0x80) and the hunter rolls (`is 0001:023`, then `0001:024`); east gives Y (the item bar, nothing in the
  moves log: no item selected in this save); south gives X: from sheathed it draws (`0001:001`); rshoulder gives A: `0010:000`
  (Hammer) / `0010:008` (Bow) / `0010:004` (HBG); lshoulder gives X+A: `0010:001` (Hammer), `0010:026` (HBG).
  `act Dodge 8`, `act Dash 120` inject the same words (8 and 119 frames in the log).
* **T2 dash** (west -> Dash, stick up held): sheathed Hammer `is 0002:002` ... `0002:003` at the exact frames of the hold; drawn
  `0010:007, 017, 008, 012`. With the option byte `+0x446E` set to 1 in memory (peek / poke, restored; nothing on disk) the layer
  delivers ZR (0x800, mb1 cur 0x800) instead of R (0x200) and the hunter does the same move sequence.
* **T3 attacks**: Hammer, HBG (class 4) and Bow (class 9, weapon swapped in the town of the save copy with the research tree's
  `itweapon`, quest 404, `MHGU_DUMMY=1`): Dodge, X (draw), A and X+A start game actions as listed; the class was identified by the
  mapper hooks (`weapon 4 (HBG)`, `weapon 9 (Bow)`). Only that the game's action changed is verified, not which move it is.
* **T4 menus** (`ManageMenus=1`, Kbm `MenuUp/Down = mouse:wheelup/down`, `MenuConfirm = mouse:left`, `MenuCancel = mouse:right`):
  Plus menu in the village: `wheel -3` = three separate Down presses, the cursor goes Item Pouch -> Quest Info; Confirm on Item Pouch
  opens the pouch, `wheel -2` moves two rows, Cancel closes it and then the menu. Screenshots were compared by eye. `MenuTabR`
  (R) did not change the pouch page (the pouch's pages are not on R); the bit is delivered (log).
* **Enable=0**: a run without `[Actions]` logs nothing from the layer, `act` answers "[Actions] Enable is 0", and the controller's
  south button (Switch B) rolls as before.

## P1 (does any widget react to the pointer?): no, in every screen tried. Hover is not implemented.

With `Pointer=1` the feed works (P2 confirmed: `sPad+0x68DC/E0` = 640,360 -> the mb2 pointer block `+0x6C18` X/Y/prev/older follow,
and with `ptr x y 1` the pressed flag (`+0x6C30`) is set, `changed` too). The held-word bit 24 is stripped by `f_5de064`, no pad
bit reaches the game. But: with the pointer over the rows of the Plus menu (rows 4 and 7), pressed on a row, at (0,0), (1279,719),
(640,360), the selection never moved, nor did a press confirm anything; the same in the Item Pouch. With the research tree's
`itfn` on all 20 reader functions of the block (`772358 80314c 803224 805090 80bbb0 80bc60 81092c 8109d0 8517a0 8517d8 8529ac 8529ec
8560c4 8560fc 858f00 858fe4 8590bc 8b5e98 8b6d0c 8b9604`) **none was ever entered** in: Plus menu (and its second page), Item Pouch,
Combine, Combo List, Quest Info (disabled in the village), Palicoes, Hunter's Notes, Friends, Chat, and the village hot keys X (world
map) and Y (hunter search) (those two opened or not was not checked by screenshot). Only `f_5de9cc` runs, every frame whatever
the pointer does. So the vanilla list controllers and these screens do not use the pointer block: `Pointer` stays an opt-in
experiment (default 0), there is no real-mouse feed, no cursor and no hover. Screens not probed: title, quest board, counter,
smithy, equipment box, item box, shop, map, options: hover there is unknown (the readers could be live in one of them).

## Tests of 2026-11-11 (state-scoped actions; hidden window, a copy of the save, virtual controller)

* **Host** (`make test-actions`): 4,588,559 checks, 0 failures. The golden property now also runs over the hunt with the
  weapon away and unknown, and with the item bar open (every Tier 0 word comes out unchanged), plus: Crouch / Dodge /
  Interact in each state and with the stick, Interact winning an input with Crouch, the auto split (Dodge + Interact on one
  input), the item bar's A / Y with Use item moved, the bar's own actions moved, the town and menu actions following
  nothing, the Simple rows writing the town explicitly. `test-settings`, `test-settings-panel`, `test-settings-locale` pass.
* **Item bar** (quest 101, Hammer, sheathed, L held through the virtual pad, `peek` of `player+0x3298`): vanilla ini:
  L + east (A) `0x28 -> 1 -> 2`, L + west (Y) `2 -> 1 -> 0x28`, L + south (B) nothing, east / south alone nothing. With
  `MenuConfirm = MenuCancel` swapped, `TownInteract`, `Dodge` and `Interact` moved to south, the same sequence (`28 1 2 1 28`);
  before the item bar context the same run did not scroll right on L + east (A was dropped: weapon away with `Interact`
  moved). With `ItemBarLeft = pad:east`, `ItemBarRight = pad:west` the bar turns the other way and only the bar: L + east
  `0x28 -> 0x12 -> 0xc` (left wraps to the last item), L + west `0xc -> 0x12 -> 0x28`; the log shows the bar open (`bar 1`)
  exactly while L is held and the gameplay word A / Y coming from the bar's two actions.
* **Quest Box** (quest 101, `questbox` spot): with `Interact` and `Dodge` on south and `Crouch` on west, south held 0.6 s and a
  0.08 s tap open the Supply Box; every frame of the press gives the game only A (never B), from the first. 300 units away
  with the stick pushed the same input gives A + B from the first frame (the roll). Standing, south gives A only (no crouch,
  nothing to interact with); west standing gives B (the crouch), west with the stick pushed gives nothing. With `Crouch` on
  Interact's input too the log says `conflict: Crouch and Interact are both on pad:south` and standing still the input is A
  only. No chest or NPC is reachable in the harness (the quest has the box only): the chest crouch the user saw is covered by
  state, not by a reproduction.

## Tests of 2026-11-10 (this machine; hidden window, a copy of the save, the TeleportTool mod for the town spot)

* **Host** (`make test-actions`): 2,753,209 checks, 0 failures: the golden property now over the hunt (weapon out, away,
  either), the town and the menus; following; the Interact / AttackA states; every action alone delivers exactly its button
  and each context owns all 16; all 50 actions through the ini and back; scripted presses; `act_save` (other sections kept,
  saving twice changes nothing). `make test-settings test-settings-panel test-settings-locale` pass.
* **Weapon out / away flag**: `MHGU_PLSNAP` snapshots of the player (0x3800 bytes, 20 updates each) in 12 phases of a Hammer
  hunt (quest 101): sheathed idle / walk / roll, drawn idle / roll / X attack / A attack / walk, sheathed again. Exactly
  three bytes are constant in every sheathed snapshot and constant and different in every drawn one: `+0x4B5` (0 / 5),
  **`+0x114C` (0 / 1)** and `+0x120E`. `act_st:act_no` (`+0x2506/0x250A`) is not usable: idle is 1:0 and a roll 1:x in both.
* **Golden in the game** (`Enable=1 ManageMenus=1`, no bindings, scripted A B X Y L R ZL ZR D-pad Plus Minus L3 R3, quest
  101): 3170 frames (408 with input), the word given to both translators equals the one that comes out in every frame;
  1293 frames built as weapon out, 609 as weapon away, 53 as town.
* **Town** (`Confirm = pad:south`, `Cancel = pad:east`, SDL virtual controller, at the Soaratorium's item box): east (the
  game's A) does nothing; south opens the Item Box and confirms Store Items; east backs out of both (screenshots).
* **Interact split** (`AttackA = pad:rshoulder`, `Interact = pad:lshoulder`, Hammer, quest 101): weapon away, rshoulder gives
  the game nothing and lshoulder gives A; after drawing, rshoulder gives A and the hunter attacks (`0010:000`), lshoulder
  gives nothing; the old A position gives nothing in either state; sheathed again, lshoulder is A again. A real gather /
  carve / field NPC was not reached (no spot): what is verified is that A is delivered only in the right state.
* **The screen** (started with no `[Actions]` at all): Enable and menus turned on, Dodge bound with the virtual controller
  (Pad North) and with the keyboard (Space), Save: the ini has `[Actions]`, `[Actions.Pad]`, `[Actions.Kbm]`, the log says
  `translators hooked`, and in the town north is `Dodge TownCancel`, south no longer the game's B. Started again, the
  bindings are loaded; with the controller alone (no mouse): Controls > Game actions > Dodge > Set > west: `Pad West`.

* **Simple / Advanced screen** (hidden, virtual controller): a fresh ini opens Simple with the scheme of the device the menu
  was opened from; Confirm set to the bottom button gives `Confirm = Pad South`, "Actions not set: 1" and Cancel red "Not
  set: choose a button"; Save wrote `[Actions] Enable=1 ManageMenus=1 Scheme=Controller Layout=Simple`, `MenuConfirm =
  pad:south`, `MenuCancel = None` and warned about Cancel. With that ini in the town at the Item Box: the game's old A
  (east) does nothing, south opens the box and confirms, east (Cancel not set) does not close it. The same ini opened again:
  Layout and Scheme switch to Advanced and Keyboard and back (titles and rows follow). Host: 2,753,433 checks, 0 failures
  (rows, following, custom rows, claiming defaults and explicit inputs, the Interact exemption, scheme / layout parse and
  format, defaults for old profiles); `test-settings`, `test-settings-panel` and `test-settings-locale` (now also every
  action and row label of `actions.c`) pass.

## Differences from the spec (and why)

* The per-frame latch is in the **first `f_5de064` call of the frame** (mb1), not `f_5ddf1c`: the engine polls the pad inside
  `f_5ddf1c` before `f_5de064`, so latching there sees the word that was polled.
* The set the game latches is the one copied when it **read the pad** (`GetNpadState`), published together with the buttons: so the
  action word and the engine word cannot come from different host updates (that was the T0 risk).
* The sPad address is `LD32(LD32(0x1a3cbfc))` (the GOT entry points at the global that holds it), the option object `LD32(0x1a97f78)`.
* Defaults are `sw:` tokens (Tier 0 sources evaluated at sampling time) instead of a generated explicit profile: the same result
  follows `FaceButtons`, `[Keybinds]` and scripted input live, which a generated file would not.
* Contexts: the gameplay word is built for the hunt (`f_4a79cc` ran in the last frames; weapon out or away by
  `player+0x114C`), else the town (`f_48d1f0`), else the hunt's actions with both A actions; mb2 whenever `ManageMenus=1`.
  The virtual bit 0x8000 with the `f_85f93c` getter override is done (L4, above); intent edits and the mapper wrapper
  (L3-L5) are **not**: Dodge is still the same input as the weapon B-actions.
* The research's drawn discriminator (`P+0x2506 == 0x10`) is not what is used: it is the current action's group, 1 in a
  roll with the weapon out. `player+0x114C` (the KB's flag, which the static pass found no reader of) is constant per state.

## Not verified / known limits

* Not run: title menu, item box, smithy, counter, quest board, equipment box, shop with the menu view (only the Plus menu and the
  pouch); multiplayer; the Prowler; the Lance / Switch Axe / Insect Glaive / Long Sword / Gunlance etc. (3 classes tried); a real
  gamepad and real keyboard / mouse (only the SDL virtual controller, the control file and `ptr`/`wheel`); `FaceButtons = Label` mode
  with a real Nintendo / PlayStation pad (the Tier 0 sources follow the same code but it was not run); more than one controller.
* The mouse: the first click in the window still **captures** the mouse and is not a button press (existing behaviour); clicks then
  press `mouse:*` bindings, the wheel only while captured. Menus with a free pointer are not done (no hover anyway).
* The wheel does not move menus while the item bar handler ran in the last 200 ms (wheel ownership as in the spec, not tested live).
* `MHGU_INPUT` / control-file button presses count as the `sw:` sources of the controller half only.
* With `ManageMenus=0` the menus read Tier 0: a controller button given to a hunt action is still that Switch button there.
  Menus bindings that exist with that setting are inert (and noted in the log and on Save); choosing one in the settings
  turns the menus on.
* Both views are live at once: in a hunt the menu view still reads its own actions (a button moved in the hunt keeps its
  menu meaning until the menu action is moved too; `MenuPlus` / `MenuMinus` follow `Pause` / `Map` for that reason).
* The sticks are not actions (moving, the camera; the keyboard's are `[Keybinds]`), nor the item bar's keys.
* The weapon-out flag was checked with the Hammer only; the Prowler is treated as "either" by the views. Its drawn byte stays
  0, so the R hold timer (f_47e774) counts it as weapon out by class: the boomerang's aim (A held, then R) is the mapper's
  R-held-past-18-frames test at 0x13e47d8 and read Dash's R while the mapper wanted WeaponR (#499). Checked with a Prowler
  save: split with WeaponR on ZR, on R, split off; Dash alone does not aim.
* The weapon R-action callers outside the 15 classes' range and the nine sites above (the other 80-odd callers of the
  getter, mostly hint and flag queries) keep the real role bit: a weapon-move test hiding in one of them would still follow
  Dash. The Prowler's mapper callers are in the range; only its boomerang aim was run.
* The shared Interact input: a weapon whose A with the weapon away starts a weapon move (a draw attack) starts it during the
  first updates of the press (A is what is tried first) and is then not rolled over; the gate reads the hunter's action
  fields, so a hunter that changes action for another reason at that moment (stopping from a run) counts as interacting.
  It was run with the Hammer at the Quest Box only; NPC talk, gathering and carving were not reached.
* The Plus + Minus chord that opens the settings menu reads Tier 0's Plus and Minus, not `Pause` / `Map`.
* Hooked functions that the interpreter runs (cheats, `interpwatch`) bypass hooks. A mod that hooks one of the same functions before
  this layer starts stops the layer (log line); mods that hook later chain behind it (Forge keeps a hook already there).
* Performance was not measured: the added cost is three extra hooked entries and ~20 ns of table work per frame, plus the
  15 mapper hooks and the player/town update hooks (one `f_47bcd0` guest call each per frame).
* The game's own button prompts still show the Switch button of an action, not what it is bound to. Keyboard glyphs in
  prompts, M3 (mouse aim audit) and the "stick-equivalent" actions were not started. The screen's capture takes one input:
  chords are ini-only. Its new texts have Spanish translations that no native speaker has read.

## How to try

1. Build as usual (`make`). In the game: F1 (or Plus + Minus) > Controls > Game actions. Turn "Rebind game actions" and
   "Also in the game's menus" on, choose Controller or Keyboard and mouse, Confirm on an action > Set > press the input.
   Back, Save. It applies at once.
2. Or in `mhgurecomp.ini`, for example Confirm on the bottom button and Cancel on the right one (menus and town), a
   separate Interact, and mouse menus:
   ```ini
   [Actions]
   Enable=1
   ManageMenus=1
   [Actions.Pad]
   Confirm  = pad:south
   Cancel   = pad:east
   Interact = pad:south
   [Actions.Kbm]
   MenuConfirm = mouse:left | key:return
   MenuCancel  = mouse:right
   MenuUp      = mouse:wheelup | key:up
   MenuDown    = mouse:wheeldown | key:down
   ```
   (click once in the window so that the mouse is captured; Esc releases it.) The log shows `[actions] on ...`, the
   warnings, and `[actions] translators hooked`.
3. `Log=1` then a script: `MHGU_CONTROL=<file>` with `act Dodge 8`, `actstat`, `wheel -3`; per frame the log has
   `f<n> <ctx> w<weapon> mb1 in <engine word> out <word given to the game> cur <mb1 translation> | mb2 ... | act <set> v<context>`
   (v0 weapon out, v3 weapon away, v2 town, v4 no hunter).
4. Host tests: `make test-actions test-settings test-settings-panel test-settings-locale`.

## Keyboard and mouse in the menus and the town by default; the town's shortcuts (2026-11-11)

* **On by default.** `[Actions] Enable` and `ManageMenus` default to 1 (no section at all too). With no bindings the game
  plays as without the layer (the golden test), except for the defaults below; `Enable=0` still hooks nothing. A player
  whose ini already says `Enable=0` / `ManageMenus=0` (anyone who saved the Game actions screen before) keeps that;
  choosing a binding in the Game actions screen while Enable is off turns it on (with a note); choosing a Menus binding
  (a row of the Simple layout's Menus tab, or an action of the Menus view) turns ManageMenus on too. A profile with Menus
  bindings while the menus are off is noted in the log at startup and warned about when the settings are saved.
* **Device defaults** (`act_default_binding`): keyboard and mouse have `MenuConfirm` / `TownInteract = mouse:left`
  (confirm, advance a dialog, talk), `MenuCancel` / `TownCancel = mouse:right` (back) and `MenuX` / `TownX = key:Space`
  (a menu's X action, the World Map), as the menu pointer works. Tier 0 alone gives right click (A), Space (B) and left
  click (X) there; the hunt keeps those. They are read only where the action has no binding of its own (the sampler's
  `binding_of`, and so the claims: Tier 0's sources for those buttons are not read there). Simple counts them as
  Default (`Default (Mouse left)`; the AttackX row `Default (in town: Space)`), Advanced reads `Default (Mouse left)`,
  the drawing lights them, and giving one of those inputs to another row of the same context takes it from the default
  (`act_row_claim`). The controller has none.
* **Pointer mode is unchanged**: a released mouse's clicks go to the pointer (`menu_ptr_click`), never to the bindings,
  so a learned menu's click is one Confirm and a right click one Back (pause menu: Item Pouch opened, one right click
  back to the menu). Captured clicks (dialogs, menus not learned) go through the bindings.
* **Cutscene skip** (`hle/evskip.c`, the Switch's A) follows MenuConfirm's press while the menus are the actions'
  (`act_update`), so left click skips, not right click.
* **The town's shortcuts read the menu word.** The town avatar's controls (`f_992728`, run every frame from `0x86ee1c`)
  read X (World Map) and Y (Hunter Search) and the Plus / Minus option from the *menu* button object's pressed bits
  (`sPad+0x6bfc`), talking and moving from the gameplay word. So the town's actions alone (gameplay word) moved Space's X
  only where nothing looked for it, and the menu word still had Tier 0's B. `tr_mb2` now keeps the menu word the town's
  actions would give (`f_5de4f8` is pure: the engine word plus the left stick's directions as D-pad bits), and a hook on
  `f_992728` puts its town-owned bits into the menu object's cur / prev / pressed / released for that call only, then
  restores them; the menus never see them. (The gameplay object's words are in another layout: X is 0x20 there.)
* **In the game** (hidden, fresh ini with no `[Actions]`, the Soaratorium): log `[actions] on`, `translators hooked`;
  Space opens the World Map (before the hook: mb1 `in 4000 out 1000` but nothing opened); left click in town no longer
  opens it; walked to the Wyventurer, "A Wyventurer" shown, left click starts the dialog. `make test-actions`: 3,785,786
  checks, 0 failures (`test_kbm_town`; the golden test skips the town's A / X / L pressed by key, whose keys differ now).
* **Menus too** (same day, fresh ini): `[actions] on (menus on)`; at the Wyventurer left click talks and every further
  left click advances the dialog to its end; Space opens the World Map and right click closes it. `make test-actions`:
  2,982,980 checks, 0 failures (the golden test now skips the menu word too for A / X / L pressed by key).

## Keyboard and mouse button prompts (2026-11-11, `runtime/hle/prompts.c`)

While the keyboard and mouse are what was last pressed (`host_input_last_device`) and `[Controls] KeyboardPrompts` is
On (the default; the settings' Controls tab, live), the game's button glyphs show the input that gives that button:
the mouse's left / right / middle button or wheel as a picture, a key as a cap with its name. The controller gets the
game's own glyphs back at its next button press.

* **The glyphs.** The button font, `resident.arc` `GUI\02_common\font\button_festa` (a GFD: 70 cells of 24 x 24; its
  glyph table starts right after the texture name, 20 bytes an entry, code / packed cell as in font_festa), draws from
  `button_festa_00_ID` (256 x 256 BC3, block-linear, block height 8 GOBs). `fontIcon` (GII) names its codes: PAD_Y X
  B A L at y 0 (x 0..96), PAD_R 0,24, KEY (the D-pad) 24,24, KEY_U 72,24, KEY_R 96,24, PAD_ZL 120,24, PAD_ZR 144,24,
  ANALOG_LB / RB (L3 / R3) 168,24 / 192,24, KEY_D 0,48, KEY_L 24,48, KEY_UD 48,48, KEY_RL 72,48, PAD_START /
  SELECT (Plus / Minus) 0,72 / 24,72; the sticks, arrows, weapons, elements and Palico icons are left alone.
* **More sheets** (the 3DS had no ZL / ZR: the HUD's buttons are pictures of their own, found from the quest arc's
  GUI files' texture names): `HD_custom_pnl2_BM_NOMIP` (512 x 512 BC3: the hunt HUD's L Y X B A R ZL ZR, D-pad up /
  down / right, R3 at y ~247 on a 32 pitch, L3 at 360,184; the Hunter Arts' "ZL + X", the map's R3), `HD_hud00_BM_NOMIP`
  (the item bar's L Y X B A R at y ~411) and `HD_window_BM_MQ_NOMIP` (the quest details' L / R pages at y 85, ZL / ZR at
  y 193; it has words, so one file per language). Boxes measured from each picture's ink (`panel_cells`...), the
  24 x 24 drawing fitted into each. The button font's file is also in each quest arc (the hunt's, the Hunting Horn's
  notes): textures of their own, the same data.
* **Swapping them.** The game copies a texture's data as it is into its GPU memory, and the renderer uploads a texture
  again when its memory changes (page tracking / hashes). The renderer reports every upload (`prompts_texture_seen`,
  textures.c: a backend is reused for a quest's textures, so not only first uploads); one whose data is a sheet's file
  (any language's, `nativeNX/<lang>/GUI/...`) is a copy of it, up to 8 a sheet. Each frame (`prompts_frame`, device.c
  at present) the inputs wanted are worked out; on a change each sheet's cells are drawn on its texels (decoded once)
  and only the 4 x 4 blocks they touch encoded back to BC3 (alpha extremes in 8 steps, the two furthest-apart colours
  in 4), the rest of the data the file's to the bit, and written over each copy - one that holds neither the file's
  data nor what was last written is dropped (its memory is something else's now), never written. The controller gets
  the file's data back.
* **Which input.** The context on screen: a hunt (gameplay, and no menu: the pause menu's handler running, no known
  menu in the pointer's focus, no menu cursor run in the last 150 ms - the focus alone once missed the pause menu with
  the Hunting Horn out, so Signal showed the hunt's left click, not the menu's Space), a town (no known menu open),
  else the menus. The Hunting Horn's Melody Effect panel (R in a hunt's pause menu) is the hunt's though a menu is up:
  its notes are played in the hunt. Its toggle `0x8786d0` (opening and closing it, from the pause menu at 0x86f3f0 /
  0x86f630) is hooked for the pause menu's object, whose byte `+0xdc` is 1 while the panel shows (0 with the menu;
  `+0x48` is 3 / 0 too: found by saving the object in both states). Forgotten out of the hunt. Hidden run (`weapon 12`,
  quest 101): the panel's notes are left click, right click, left + right click; the menu again: Signal Space. The button's first action in that context (`act_order`, by its default Switch button), its
  keyboard and mouse binding: its own or the one it follows (`act_effective`), else the device's default
  (`act_default_binding`), else the keybinds' first key for that button (Tier 0; also with the layer or its menus off).
* **The pictures.** `extras/prompts/mouse_icons.png` (a 4 x 2 grid; used: left, right, middle, wheel up, wheel down)
  and `keycap.png`, made into 24 x 24 cells by `tools/prompt_icons.py` (cut to their ink, area-averaged; the mouse to
  22 px) as `runtime/hle/prompt_icons.h`. A key's name is drawn on the cap in the game's festa font (its first glyph
  page, from `resident.arc`: the game's RGBA8 with 24 px letters, or an HD font mod's BC3 with 48 px letters, as the
  Korean patch's, area-averaged to 24 px), near black, scaled into the cap's face: one letter or digit, F1..F12, N0..N9 for
  the keypad, arrows as arrows, SPC ENT TAB BS ESC SHF CTL ALT CAP DEL INS HOM END PGU PGD, else the SDL name's first 3
  letters; M4 / M5 for the side buttons. Two D-pad directions on one glyph (KEY_UD, KEY_RL) take both keys' symbols,
  stacked when that draws them bigger (the left / right arrows).
* **Tested** (hidden runs, a copy of the save, the Soaratorium): the town's HUD shows TAB Multiplayer Menu, SPC World Map,
  R Hunter Search, T Chat (ZR), BS Help; a virtual controller's press brings back ZL / X / Y / ZR / Minus, a key press
  the keys again. The atlas (`MHGU_PROMPTS_DUMP=<file>`: the RGBA drawn and its BC3 round trip) has A as the left
  click and B as the right click in the menus. In a hunt (quest 101): the item bar Q / R, the Hunter Art TAB + left
  click, R3 ALT; the pause menu's Signal SPC, Zoom In Map R; the context hunt / menus / hunt as the menu opens and closes.
  Not checked by eye: the quest details' L / R (HD_window), the Hunting Horn's notes, other languages (the files are
  compared, so a mod's own pictures are left alone).
* **The chat key's prompt** (2026-11-21, issue #399; `runtime/hle/chat.c`). In an online Hub or Pub the bottom right
  guide gets "<chat key> Chat", and the game's ZR "Chat" there (Shoutouts, the chat log, its Keyboard) becomes "Chat
  Log": buttonName 142 and 95, the game's own words in each language. The town sets that prompt as guide slot 2's own
  {icon 0x81, label 0x8e} (+0x248, 8 bytes a slot, through `0x844d08`, hooked to give label 95); the chat key's is an
  extra (+0x228) put in as the guide is drawn (`0x8439ec`, hooked: the town sets the guide's state again as it goes,
  and an extra added between two drawings never showed), with a buttonName icon index past the table's end (the game
  gives "") and the label `<ICON CHATKEY>` + buttonName 142. Icon names go through one object's lookup
  (`*0x232668c`, vtable +0x48: (this, name, fontIcon table) -> button font code; the text tag parser at `0xc425d4`
  calls it for ICON); its hook gives CHATKEY the button font's glyph `o` (72, 216), which fontIcon names none of, so no
  text of the game draws it (its picture is a Palico icon). `prompts.c` draws the chat key's cap there while the prompt
  shows, with the controller too, named on the player's keyboard layout ("/" is "-" on a Spanish keyboard). Tested in
  the Pub with the session check forced: T / ZR Chat Log, BS Help, "/" Chat with the keyboard and with a virtual
  controller; gone while a line is typed and in the Shoutouts menu, back after; the village has Chat Log alone. Not
  tested: a real online session, another game language (`MHGU_LANGUAGE` crashes on the way from the title screen,
  with or without this), another keyboard layout.

## Mouse camera (2026-11-11)

`runtime/hle/mousecam.c` turns the hunt camera's own angles (the quest camera's stick handler `f_2255cc`, and the aiming
hunter by `f_4a1738`), not the right stick; only where neither runs (villages and the Hub) the mouse is still the right
stick (`host_input.c`, a smoothed velocity). Audited in hidden runs (`MHGU_MOUSECAM_LOG=1` logs every turn with the
camera's yaw / pitch before and after, control command `camstat` prints where the camera looks and whether the mouse has it):

* **Hunt camera:** `mousemove 1000 0 200` (about 200 counts) turned the yaw by 3021 units (expected 2913 = 200 x 0.08 deg x
  65536 / 360 within the test's timing); the same going back; up / down turn the pitch by about 125 units per update per
  500 counts a second. Right turns the yaw down, up raises the pitch, as the stick does.
* **Aiming:** the HBG aims with the mouse (`aim turn` lines: the hunter's yaw and the eye pitch move). With the Bow's R the
  camera's own stick handler keeps running, so the camera path turns it (the hunter follows the camera): works, but it
  is not the aim-turn path.
* **Ballista:** the aim-turn path too (mode 2): yaw as the hunt camera (2250 counts = 180 degrees), pitch in whole aim
  units at the ballista's own scale (`ballista_pitch`, 0.45 degree a unit up, 0.35 down; see STATUS.md "Ballista aim").
* **Village / Hub and menus: a captured mouse is the right stick (as before this work).** Outside a hunt's camera the
  captured mouse's movement feeds the right stick (a smoothed velocity, `[Mouse] MouseSensitivity`). It is a speed, not an
  angle per count, with the stick's dead zone. Whether a village camera turns with it was not shown (screenshots at the
  noise level, the controller's own right stick did no better; the village camera class was not located), so no village
  camera feature is promised: a "hold a button to look" setting (`VillageLook`) existed for a day and was removed.
  The menus see that stick, as they see a controller's: the menu translator folds the right stick onto the D-pad.
* **Capture.** As before: a click in the window captures the mouse (that click is not a button), Esc or losing focus lets it
  go, and an uncaptured mouse does nothing in the game (no stick, no wheel, the cursor hidden in full screen). A version
  with a free pointer outside a hunt's camera (the cursor shown after every movement, the movement as the right stick, a
  click as the game's button) was merged with the action layer and taken out again right after (2026-11-11): the menus
  can't be pointed at, so a visible pointer only got in the way. No global "menu open" signal exists (a heap-snapshot
  search found one candidate field, the hot button HUD panel's state, that does not flip in NPC dialogs and sits at a
  run-dependent address); what is used instead, for `MouseCapture = Hunt` only:
  * **A hunt's pause menu ends the automatic capture.** In a hunt the Plus menu does not pause and the camera handler keeps
    running (the mouse still turned the camera with the menu open), so the camera handler is no signal there. The hunt's
    pause menu handler `f_86eeec` runs every update of a hunt except while the pause menu (and the pouch it opens) is open
    (quest 101, `fntrace`: 3 of 3 idle, 0 of 3 in the Plus menu, 0 of 3 in the pouch, 3 of 3 closed, 3 of 3 in the map,
    which is not modal). It is hooked (`hle/input_view.c`, always, only when nothing else hooks it); not seen for 300 ms
    after it ran in this hunt = the menu is open (`input_view_hunt_menu_open`, reset when no hunt runs). With
    `MouseCapture = Hunt` the mouse is then let go (unless a click captured it), and captured again when the menu closes.
    With `Click` it stays captured, as before. `camstat` also prints the mouse state (hunt camera, hunt menu, captured,
    grab, released). Other hunt modals (an NPC dialog at a camp, the quest result) were not checked: they keep the mouse
    captured if that handler keeps running there.
  * Control commands for tests: `mousebtn <1-5> <0|1>` (an SDL button event), `camstat`.
New `[Mouse]` settings (settings menu: Controls tab, Spanish strings; live, no restart):

| key | default | what |
|---|---|---|
| `MouseSensitivityY` | 1.0 | times the vertical angle per count, on top of `MouseSensitivity` (0.1 - 10) |
| `MouseInvertY` | Off | up / down turned round, on top of the game's own invert options |
| `MouseSmoothing` | 0.0 | 0 .. 0.9: each update takes (1 - s) of the counts waiting, the rest trails (hunt camera only; the same total turn: measured 101 + 164 + 196 ... decaying 5, 3, 1 against 240 a step unsmoothed) |
| `MouseCapture` | Click | Click: a click in the window captures the mouse. Hunt: also captured by itself while the hunt camera is the mouse's (its handler ran in the last 200 ms), free again in menus, cutscenes and villages; Esc or losing focus stops it until a click or the hunt is over |
| `MenuMouse` | On | Off: the menu pointer (hle/menuptr.c) never takes the mouse (no pointer by itself, no hover / click selection, the mouse stays captured in menus) and the keyboard and mouse defaults of `act_default_binding` (left click confirm / talk, right click back, Space X) are dropped: the `[Keybinds]` everywhere, as before 0.17 |
| `MouseInput` | On | Off: the game takes nothing from the mouse (host_input.c drops its motion, wheel and button presses; a release still lets go of a held button): no camera, no clicks, no menu pointer. Forge's menu and mods still see it. For a touch screen whose taps come as a real mouse (a Steam Deck under gamescope) |
| `HybridInput` | Off | On: a controller and the mouse used at once (issue #609). The menu pointer shows in every menu that takes the mouse and a controller's press or stick doesn't put it away (host_input.c `menu_ptr_live`); a mouse click doesn't switch the prompts to the keyboard's while a controller is connected (a key still does) |

Measured with `MouseSensitivityY=2 MouseInvertY=On MouseSmoothing=0.6`: the pitch per update went from +125 to -240 (twice,
reversed), the yaw ramped up and trailed off. The mouse buttons bound to actions (`[Actions.Kbm]`) work while captured
(the capture is the same, `mouse_held`), also with the automatic capture.

### Cursor menus (2026-11-11): tried twice, removed

A pointer that selects the menu row under it needs the rows' positions, which the host does not have: the engine's pointer
block is not read by the list controllers (P1 above), the NSO imports no touch API, the Plus menu's `+0xe4` row byte is a
copy (writing it did not move the highlight), and there is no HUD quad registry. Two substitutes were built and rejected by
the user, both removed (`91ac87d`, `ea2efba`, reverted): the pointer's *movement* as Up / Down presses (a pointer resting at
the bottom of the screen selected nothing) and a scan of the finished frame for the gold highlight bar walked to the
pointer (slow scrolling, a bug in the Save menu). In menus a captured mouse is therefore the right stick, the wheel and
its buttons, as above.

### List menus with the mouse (2026-11-11)

What made it possible: most list menus move a shared cursor object (`docs/research/title-menu.md`: update `0x74ee98(cursor,
pad bits)`, +0xd the row on the page, +0xe rows a page, +0x10 / +0x12 page / pages, +0x14 items). The recompiled code
calls it from 408 places; a menu is told apart by its call's return address (a hunt's pause menu `0x86f8ec`: 13 items,
7 a page; Up 0x10, Down 0x40; greyed-out rows are not skipped; Gestures `0x874af0`). The cursor's +0xd is the real row
(the pause menu's +0xe4 is a copy, which is why writing that did nothing): `runtime/hle/menuptr.c` sets it to the row
beside the one under the pointer and gives that update one Up or Down bit, so the game makes one ordinary step onto it
(highlight, sound and help line follow) - a jump in one update, top to bottom included. The menu in focus is the cursor
that last moved or last appeared.

Where the rows are is learned (`runtime/menulearn.c`): the renderer hands it every HUD piece of a frame (`cbuf_info`: a
2D piece's matrix, m[12] / m[13] its top left at 1280x720, m[14] its layer, m[0] / m[5] half its size). When the menu in
focus keeps a row for 12 frames and then keeps another, the two frames are compared: the highlight bar is what moved by
a whole number of row steps along one axis with its size and layer kept (in the pause menu exactly one piece moves:
layer 97, 282 x 34 at 970,101, +36 a row; the 3D name tags also move, but change place, size and layer at once). Two
changes that agree make the menu's geometry, kept in `menus_learned.txt` beside the settings file and used at once; the
learner found the pause menu's measured geometry exactly, and Gestures (928,101 324 x 34, +36) without any measuring.
Learning is always on: moving a menu's cursor twice with keys or a controller is enough. Built-in geometries (the pause
menu, with its page arrows) are not overridden; `MHGU_MENUPTR_NO_BUILTIN=1` leaves them out (to test the learner).

A first playthrough showed three things a fixed place per call can't do: a popup that opens beside the row it came from
(`0x86fc98`, from the pause menu's Hunter's Notes and others: learned at six heights), calls shared by several screens
(`0x873e50`: three different lists), and screens in sections, which run a section cursor (one row a page, the page is the
section: `0x873e60`, `0x876c14` / `0x876c38`, `0x877038` / `0x877078`, `0x749754`) beside their list every frame. So a
geometry also keeps its bar's signature (the biggest piece's layer and size, and where the bar's box starts from it):
every frame the renderer looks for that piece and places the rows from it (`menulearn.c` `follow`), a call keeps up to
four geometries (the one whose bar is on screen is used), and the menu the pointer works on is the open cursor with
known rows that last moved or appeared, while learning watches only cursors of more than one row (a section cursor
never takes the focus). menus_learned.txt lines: `lr x y w h dx dy` (a fixed place, older) or with `z kw kh ox oy` after.

Two more kinds of list came up in the playthrough. Item Sets and Equipment Sets (and the Multiplayer menu) don't use the
list cursor: a heap diff around Down, Down, Up (`memsave` of 0x0c000000, 16 MB: one byte went 0, 1, 2, 1) and an
`fntrace` filtered on its object found a grid cursor (vtable 0x196cb9c; +0x14 column, +0x15 row, +0x16 / +0x17 columns /
rows a page, +0x18 / +0x1a page / pages, +0x1c items), updated through its vtable by `0x7530b8`, which runs `0x7530d4` or,
when +0x1e is not 1, `0x7536e8`; both move the row by Up / Down. Both are hooked like the list cursor (grids of more than
one column are seen but not done). The Multiplayer menu's rows sit under two group headers, so they are not one step
apart: a geometry also keeps, for its first 16 rows, a row's own place from the first row's bar, written when the bar is
seen on that row away from where the geometry put it (`lr off row x y z kw kh` lines; others are counted in steps from the
nearest known row), and a bar seen again with another step (a jump across a gap) is the same list, only placed anew.

Grids (the item box: call `0x9169dc`, 10 x 10 a page, 23 pages, 2300 items; the equipment box): a geometry has a column
step (cdx, cdy) beside the row step, each learned from its own moves (Up / Down in one column, Left / Right in one row)
and written as `lr x y w h dx dy z kw kh ox oy cdx cdy`. A cell is row * columns + column; the jump writes the target's
column and puts the row one off (or, in the target's row, the column one off) and gives one step bit. The item box's
cursor frame is drawn at matrix scale 1 (its size is in its vertices), so the learner, which skips pieces under 100
square units, never saw it: a scale-1 piece is taken when it is the only piece that moved by whole cells, its corner is
the cell's (the frame sits 4 pixels outside it), the cells are one step each way, and it is not followed every frame
(many icons and letters on its layer have the same signature). The wheel turns the page of any menu of more than one:
a grid gets the bits its own paging masks return (`0x85f8c4` previous, `0x85f914` next: L / R in the item box), a list
Left / Right (as the pause menu's arrows).

The front end can't be learned: on the title's Main Menu (`0x87d824`) and its Options (`0x880798`) no HUD piece moves
(the bars stay where they are and the selected one is recoloured), and Character Select's frame (`0x5e29a0`) is drawn
at scale 1, so its size is not known. All three are built in, measured at 1280x720 (Main Menu bars 170..1110 from y 153,
64 tall, every 84; Options the same from y 195; save cards 55..620 from y 146, 98 tall, every 116), which also keeps the
learner off them. A learned scale-1 list (no column step) has rows from its frame's corner to the screen's middle (or
its edge, starting right of the middle). The host forgets the cell the pointer was over when another menu comes into
focus (else the first hover over the same place on the new screen did nothing).

New Game (2026-11-11): Create New Character / Reuse Data (`0x87f8a0`, bars as the Main Menu's) and Gender (`0x8874cc`,
two cards side by side, the chosen one drawn bigger: nothing moves) are built in. The creation menu (`0x883804`, a grid
of 3 x 4: Name ... Clothing, Done its last row) and its sub-screens' grids (4 columns: `0x773e58` Face / Voice / Hairstyle,
`0x773c44` Features / Eye Color / Clothing, the same layout) are learned: their frames are small-scale pieces (2 x 2;
three 1 x 1 pieces moving together), which the learner now takes when every small piece that moved moved alike. These
grids run their cursor only when a button is pressed, which broke three things, each fixed: (1) learning dropped them
between presses - it now watches a cursor for 3 s after it ran and keeps the last frame of a menu while none is in focus
(30 s), so its next move is compared with it (a fresh screen's first move is still not seen: three presses each way);
(2) a hover's jump waited for the next press - when a jump or page waits for a cursor that has not run lately the host
presses Down for 3 frames, and the hook replaces the pad's steps with its own; (3) nothing knew the screen was open
before its first press - the renderer looks for the frame of every known small-frame menu exactly (to a pixel) on one of
its cells (`scan_small`), which opens it there, with the cell, and so a geometry keeps its cursor's column count (a 15th
field). The two grid calls look alike, so both are found on either's screen; the update that runs takes a jump meant for
its look-alike. Name is the port's typed text entry.
Skin Tone is a slider, no cursor: found by a heap diff around Left, Left, Right (a u32 at its object +0x84 went 184,
183, 182, 183) and an `fntrace` on its object: its update `0x8babe4(slider, ..., pad bits)` runs every frame (from
`0x8ba920`); Left / Right step the tone (1..184; 10 at a time with L / R held), which it reads from its GUI object's
parameter 0x10 (+0x24 the GUI; `0x745a78` gets it, `0x745a40` sets it, the value a float in s0). The marker is at x 143
+ 2 x tone. The hook sets that parameter one tone off the one asked for and gives the update one step, so the game moves
the marker and colours the hunter. A press on the gradient sets the tone, dragging follows it, the wheel steps it; on
this screen A keeps the tone (it stays open) and B leaves, dropping a tone not kept, so a double click on the gradient
also confirms it and a click elsewhere on its panel confirms the current one; a right click is B as everywhere. The
slider counts as an open pointer screen while its update runs. Checked: a click at tone 50 (marker and hunter moved), a
double click kept it, tone 120 then the swatch kept that, a right click left with tone 120 kept.
A first try by hand found Eye Color dead past its first cells after Skin Tone (until backing out and in): one call
runs three screens of 15, 10 and 7 items and its look-alike one of 2, and a quiet cursor kept the last run's count, so
a bigger screen's other cells were not offered. A quiet cursor's count now counts as unknown (any cell is offered; the
update gives up one beyond the page's last), and a waiting jump's nudge is kept from the game also when the jump is
given up (it had moved the selection down a row). Checked: Clothing, Skin Tone, ZR to Eye Color, its 7th cell by hover
with no key pressed, an empty cell past its 10th left alone. Nudges are at most every 60 ms (were 150).

Prompts (2026-11-11): "Create a character with these settings?" (and, it seems, the game's Yes / No prompts) use a third,
tiny choice class: `0x74fbb0(choice, pad bits, back mask, on mask)`, the choice a byte (0 the first), A picks it (returns
1 / 2), B moves to the second and then cancels, the masks (Left / Right from the prompt's call `0x84bd18`) move it. It
is hooked as a two-cell cursor whose step bits are its caller's masks; learned like the rest (its brackets, 1 x 1 pieces,
move 140 across: a small frame in a list laid out across has a cell a step wide centred on it). Found with a heap diff
around Right, Left, Right (a byte 0, 1, 0, 1) and an `fntrace` on its object. Before it was hooked the prompt showed what
an unknown screen in front of a known one does: the pointer stayed on the menu behind, a left click hit nothing and the
right one (Cancel) was the only button - while Confirm is the right button on the default keyboard and mouse. So an
unknown running cursor of several cells that appeared well (100 ms) after the known one now gives the mouse back to what
it was (captured, its buttons the game's). Then the Style screen (`0x8838e0`, 3 x 2, learned) after it.
Fixes on the way: (1) a jump or page not done in 400 ms is given up (a jump for the creation menu waited under a message
box, and the nudge held Down there for good, which kept the message's Confirm out); (2) a nudge's Down is taken out of
every update for a moment, so it never moves anything itself; (3) a grid's jump moves the row first and then the column,
each one ordinary step (the Style grid took back a column written with the row); (4) look-alikes - the Style grid has the
creation menu's frame, place and column step - are told apart by which cursor ran last (the frame scan skips the others),
a jump for one that isn't running is moved to the look-alike that runs, its cell found again from the pointer's place by
that one's geometry; (5) a menu known only from the frame scan comes last for the pointer, and a sighting is never its
appearing anew (a stray piece where the Face grid's corner would be, on the Style screen, had taken the pointer); (6) the
frame scan correcting a quiet cursor's cell is not a move (the creation menu behind the prompt had taken the pointer that
way). Checked: the whole New Game flow by mouse in a hidden run, from Create New Character to the Style screen.

What ships: `runtime/hle/menuptr_table.h`, made by `tools/menus_table.py` from menus_learned.txt files of playthroughs
(`python tools/menus_table.py <menus_learned.txt>...`; it reads the table's own lines first, so a new playthrough adds to
it). It merges them as the game does, leaves out a call's fixed-place lines once it has a geometry with a signature, and
writes one line per geometry and per row place. The game parses it at start-up before the player's own
menus_learned.txt, which can still add menus and correct places; learning stays on for menus the table lacks.
`MHGU_MENUPTR_NO_SHIPPED=1` leaves it out (with `MHGU_MENUPTR_NO_BUILTIN=1`, both are). First table (2026-11-11): 44
menus from one playthrough with the test save (title, village and hunt menus, item and equipment sets, the
Multiplayer menu, the item box).

`host_input.c` lets the mouse go while a known menu is open (and, in a hunt, while a screen it opened is: the pause
handler `f_86eeec` is still stopped), puts the pointer on the selected row when the mouse was captured, and makes a left
click pick a row (Confirm once it is selected; the pause menu's arrows turn its page), a right click Cancel, the wheel
move the selection. On a picture not 16:9 the renderer places the HUD itself (narrowed toward a side wider than 16:9,
flattened toward the top or bottom at 16:10, a window at a time; its matrices are final only once the window's group
is complete), so the pointer is mapped by what it did: `menulearn.c` keeps each piece's final matrix (the copy
`cbuf_info` hands the GPU, read at the frame's end) beside its layout, and for the menu in focus takes a piece inside its
cells' area: its layout and final places give the offset, the renderer's scale the rest (`menuptr_screen_map`); until
there is one, the menu counts as centred. Checked with `mouseat` (the pointer at a window point, so the mapping isn't
what checks itself) on the pause menu's rows as screenshots showed them: at 16:10 (the first try at y 301, "Pause",
had picked "Hunter's Notes": the flattening was not mapped), at 21:9 with the HUD centred (x had spread the 16:9 HUD
over the whole picture: the left of the rows missed) and with Edges. The front end at 21:9 and 16:10 is not checked.
Tested in hidden runs with `menuat`: hover, the pause menu's arrows, Quest Info opened and
closed by right clicks, the pause menu learned from scratch, Gestures learned and a gesture performed by a click. Not
done: menus whose highlight doesn't move (lists that scroll under a fixed bar), grids and other cursor types (the item
pouch, item box, smithy), page arrows other than the pause menu's, a list laid out across (the step would be Left /
Right: untested). `MHGU_MENUPTR_PROBE=1` logs every cursor of the class with its call ("(known)" once its rows are).

**Menus the learner can't see (2026-11-11, the Soaratorium).** Found with `fnnew 700000 a00000 1` in a visible run while
the user went through each menu (the first-call log, matched with the list cursor's call sites), measured with `pieces`
before and after a Down and with screenshots:
* *Banner lists* - the Bistro's Order a Meal (`0x931d1c`), the Quest Counter's ranks (`0x9839b8`), star levels
  (`0x984314`) and quests: the chosen banner is drawn 32 further left (and recoloured), no piece of its own moves, so
  nothing is learned. Built in (`builtin[]`, `tools/menus_table.py` BUILTIN) at their measured places.
* *The list widget* `0x74c130` runs the list cursor itself (from `0x74c4ec` for its list at widget+4, `0x74c514` for a
  second one at widget+0x28: the quest details' L / R pages); `list_widget` keeps its caller, and the cursor's call is
  that caller (`0x981f1c`: the quest list), the second one with the top bit set. One id for both made the pointer flip
  between them every frame (hover worked now and then, the wheel paged the wrong one). The quest list's page arrows are
  in `menuptr_hit`'s table beside the pause menu's.
* *A linked pair* - the World Map's 2 x 4 destinations are two list cursors, rows (`0x993d04`, Up / Down) and columns
  (`0x993d2c`, Left / Right). `linked[]`: the row cursor is the menu (cells rows x 4, its column the other's,
  `g_link_col`), the column cursor only reports and takes a jump's column, with no entry of its own (never a focus or
  the unknown-screen safety net). Built in: first cell 322,213, 159 across, 148 down. Hidden run: hover onto Yukumo
  (both cursors) and back to Soaratorium, a click on Kokoto opened its destinations, a right click came back.
* *Geometries per item count* - the destinations list after a World Map choice (`0x992e7c`) spaces its rows by their
  number (76 for four, at the Soaratorium; 94 for three, at Kokoto). `MenuGeom.count` (16th field of a line): a change
  learned with another row step *and* another number of cells than a stored geometry of the same bar becomes a
  geometry of its own with that count (`geom_put`; a list with rows not one step apart keeps one, its count being the
  same); otherwise the count is dropped (0: any). `menuptr_geometry` takes the one with the cursor's cells, else the
  last with count 0. Hidden run: three choices learned at Kokoto, Cancel and Go to Your House hovered; four at the
  Soaratorium, Cancel hovered. Also: a frame of no known size whose corner is between x 200 and the middle is taken to
  be centred (its row ends as far past the middle as it starts before it), not to end at the middle - the destinations'
  bar is 384 to 896, so the right half missed.
* *Banner lists, learned* (`find_slide`, menulearn.c): when `find_bar` finds no bar on a row change, every piece that
  moved slid sideways in its own row by one distance, the new row's one way and the old row's back: the step is their
  rows' distance, the box the new row's top left (a frame of no known size). The Smithy learned so (`0x8f1c7c`: 865,52,
  48 down; its rows: a banner and two text pieces, the chosen one 32 left), and the other NPC menus like it.
* *A button below a list* (`follow`, menulearn.c): the Palico training setups' last row is a button (Begin Training,
  Select details) whose highlight is recoloured in place, so the learned rows put it one step below the list (on the
  Cost row). Settled on the last row with none of the menu's bar on screen, the one button piece (layer 97, 210 x 34)
  gives that row's place (`menuptr_row_seen`, kept like an uneven list's row). `0x96af8c`: row 2 at +146 (user's run);
  `0x967514` (Intense Training) is also built in, row 2 at +145.

### The settings panel's drawing tabs and mouse clicks (2026-11-11)

The tabs over the controller / keyboard drawing (Hunt | Town and Hub | Menus | Keys) and the drawing's inputs lit up under the
pointer but a click did nothing: the list's selected row called `ImGui::FocusWindow` on every frame (`own_focus`), which ends
the press of an item in another window, and the panel also focused the list at the press itself. `own_focus` now does nothing
while an item of another window is pressed and the focus goes back to the list when the button is let go. A host panel test
(`tests/test_settings_panel.cpp`) clicks a tab of the Game actions screen. The other tab strip (Display | Graphics ... ) and
the rows were not affected.
