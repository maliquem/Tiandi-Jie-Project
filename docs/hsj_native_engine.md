# `hsj` — Especificacao da Engine Nativa Limpa (`HsjNative.exe`, Fases N1..N5)

Finalidade: especificacao binaria medida dos formatos de runtime de `hsj` (`v1.06E`) e arquitetura C++20/D3D11 de `HsjNative.exe` sem `Exe/Rpg.exe` nem `protect.dll`.
Estado atual: **Fases N1..N5 concluidas e certificadas** — `HsjNative.exe` completo sem `Rpg.exe`/`protect.dll` (`docs/hsj_qa_report.md`: `16/16` capturas `1920x1080` + `2/2` presets CRT, `18/18` `av_check_dump` verdes, `hsj_runtime_tests.exe` `ALL PASSED`, `23/23` Python stdlib OK, `insert_prepare` `8.205/8.205` `0` bloqueantes).
Proximo passo: encerrado — execucao direta em `work/hsj/game/Exe/HsjNative.exe` (`hsj_runtime.ini`).
Referencia de extracao, StarForce e localizacao: `docs/hsj.md`, `docs/hsj_localization.md`, `docs/hsj_runtime.md`.

---

## 1. Regras e Politica Visual (Decisao dela)

- Zero execucao de `work/hsj/game/Exe/Rpg.exe` e `protect.dll` (StarForce `v3.03.017`).
- Widescreen real `856x480` apenas em campo/mapa (Fases N2+); telas fixas `4:3` (`640x480 -> 1440x1080` pillarbox; `12.dat` `640x400 -> 1440x900`) em FMVs, Titulo, Menus e Combate.
- Upscale HD `4x` exclusivamente em arte 2D ilustrada Bucket B (`hd/bucket_b_manifest.json`: `69` `.SF2` + `231` `.JPG`); `0%` upscale nos `6,059` ativos Bucket C.

## 2. Catalogo Reverso `.EVE` (Cruzado com `work/ychjl/game/exe/RPG.exe`)

- Fonte medida em `hsj`: `11` `Mp*.eve` soltos (`Patch106e`) sobrescrevem `230` `MP*.EVE` em `Multimedia/Map/Dat/Dat.dat` -> `230` scripts unicos, `33,765` instrucoes, `74` opcodes distintos, tamanho por opcode 100% invariante.
- Cabecalho `.EVE`: `uint32 num_groups` (`130`) + `uint32 first_group_offset` (`8 + num_groups * 16 = 2088`) + diretorio `num_groups x 16 B` (`group_offset, insn_count, reserved, group_byte_size`).
- Diferenca critica vs `.MSG`: em `.EVE`, `group_offset` inicia diretamente em `uint32 insn_offsets[insn_count]` (`4 * insn_count` bytes), **sem** `uint32 flags` de 4 bytes no topo do grupo.
- Disassembly estatico em `work/ychjl/game/exe/RPG.exe` (`462,848 B`, `ImageBase 0x00400000`): dispatcher AST em `0x0040B3CA` (`cmp eax, 0x9A` -> tabela de indices `0x0040BF2C` -> jump table `0x0040BDC8` com `88` handlers unicos + default `0x0040BDB0`), vtables em `0x004602B0..0x004606C4`, metodos `execute()` em `0x0040BFE0..0x0040F680`.

| Opcode | Tamanho | Freq (`hsj`) | Handler `ychjl` | Semantica Medida |
| :--- | ---: | ---: | :--- | :--- |
| `0x00` | `4 B` | `3,566` | `0x40BFE0` | `nop_or_end_block` |
| `0x01` | `8 B` | `2,016` | `0x40C000` | `wait_frames(ticks)` |
| `0x02` | `12 B` | `2,234` | `0x40C080` | `set_flag_or_var(id, val)` |
| `0x03` | `12 B` | `266` | `0x40C0C0` | `inc_dec_var(id, delta)` |
| `0x04` | `12 B` | `9` | `0x40C100` | `branch_or_jump_group(grp, idx)` |
| `0x05` | `12 B` | `4,892` | `0x40CB70` (`0x33` em `ychjl`) | `show_dialogue(uint8 speaker_id, uint8 expr, uint8 side, uint16 msg_line, uint16 res, uint8 mode)` |
| `0x0B` | `33 B` | `2,285` | `0x40C140` | `load_npc(char[20] name, ...)` |
| `0x0C` | `28 B` | `2,923` | `0x40C220` | `set_npc_target_or_anim(char[20] name, ...)` |
| `0x0D` | `4 B` | `—` (`ychjl`) | `0x40C320` | `npc_sync_wait` |
| `0x11..0x1F` | `4..52 B` | `4,845` | `0x40C360..0x40CAA0` | Controle NPC: `0x13` pos/dir (`33 B`), `0x16` spawn (`52 B`), `0x17` hsj spawn (`52 B`), `0x19` path (`52 B`), `0x1A` trigger (`36 B`), `0x1B` remove (`24 B`), `0x1C`/`0x1D` lock/wait (`4 B`), `0x1F` visibilidade (`33 B`) |
| `0x35` | `4 B` | `230` | `0x40CBF0` | `scene_init_begin` (carrega `MP0000\MPMP0000.SCI` / estado de mapa) |
| `0x36` | `8 B` | `19` | `0x40D120` (`ychjl` divergia) | `open_shop(shop_id)` — medido nos 19 usos reais de `hsj` (`Shopitem[0..18]`, dialogos de mercadores) |
| `0x37` | `16 B` | `187` | `0x40D200` (`ychjl` divergia) | `start_battle(layout_gr_id, mode_flag, lose_pc)` — medido nos 187 usos reais de `hsj` (`Layoutgr[1..134]`) |
| `0x39` | `8 B` | `4` | `0x40D510` | `camera_shake_or_scroll` |
| `0x3A` | `34 B` | `673` | `0x40D780` | `change_map(char[20] map_name, uint32 x, uint32 y, uint16 dir)` (`%s\MP%s.SCI`) |
| `0x3D`, `0x3E` | `5 B`, `4 B` | `20`, `12` | `0x40DA50`, `0x40DAA0` | `screen_fade_mode`, `end_cutscene_or_return` |
| `0x47..0x4D` | `8..16 B` | `3,807` | `0x40DC60..0x40DEA0` | Saltos condicionais `if_var_eq_jmp` (`0x47`), `if_flag_eq_jmp` (`0x48`), `0x49..0x4C` comparacoes, `0x4D` marcador/label (`8 B`) |
| `0x51..0x5E` | `4..24 B` | `2,202` | `0x40DEC0..0x40E2B0` | `0x51` input lock (`5 B`), `0x53` fade out (`5 B`), `0x54` fade in (`5 B`), `0x55` sleep (`5 B`), `0x56`/`0x57` tint (`14 B`/`4 B`), `0x58` camera pan (`24 B`), `0x5A`/`0x5B` fade ex (`6 B`), `0x5D`/`0x5E` overlay (`7 B`/`5 B`) |
| `0x65..0x68` | `5..13 B` | `209` | `0x40E2C0..0x40E3D0` | Camera: `0x65` pos (`13 B`), `0x66` focus party (`12 B`), `0x67` follow (`5 B`), `0x68` focus NPC (`8 B`) |
| `0x79..0x87` | `4..16 B` | `640` | `0x40E620..0x40EC70` | Party/inventario: `0x79`/`0x7A` add/rem party (`5 B`), `0x7E`/`0x7F` add/rem item (`16 B`), `0x80`/`0x81` learn/forget magic (`8 B`), `0x85` heal (`8 B`) |
| `0x89..0x9A` | `4..26 B` | `1,152` | `0x40ED70..0x40F680` | `0x8E` audio MP3/WAV (`16 B`), `0x8F` VFX em NPC (`26 B`), `0x90..0x93` pan camera (`4 B`), `0x94` choice (`16 B`), `0x95` quest prompt (`8 B`), `0x96` dinheiro (`12 B`), `0x97` alquimia (`8 B`), `0x98` FMV Bink (`12 B`), `0x99` capitulo (`12 B`), `0x9A` loja (`4 B`) |
| `0xA0..0xA6` | `12..16 B` | `103` | exclusivo `hsj` | Flags/condicionais de eventos adicionados em `hsj` (`0xA0` `12 B`, `0xA2`/`0xA3`/`0xA4`/`0xA6` `16 B`) |

## 3. `.SCI`, `.PAT`, `.BAK`, `.MDT` e `Save/NewGame.TSF`

- **`MPMP*.SCI` (`223` arquivos, stride `1,139 B`, `1..3` registros):** registro de cena do mapa com `active_flag` (`+0x00`), label CP950 (`+0x01`), `backdrop_jpg` (`+0x74`), `mask_sf2` `MK*.SF2` (`+0xD9`), `bg_sf2` `MB*.SF2` (`+0x13D`), `npc_sci` `NP*.SCI` (`+0x205`), `eve_path` (`+0x2CD`).
- **`NP*.SCI` / `CURSOR.SCI` / `MAINNPC.SCI` / `SUBNPC.SCI` (`267` `NP*.SCI` + `4` em `Sys.DAT`, stride `551 B`):** registro de sprite/ator com nome `.SF2` (`+0x00`, `64 B`), parametros (`+0x64`, `2 x int32`), caminho relativo `.SF2` (`+0x7B`).
- **`Sys.DAT::DDDES.SCI` (`70 B`):** flag (`+0x00`), `tile_w=64`, `tile_h=48`, `width=640`, `height=480` (`+0x01..0x10`, `4 x uint32`), caminho fonte (`+0x14`, `..\multimedia\font\font20.fnt`).
- **`Music.DAT::{MP3LIST.SCI, WAVLIST.SCI}` (`57` e `21` registros, stride `51 B`):** indice de faixas MP3/WAV carregado por `0x4032C0`/`0x403380`.
- **`.BAK` (`297` pares identicos em `Map/*.DAT`):** copia binaria exata de `MPMP*.SCI` e `NP*.SCI`.
- **`.PAT` (`Map/*.DAT`):** `FILENPC.PAT` (`223` arquivos, `65,536 B = 256 x 256 B` slots CP950 de caminhos `.SF2`); `NPVFL.PAT` (`223` arquivos, `4 * N` bytes, flags `uint32` por NPC).
- **`Mp3001.dat::MP3001.MDT` (`4,004 B`):** `uint16 w=64`, `uint16 h=48` (`+0x00..0x03`) + `4,000 B` de dados de grid.
- **`Multimedia/Save/NewGame.TSF` (`122,633 B`):** snapshot inicial de save (`0x0000`: titulo `20 B`, `0x0014`: ints `(chapter, ...)`, `0x002C..0x5E14`: Banco 0 de inventario com `6` abas x `0x0FA4 B` [`int32 ids[500]`, `int32 counts[500]`, `int32 numItems`], `0xBC00`: `9` slots `Api` x `848 B`, `0xE0A5`: dinheiro `int32`, `0xE0A9`: `prompt_id`, `0xE0B1`: `"mp0309\\MPMP0309.SCI"`, `0xE0E3`: `(x, y, flag, dir)`, `0xE179..0x1DF09`: vetor `int16_t` de variaveis).

## 4. Tabelas `Multimedia/public/*.DAT` / `*.ENC` (`19` arquivos)

Cifra medida: `ENC[i] = DAT[i] ^ (i % 255)`. Pares sincronizados (`11` exatos): `ail2`, `api`, `battlegb`, `enemy_ai`, `firttech`, `layoutg`, `layoutgr`, `layoutteam`, `miscinfo`, `refinek`, `shopitem` (mais `magiccon`).

| Tabela | Bytes | Stride | Registros | Par `.DAT`/`.ENC` | Papel / Campos Principais |
| :--- | ---: | ---: | ---: | :--- | :--- |
| `Ail2` | `1,037,120` | `926 B` | `1,120` | Sim (`eq=True`) | Itens (`name +0x000` 20 B, `desc +0x188` 300 B) |
| `Api` | `1,273,696` | `848 B` | `1,502` | Sim (`eq=True`) | Personagens/monstros (`char_id +0x008`, `name +0x00C` 20 B) |
| `Firttech` | `1,019,760` | `560 B` | `1,821` | Sim (`eq=True`) | Magias/tecnicas (`name +0x004` 20 B, `desc +0x17C` 108 B) |
| `Magiccon` | `32,000` | `64 B` | `500` | Sim (`eq=True`) | Condicoes de invocacao (`name +0x004` 20 B) |
| `BattleGB` | `6,204` | `94 B` | `66` | Sim (`eq=True`) | Cenarios de batalha (`name +0x018` 32 B) |
| `Enemy_ai` | `15,848` | `56 B` | `283` | Sim (`eq=True`) | Padroes de IA inimiga (`name +0x004` 20 B) |
| `Layoutgr` | `130,556` | `508 B` | `257` | Sim (`eq=True`) | Grupos de encontros (`name +0x044` 40 B) |
| `Layoutg` | `20,828` | `508 B` | `41` | Sim (`eq=True`) | Grupos auxiliares (`name +0x044` 40 B) |
| `LayoutTeam` | `228,600` | `508 B` | `450` | Sim (`eq=True`) | Equipes inimigas (contagem em `+0x24`) |
| `Levelup` | `400` / `404` | `4 B` | `100` | Nao | Tabela cumulativa de XP (`uint32[100]`) |
| `Magictb` | `2,448` / `4,032` | `36 B` | `68` | Nao | Aprendizado de magias (`9 x uint32`, ultimo campo = `tech_id`) |
| `Miscinfo` | `1,054` | `1,054 B` | `1` | Sim (`eq=True`) | Configuracoes gerais + caminhos `Fight\Other\Stone001..005.sf2` + BGM batalha |
| `Refinek` | `1,156` | `68 B` | `17` | Sim (`eq=True`) | Matriz de alquimia `17 x 17` (`uint32`) |
| `Refinet` | `804` / `4,836` | `12 B` | `67` | Nao | Receitas de alquimia `(uint32 in_a, uint32 in_b, uint32 out_id)` |
| `Shopitem` | `36,936` | `648 B` | `57` | Sim (`eq=True`) | Lojas (`type +0x00`, `count +0x04`, itens[50] `+0x1C`, precos[50] `+0xE4`) |
| `Layout.ENC` | `64` | `64 B` | `1` | So `.ENC` | Matriz de posicionamento em combate (`0xFF` preenchido) |
| `Layoutgr2.enc` | `127,000` | `508 B` | `250` | So `.ENC` | Copia v2 de grupos de encontros |
| `Test_g.enc` | `20,828` | `508 B` | `41` | So `.ENC` | Layout de teste interno |
| `備份LayoutTeam.ENC` | `169,672` | `508 B` | `334` | So `.ENC` | Backup antigo de equipes |

## 5. Arquitetura `HsjNative.exe` (Fase N1)

- Modulos em `runtime/hsj/src/native/`:
  - `vfs.{h,cpp}`: VFS case-insensitive (`en/Multimedia/...` -> `Multimedia/...` solto -> `en/Multimedia/*.DAT` -> `Multimedia/*.DAT` formato `0x31` + TOC `39 B`).
  - `sf2_sprite.{h,cpp}`: parser/blitter `SF2\x05` (`0x00` / `0x6F`) para buffer `1x` RGB555/RGB565/BGRA8 + submissao automatica de `HdQuadDraw` `4x` Bucket B via `bucket_b_manifest.json` (0% Bucket C, preservando oclusao `1x`).
  - `vwf_font.{h,cpp}`: carregador `font20.fnt`, `sfont20.fnt`, `Font24.fnt` (`13,791` glifos 1bpp MSB-first) + `font_widths.json` + tags `/s`, `/n`, `=0`, `=b`, `=r`, `/t`, `/q`, `/z`, `<COLOR:#RRGGBB,#RRGGBB>`, `<VAR:N>`.
  - `bink_player.{h,cpp}`: carregamento dinamico de `binkw32.dll` (`1..12.dat`, `640x480` e `12.dat` `640x400`) com `FmvSubtitles` (`125` cues), `--qa-movie`, `--qa-movie-frame`, mudo em `--headless`.
  - `bass_audio.{h,cpp}`: carregamento dinamico opcional de `Bass.dll` (NoSound/mudo em `--headless`), suporte a streams soltos e `Music.DAT`.
  - `title_scene.{h,cpp}` + `native_main.cpp`: loop Win32 `WinMain` `60 Hz` + acumulador `25 Hz`, intro `1.dat` -> `2.dat` -> titulo `MEN_9300` (`74` frames) + botoes `MEN_9301..9303` (`(351,309)`, `(385,310)`, `(416,325)`) + sub-tela Load `MEN_9304` + CLI `--headless`, `--qa-dump`, `--qa-scene=title|load|fmv|field|dialogue`, `--qa-map`, `--qa-eve-group`, `--qa-movie`, `--qa-movie-frame`, `--qa-exit-after-dumps`, `--qa-skip-intro`, `--lang=en|zh`, `--crt`, `--hd-2d`.

## 6. Arquitetura `HsjNative.exe` (Fase N2)

- `campaign_state.{h,cpp}`: parser/mutador `Save/*.TSF` (`122,633 B`: `NewGame.TSF` em `0x0000`, `0x0014`, `0x3F00`, `9` slots `Api` em `0xBC00`, mapa `0xE0B1`, coords `0xE0E3`, vetor `int16_t` `0xE100..0x1DF09`) + tabelas `Sys.DAT::NAMELIST.LIS` (`97` nomes) e `PROMPT.LST` (`56` prompts).
- `field_map.{h,cpp}`: loader `Map/MP*.DAT` (`MPMP*.SCI`, `NP*.SCI`, `NPVFL.PAT`), decodificacao WIC de `.JPG` + tiles `4x` Bucket B `<= 2048 px` (`load_jpg_hd_tile`), camadas `MB*.SF2`/`MK*.SF2` `1x`, lider `MAINNPC.SCI` e NPCs ordenados por `Y` estritamente em `1x` (0% Bucket C), camera `856x480` com deadzone `[364..492]` e centralizacao limpa para mapas `< 856 px`.
- `dialogue_box.{h,cpp}`: parser `.MSG` (`130` grupos, `uint32 flags + line_offsets`), renderizador `F-TALK`/`F-NAME`/`F-YESNO` `1x` com bustos `4x` Bucket B (`Sys.DAT::*-2.SF2`), word-wrap VWF `font20.fnt`, cores `=0`/`=b`/`=r`/`<COLOR>`, `/s`, `/t`/`/q` (1-based line -> `var[999]`) e `/z` (`Yes/No`).
- `eve_vm.{h,cpp}`: parser `.EVE` (`130` grupos sem `flags`) e interpretador dos `74` opcodes (controle/condicionais `0x47..0x4C` & `0xA0..0xA6`, dialogo `0x05`, NPCs `0x0B..0x1F`, `change_map` `0x3A`, fades `0x53`/`0x54`, camera `0x65..0x68`/`0x90..0x93`, party/itens/dinheiro/magias `0x79..0x87`/`0x96`, audio `BassAudio` `0x8E`, escolhas `0x94`, FMV `BinkPlayer` `0x98`, hooks `0x36`/`0x97`/`0x9A`).
- `field_scene.{h,cpp}`: integracao `TitleScene` (`New Game`/`Load Game`) <-> `FieldScene` (`856x480` widescreen; `4:3` em FMVs `0x98` e Titulo) + `--qa-scene=field|dialogue`, `--qa-map`, `--qa-eve-group`.

## 7. Arquitetura `HsjNative.exe` (Fase N3)

- `game_tables.{h,cpp}`: parser deterministico de `public/*` (`.DAT` com fallback `.ENC` `XOR (i % 255)`):
  - `Ail2` (`1,120 x 926 B`: `name +0x000`, `price +0x014`, `category +0x018`, `rank +0x024`, `atk/def/mag/spd/luk +0x038..0x048`, cura `+0x0C4/+0x0D0/+0x0D8/+0x0DC`, `desc +0x188`, `equipClass +0x34E`, `alchemyCat +0x372`, `alchemyElem +0x376`);
  - `Api` (`1,502 x 848 B`: `charId +0x008`, `name +0x00C`, `level/xp +0x020/+0x024`, `hp/maxHp/mp/maxMp +0x02C..0x038`, `atk..luk +0x03C..0x04C`, `souls[5] +0x054`, `equipped[3] +0x090`, `soulPoints +0x0A8`, `techs +0x0AC..+0x194`);
  - `Firttech` (`1,821 x 560 B`: `name +0x004`, `category +0x018`, `mpCost +0x038`, `desc +0x17C`), `Magictb` (`68 x 36 B`), `Levelup` (`100 x 4 B`), `Refinek` (`17 x 17 uint32`) + `Refinet` (`67 x 12 B`), `Shopitem` (`57 x 648 B`).
- `campaign_state.{h,cpp}`: leitura/escrita dos `9` slots `Api` (`+0xBC00`), `heal_full_party()` real (`HP=MaxHP`, `MP=MaxMP`), alocacao Cinco Almas + desbloqueio `Magictb`, uso de consumiveis, equipar/desequipar, persistencia de inventario 6-abas (`0x002C..0x5E14`) e gravacao atomica `.tmp -> Save01..10.TSF` (`122,633 B`).
- `camp_menu.{h,cpp}`: menus `4:3` (`640x480` pillarboxed `1440x1080`) usando ativos EN reais (`MEN_0001`, `MEN_9003`, `MEN_9304`, `Sys.DAT::1-2..6-2.SF2` Bucket B `4x`; `MEN_6B01..6B05`, `MEN_9305`, `F-YESNO` estritamente `1x` Bucket C) nas abas Status, Itens/Equipamentos, Cinco Almas/Tecnicas, Alquimia (`0x97`), Loja (`0x9A`), Diario (`PROMPT.LST`) e Save/Load `.TSF`.
- `field_scene.{h,cpp}` + `native_main.cpp`: `ESC`/clique direito abre `CampMenu`; `EveVm::consume_hook_events()` despacha `0x9A`/`0x97`; `active_view_width()` alterna `640` (menus) <-> `856` (campo widescreen); CLI `--qa-scene=camp_status|camp_items|camp_souls|camp_alchemy|camp_save|shop` e `--qa-shop=<id>`.

## 8. Arquitetura `HsjNative.exe` (Fase N4)

- `game_tables.{h,cpp}` + `campaign_state.cpp`:
  - `BattleGB` (`66 x 94 B`: `bgId +0x000`, `floorSf2 +0x004`, `name +0x018` EN), `Layoutgr` (`257 x 508 B`) / `Layoutg` (`41 x 508 B`: `teamCount +0x018`, `teamIds[10] +0x01C`, `name +0x044`, `modeFlag +0x06C`, `battleGbId +0x070`, `encounterRate +0x09C`), `LayoutTeam` (`450 x 508 B`: `enemyCount +0x000`, `enemyApiIds[8] +0x004`, `positions[8] +0x024`, `money +0x074`, `soulPts +0x078`, `drops[4] +0x080`, `dropRates[4] +0x090`), `Enemy_ai` (`283 x 56 B`: `attack/skill/special` em `+0x018..+0x020`), `Magiccon` (`500 x 64 B`: `name +0x004` EN), `Miscinfo` (`1 x 1,054 B`: `Stone001..005` + `battleBgmPaths` em `+0x1FC`);
  - `ApiActor`: stems de sprite em `+0x288..+0x308` (`STN/USE/HIT/DEF/MOV/BAK/RED/MAG`);
  - `Ail2Item::equipClasses` (`9 x uint32_t` em `+0x34E`) validado por `GameTables::can_actor_equip` e `CampaignState::equip_item`.
- `battle_scene.{h,cpp}`:
  - Estados `BattlePhase`: `Inactive -> ActiveTick (ATB SPD) -> CommandMenu (Main / TargetEnemy / TargetAlly / SkillList / ItemList) -> AnimAction -> VictoryPanel / Defeat / Escaped`.
  - Render `4:3` (`640x480` pillarboxed `1440x1080`): pisos `Fight/flr/*.SF2` `1x`, sprites `Fight/*dir.DAT` (`STN/ATT/HIT/DEF/END`, `anim[1..N-1]` ancorado por `bbox` nos pes) `1x` (0% Bucket C), HUD EN `en/Multimedia/Fight/Itf/itf_0020/0025/0030/0053/0400` `1x`, artes 2D Bucket B `4x` exclusivamente `itf_0012.SF2` e `itf_0210.SF2`.
  - Derrota sem branch de roteiro reproduz FMV `Mov/10.dat` + `hsj_fmv_subtitles.json` e retorna a `TitleScene`.
- `eve_vm.{h,cpp}` + `field_scene.{h,cpp}` + `config.{h,cpp}`:
  - Opcode `0x37` entra em `EveVmState::WaitBattle`, expoe `EvePendingBattle` e retoma na instrucao seguinte via `notify_battle_finished()`; opcode `0x36` despacha `shop` (`Shopitem[0..18]`).
  - Flags QA `--qa-scene=battle|battle_skill|battle_victory` e `--qa-battle=<id>`.

## 9. Certificacao Fase N5 (`tools/hsj/qa_harness.py` + `docs/hsj_qa_report.md`)

- `tools/hsj/qa_harness.py` + `tools/hsj/test_hsj_qa_harness.py`: harness 100% Python stdlib puro (`struct`/`zlib`/`json`/`subprocess`/`os.replace`) executando exclusivamente `work/hsj/game/Exe/HsjNative.exe` sob `--headless --lang=en --hd-2d=1 --widescreen=1 --qa-dump --qa-exit-after-dumps=1` (`0%` `Rpg.exe`/`protect.dll`), com backup/restauracao atomica de `Multimedia/Save/Save01.TSF` e encerramento estrito por PID filho.
- `16/16` capturas `1920x1080` (`.png` + `_final.rqabuf` + `_native_1x.rqabuf` + `manifest.json`) em `work/hsj/_diag/qa_phase5_full/` nas `6` familias visuais (FMVs `1/6/11/12.dat`, Title/Load `4x` EN, Campo `856x480` `mp0101` + quarto `< 856 px` `mp0104` centralizado, Dialogo VWF + busto `4x`, Camp Status/Items/Five Souls/Alchemy + Shop, Combate ATB + Victory `4x`) + smokes CRT (`aperture_grille`, `slot_mask`).
- Gates finais: `18/18` `agy-vision::av_check_dump` (`profile="visual"`, `passed=true`), `av_check_l10n` (`0` vazamentos CJK reais, `0` overflows), `gametrans::insert_prepare` (`373/373` cenas / `8.205` linhas `0` bloqueantes) + `insert_qa_vision(action="plan")` (`24` checkpoints em `qa_ledger.redb`), `hsj_runtime_tests.exe` `ALL PASSED` e `23/23` testes Python stdlib verdes (`docs/hsj_qa_report.md`).
