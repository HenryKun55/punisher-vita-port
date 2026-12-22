# Brazilian Portuguese (pt-BR)

The port's fifth language: `language = "Portugues (BR)"` in punisher.toml (the
RECOMP page in OPTIONS, or `PUN_SET_language=5`). The voices stay English; every
text the game shows is ours. On the Vita it is the default when the console's
language is Portuguese.

## How it works

The release has no Portuguese and the user's files are never changed. With pt-BR
the game runs in English (strings.tbl column 0, the English packfiles and fonts)
and `shim/src/lang.c` puts our text in place of the English one when the game's
table parser has a table in memory (a hook at 0x005270B7 in f_00526F90, the
parser's "file open", for the read and the preloaded paths alike).

`data/lang/pt_br.txt` holds only our text, keyed like the game's tables:

- `[strings.tbl]`: by the entry's `#id`;
- the others (`levels.tbl`, `extras.tbl`, `inter_voice.tbl`, `hints.tbl`,
  `env_kills.tbl`, `crime_punishment.tbl`): by the order of their `En:` entries;
- each level's `<level>_text.tbl` (in the level's own packfile, compressed: its
  speech subtitles, tutorial prompts, `$USE$` actions and countdowns; 97 tables,
  2585 texts, 2182 different ones): by the entry's number, the English is its
  `Text:` line.

Also from lang.c:

- XSTR (0x004DD530) gives our text for the menus built before strings.tbl is
  loaded (the main menu's items are made by static constructors);
- key names (f_0046CE30, a switch over the game's literals: `Up`, `Space`,
  `Pad 1`...) are ours (`Cima`, `Espaço`, `Num 1`); the literal `Space` itself
  stays, the sound code also reads it as a reverb preset name;
- the controls screen's help bar puts `Arrow Keys:` there itself: `Setas:` is
  written over it while pt-BR is on (and the English back otherwise);
- fonts get kerning pairs for their accented letters on load (below).

The port's own OPTIONS pages (DISPLAY, GRAPHICS, SOUND, CONTROLLER, CONTROL
MAPPING, RECOMP/GENERAL, RESTART) and the controller words put into the game's
texts (button names, the stick sentences) are the `MENU_LANG_PT` column of
`texts[]` in `shim/src/menu_text.c`, with the other languages; words the game
already has (On/Off, Restore Default Settings...) come from its strings.tbl,
ours in pt-BR. Labels up to ~24 letters, values ~14. The port's menu font
(Oswald, `tools/make_menu_art.py` FONT_CODES) carries ã õ Ã Õ for it.

The Vita's boot screens (`shim/src/vita_bootui.c`: the version line, what's new,
the update messages) are in pt-BR when the game is (`language = 5` in
punisher.toml) or, before a language was saved, when the system's is
Portuguese; the notes themselves are the `[pt]` section of
`platform/vita/notes/whatsnew.txt`. The errors the updater library reports stay
in English.

Textures with story text drawn in them get our text on top in pt-BR
(`texfile_lang` in `shim/src/texture_files.c`): `data/lang/textures/<hash>.png`
(shipped as `lang/textures/`), named by the texture's dump hash, 4x the game
texture's size; the game's pixels are scaled up to it and the overlay laid over
them by its alpha. They are our own drawings, made by `tools/lang/make_textures.py`
(fonts in `tools/lang/fonts`, Apache 2.0): the apartment wall's notes, the
homicide case folder, the mugshot sheet's record (its photos stay the game's).
`--preview <dump dir> <out>` shows them over the user's dumped textures. Street
signs, POLICE, TAXI and the like stay as they are (New York), and so does the
yellow accident report, unreadable at its size.

Everything else the game shows comes from these tables: the exe's other English
literals behind the menus are the fallback of an inline XSTR (`count > id ?
table[id] : "literal"`) and never show.

It ships beside the Mac executable (`build/lang/pt_br.txt`) and in the vpk
(`app0:lang/pt_br.txt`); `PUN_LANG_FILE` points elsewhere. A missing entry stays
English.

`tools/lang/ptbr.py` reads the English from the user's own `tables.vpp` (never
into the repo):

- `todo <game dir>`: what is left to translate, per table;
- `check <game dir>`: unknown keys, printf arguments (`%s`, `%d`, in order),
  `$BUTTON$` names, `@` and `\n` line breaks, `\xB1` icons, characters outside
  Windows-1252, quotes;
- `sheet <game dir> <file>`: English and Portuguese side by side, a work file
  for review (keep it out of git: it has the game's English).

## Fonts

The game's fonts (misc.vpp: `interface`, `title`, `bigtitle`, `hud`, in
`fonts.ceg`, 224 characters 0x20-0xFF) already draw every Latin-1 letter:
á à â ã é ê í ó ô õ ú ç and their capitals included (checked on the font pages
of fonts.ceg). The French, Spanish and Italian font packs differ from the English
one only in controller icons. `score` and `digital_small` are digits only.

Their kerning pairs leave the accented letters out, though: `OPÇÕES` came out
`OP Ç Õ ES` in the title font (P-C and O-E have pairs, P-Ç and Õ-E none). In
pt-BR each .vf2 gets, as it is loaded (a hook at 0x00518CC5 in f_00518C50), its
base letter's pairs for every accented letter, both sides and accented next to
accented (`interface` 393 pairs + 909, `title` 4779 + 7584).

## Style

A hard, dry Frank Castle: short sentences, no softening. Thugs talk street
Portuguese (`tô`, `pra`, `tá`, swearing kept at the English's level). Menus and
HUD: short, in the game's own case (capitals where the English has them).
Imperatives in the "você" form (`Aperte`, `Use`, `Mate`).

## Glossary

| English | pt-BR |
|---|---|
| The Punisher (the man) | o Justiceiro (the game's title stays The Punisher) |
| Slaughter Mode | Modo Massacre |
| Quick Kill | Execução Rápida |
| Special Kill | Execução Especial |
| interrogate / interrogation | interrogar / interrogatório |
| human shield | escudo humano |
| skull (icon, award) | caveira |
| style points | pontos de estilo |
| combo multiplier | multiplicador de combo |
| innocent | inocente |
| thug | bandido |
| stress level | estresse |
| War Zone / War Journal / Armory / Upgrades | Zona de Guerra / Diário de Guerra / Arsenal / Melhorias |
| Apartment | Apartamento |
| Mission Briefing / Debriefing | Briefing da missão / Relatório |
| Objective (Complete / Failed / Updated) | Objetivo (concluído / falhou / atualizados) |
| Challenge Mode / Punishment Mode | Modo Desafio / Modo Punição |
| section (restart section) | trecho |
| level | fase |
| Easy / Medium / Hard | Fácil / Médio / Difícil |
| Gold / Silver / Bronze Medal | Medalha de Ouro / Prata / Bronze |
| Cheats | Trapaças |
| profile | perfil |
| autosave | salvamento automático |
| Closed Caption | Legendas |
| Gore Level | Nível de violência |
| Brightness | Brilho |
| analog stick / thumbstick | analógico |
| trigger | gatilho |
| directional pad | direcional |
| Frag Grenade / Flashbang / Molotov Cocktail | Granada de fragmentação / Granada de luz / Coquetel molotov |
| assault rifle / shotgun / SMG / machine pistol | fuzil de assalto / escopeta / submetralhadora / pistola-metralhadora |
| scope / silencer / grenade launcher / magazine | mira telescópica / silenciador / lança-granadas / carregador |
| Comic Covers / Concept Art / News Clippings | Capas de HQ / Arte conceitual / Recortes de jornal |
| Kingpin | Rei do Crime (Wilson Fisk) |
| Jigsaw | Retalho |
| Bullseye | Mercenário |
| Black Widow | Viúva Negra |
| Iron Man | Homem de Ferro |
| Eternal Sun | Sol Eterno |
| Fisk Industries / Stark Industries / Stark Towers | Indústrias Fisk / Indústrias Stark / Torres Stark |
| Bushwacker, the Gnuccis, Kreigkopf, Takagi, Soap, Joan, Dave | unchanged |

Units in the weapon texts are metric (feet, yards, pounds, inches converted).
