# Mods: the Gore Patch and the Extended Cut

The port recompiles the original US `pun.exe` into C at build time. At run time
it still reads `<game>/pun.exe`, but only for its **data** sections: the code in
that file never runs. So a mod that patches `pun.exe`'s code has no effect, and
a mod that replaces data files (`dvd_pc/data/*.vpp`) works if the file is just
replaced. The port never writes into the player's game folder; mods go in a
folder of their own.

## Mod folders

`mods/` sits beside `punisher.toml` (macOS `~/Library/Application Support/Punisher/mods`,
Linux `~/.config/punisher/mods`, Vita `ux0:data/punisher/mods`; `PUN_MODS=<dir>`
uses another). Each folder in it is one mod, laid out like the game's folder:

```
mods/extended-cut/dvd_pc/data/tables.vpp
mods/extended-cut/dvd_pc/data/mini.vpp
mods/extended-cut/dvd_pc/data/shipping/zoo/zoo1.vpp
```

When the game opens `dvd_pc/data/tables.vpp` the port opens the mod's file
instead, whatever the case of the names. Folders apply in alphabetical order (a
later one wins); a name starting with `-` or `.` is off. Only files under
`dvd_pc/` that the game already has are replaced (profiles are never
redirected; a file a mod adds that the game does not list is not seen).
Option `Mods` (General page, restart-only, default on) switches all of them.
The log lists what was found (`mods: ...`).

## Gore: Original / Gore patch

The PC Gore Patch 3.7 (US) is, byte for byte, the game's own `pun.exe` plus one
changed file, `dvd_pc/data/tables.vpp` (only `env_kills.tbl`, the environment
kills, changes; same size). Its `pun.exe` and `The Punisher No Black & White.exe`
are the files the game already ships (same SHA-1): nothing to reimplement.

Option `Gore` (General page, restart-only): **Gore patch** makes the port build
that table itself from the player's own `tables.vpp` at start (a ~6 MB copy kept
in `mods/.cache/gore/`, redone when `tables.vpp` changes; nothing from the
patch is shipped). Changes, checked token for token against the patch's table:

| Group (env_kills.tbl) | Change |
|---|---|
| DClub Railing, Zoo Railing, Zoo Railing 2, Harbor Railing 1-3 | `"no_blood"` removed from DamageFlags; `EffectPos "head"` + `EffectDeath "blood_area2"` added: the thug bleeds from the head when he lands (the patch's readme: no more blood at the wrong time in the rail interrogations) |
| Mortuary Piano | EffectDamage `env_kill_cskt_hit` -> `blood_hit_0` + `EffectPos "head"` |
| Drugboat Forklift | first camera trigger of the fork hit 0 -> 1 |

The rest of the diff (6287 bytes) is whitespace. If `tables.vpp` already has the
gore (the patch's file dropped in) the option does nothing; the port logs it.
A mod folder with its own `tables.vpp` wins over the generated one (Extended
Cut's tables include the Gore Patch's). The patch's launcher "slider 30" is the
launcher's `Time=30` entry for the PC launcher, not read by the port.

## pun.exe check

At start the port fingerprints `pun.exe` (two FNV-1a 64 values: the whole file
and the non-code sections, ignoring the 4 GB "large address aware" header bit
the Extended Cut installer sets):

- the US 1.0 file (the original, the Gore Patch's US exe, Extended Cut's after
  its LAA flag): runs;
- same data, other code: runs, logs that its code changes have no effect;
- anything else (the Gore Patch's **UK** exe, 2719744 bytes, is a different
  build): a message ("this is not the pun.exe the port was made from...", a
  message box on the desktop, the boot screen on the Vita) and the game closes,
  instead of running recompiled code against another build's data.

## Extended Cut (GPL-3.0, ThePunisher2005-ExtendedCut/Extended-Cut)

Studied from its README, docs, installer and the CHANGELOG; **no code of it is
in this repo** (our source is private and its licence is GPL-3.0). It installs on
the player's own files: a plugin (`ExtendedCut.asi`, loaded by an ASI loader into
the Windows process, 15 000 lines of C++ hooking pun.exe's code) plus data
patches the Python installer applies to `tables.vpp`, `misc.vpp`, `mini.vpp`
and four level archives. It needs the Gore Patch's tables as its base.

How to use its data on the Vita/Mac without us touching any of it: on a PC
(or this Mac) run its installer on a **copy** of the game folder (after
copying the Gore Patch's `tables.vpp` into it; `numpy` for the hook part), then
copy the changed archives into `mods/extended-cut/dvd_pc/...` (a copy of the
game folder shows them: files differing from the original are `tables.vpp`,
`mini.vpp`, `misc.vpp`, `Meat1.vpp`, `zoo1.vpp`, `Chop1.vpp`, `nycracka.vpp`).
Its `.ec_original` backups, `scripts/`, `SDL3.dll`, `dinput8.dll`, `pun.exe` are
not needed.

Per feature:

| Feature | Where it lives | On the port |
|---|---|---|
| Restored kills: tiki torch impale, meat hook quick kill, blowtorch interrogation (+ their hotspots/triggers/animations) | tables.vpp (`env_kills`, `quick_kills`...), Chop1/Meat1/zoo1.vpp | **Data only: works via the override folder** (level and table data the engine already reads) |
| Table fixes: voice typos (21 enemy lines), Trailers list (Full Spectrum Warrior removed), noose start camera, gore tables, entity/weapons/items/skeleton tweaks | tables.vpp | **Data only** |
| Crack House line "Times Square's like Disneyland." | nycracka.vpp | **Data only** |
| Prison fixes (guard hair, noose drip file) | prison*.vpp | Data only; the noose drip is used by the plugin (see below) |
| Gore options: blood drops, bleeding gibs, extra head chunks, bigger head piece, neck stump bleeding, gun-interrogation blood pool, gunfire blood on walls, gib stumps (restored / bloodier / slim / tucked) | plugin + effect/model files added to mini.vpp | **Needs a reimplementation**: the files are inert without the plugin choosing them by name at run time. A clean one is possible from behaviour (spawn the game's own effects at hooks the port already has for the particle/effect system) |
| Black Colt, outfit switch (trench coat / T-shirt), costume kits, health bar skull, 2004 HUD / lifebar / crosshair / "2004 interrogations" | plugin + textures/models in mini.vpp, costume files | **Needs a reimplementation** per feature (outfit switch and 2004 HUD are the most self-contained) |
| Custom interrogation cameras, photo mode, Bodies kept, engine limits | plugin only | **Needs a reimplementation** (photo mode needs a free camera hook) |
| Frame cap 60/50/40/30/Off | plugin | Already in the port (`fps_cap`) |
| Controller support, button prompts (Xbox/PlayStation/Steam Deck icons in misc.vpp, stick pictures in mini.vpp), analog interrogations, keyboard walk key, Extended menu with mouse | plugin + misc/mini icons | **Not applicable**: the port has its own pad layer and prompts (pad_input.c, menu pages); the icon archives are harmless but unused |
| 4 GB flag (`laa`) | one header bit of pun.exe | Not applicable (the port's memory is its own); the exe check ignores that bit |
| Costume Launcher | separate PC tool | Not applicable |

Tested (copies only). **Vita3K** (build-vita, Gore patch and Mods on, no `mods/`
folder at all: the default of every player): Chop Shop played from the menu to
the fight, the log shows the gore tables built in under 2 s into
`ux0:data/punisher/mods/.cache/gore/` and opened by the game, no error.
**Mac**: with the Extended Cut's seven archives in `mods/extended-cut/` the game
opened its `tables.vpp`, `misc.vpp`, `mini.vpp` and, in the Chop Shop mission,
`Chop1.vpp` (mission loaded, played a fight, no missing file); the Extended
Cut's `pun.exe` (LAA flag) is accepted. Not played: Meat1/zoo1/nycracka, and the
interrogations the Gore Patch changes (rail pushes, the piano): the nearest one,
Takagi's balcony rail, is upstairs behind a commando fight, too long to script
blind, so there is no gore on/off screenshot of a rail kill; the change itself
is checked token for token against the patch's table.

What the data-only route gives, then: the restored kills and level content, the
table/voice/camera fixes and the Gore Patch's gore. The gore **options**, the
costumes and the HUD/camera extras do not appear until they are reimplemented.

### Licence: what needs the authors or the port going GPL

- Using their **data** through the override folder needs nothing from us: the
  player runs their installer on their own files; we ship nothing of it.
- **Their installer's patch data** (tables.patch.json, mini.patch.json/ceg,
  the paint data, the numbers in the Python files: hook positions, stump
  transforms) is part of the GPL release. Embedding it in the port (to apply
  it ourselves, so players need no PC step) would be a derivative work:
  needs the authors' written permission, or the port's source under GPL-3.0.
- **Their plugin code** (ExtendedCut.cpp, `ec_*.h`): same; reading it to
  reimplement is allowed, copying or translating it is not. A clean
  reimplementation of a feature from its *behaviour* (what the CHANGELOG and
  README describe, what a player sees) is free; anything that ports their
  constants, tables of offsets or structure needs permission/GPL.
- **Their art/game-derived assets**: the plugin ships SDL3 (zlib licence, fine)
  and a few images of its own (menu); the stump/Colt/outfit files are made from
  the player's own game files, so they are not redistributable by us either.
- The Costume Launcher is GPL-3.0 too; irrelevant for the Vita.

Decision for the user: stay with "data via override folder" (done), ask the
authors for permission to read/derive more, or open-source the port under
GPL-3.0 (which would also allow embedding the patch data and reusing the
plugin's code).
