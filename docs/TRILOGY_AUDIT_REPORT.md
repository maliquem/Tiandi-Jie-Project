# TRILOGY_AUDIT_REPORT.md — Auditoria Forense da Trilogia (`smzz`, `ychjl`, `hsj`)

Objetivo: registro medido da auditoria forense de textos, `.EXE`, FMVs, saves, texturas `.SAF`/`.SF2`, runtime e `Release/` nos 3 jogos.
Estado: PASS (`all_passed: true` em `work/_audit_l10n_report.json`; 3/3 `smoke_1080p=True` em `Release/`).
Proximo passo: instalar `numpy` na toolchain Python se quiser reexecutar as 10 suites legadas de codec/HD (`tools/*/test_*.py`) listadas na secao 6.
Detalhes: scripts `tools/audit_trilogy_l10n.py`, `tools/test_audit_trilogy_l10n.py`, `tools/build_release.py`.

## 1. Cobertura de texto, `.EXE`, FMVs e saves (medido por `tools/audit_trilogy_l10n.py`)

| Metrica | `smzz` (1999) | `ychjl` (2001 V2.0) | `hsj` (2002 `v1.06E`) |
| :--- | ---: | ---: | ---: |
| `.MSG` arquivos auditados | 80 | 317 soltos + 3 `Dat.dat`-only | 225 soltos + 225 `Dat.dat` gameplay |
| `.MSG` registros | 6,221 | 51,757 | 35,176 |
| `.MSG` CJK / high bytes / vazios | 0 / 0 / 0 | 0 / 0 / 0 | 0 / 0 / 0 |
| `.MSG` overflow VWF | 0 (>297 px) | 0 (>600 px) | 0 (>600 px) |
| `.MSG` stubs exclusivos dev | 0 | 0 | 2 (`TEST.MSG`, `TEST1.MSG` em `Dat.dat`) |
| Tabelas `.DAT`/`.ENC` auditadas | 40 `.DAT` | 5 `.ENC` (0 shadow `.DAT`) | 5 pares `.DAT/.ENC` (0 desync) |
| Registros de tabela / CJK / high / vazios / overflow | 1,220 / 0 / 0 / 0 / 0 | 3,221 / 0 / 0 / 0 / 0 | 7,950 / 0 / 0 / 0 / 0 |
| Listas `.LIS`/`.LST` | n/a | `Namelist.lis` solto 116 + `Sys.dat` 116 (0 CJK/high) | `Sys.DAT::NAMELIST.LIS` 97 + `PROMPT.LST` 56 (0 CJK/high) |
| Overrides `.EXE` verificados vs PE | 47/47 (0 CJK/vazios) | 20/20 (0 CJK/vazios) | n/a (`HsjNative.exe` nativo, 0% StarForce) |
| FMVs totais / legendados / mudos / cues | 25 `.MOV` (21 `Movie/` + 4 `Magic/`) / 10 / 15 / 118 | 10 `.Dat` / 7 / 3 / 80 | 12 `.dat` / 9 / 3 / 125 |
| FMV CJK / vazios / overlaps | 0 / 0 / 0 | 0 / 0 / 0 | 0 / 0 / 0 |
| `Bucket A` EN `.SAF`/`.SF2` | 51 `.SAF` | 81 `.SF2` (52 `MenusDir` + 1 solto `men4010` + 27 `ItfDir` + 1 `F-YESNO`) | 68 `.SF2` (31 `menusdir.DAT` + 31 soltos + 5 `Fight/Itf` + 1 `F-YESNO`) |
| Paridade `work/` <-> `Release/` | 1,891 arq / 0 diverg. | 1,951 arq / 0 diverg. | 1,350 arq / 0 diverg. |

- `smzz` `Magic/*.mov` confirmados por `rglob`: `Magic/magic009/M9.mov`, `magic060/M60.mov`, `magic070/M70.mov`, `magic071/M71.mov` (4 arquivos, somando 25 `.MOV`).
- `smzz` `Sm_win2.exe`: 0 strings Big5 de jogador fora das 47 catalogadas (`0x0046A74C/77C/7B2`, `0x0042804A/7AEA` sao bytes de ponteiro/inteiro `a5 64 00 00`).
- `ychjl` `RPG.exe`: 56 strings Big5 extras com xrefs sao logs internos/mensagens de dev (`C_File.cpp`, `Shop.CPP`, `BattleDispose.CPP`, `Fight.cpp`, `0x00468DE0`, `0x00468DF4`).
- `ychjl` `0x00978504` (flag do console de debug): reside em `.data` BSS (zero pelo loader do OS) e tem 9 leituras em `.text` (`0x44a5bc..0x44a9d1`) com 0 escritas — inativo em release.
- `ychjl` `MPMP*.SCI + 0x01`: 369/447 registros contem rotulos CP950 de editor (`新圖001..033`, `0..4`, `001`, `002`); disassembly de `0x00439A91`/`0x0043AD78` provou que `Save*.TSF+0x00` copia `0x46B368` (`客棧房間`, ja sobrescrito por `exe_inn_room`), nao `MPMP*.SCI`.
- `ychjl` `NewGame.TSF` (67,721 B): original continha CJK em `title@0x00` (`夏侯儀房間`) e slots `0..8` (`0xBC00 + i*848 + 0x0C`); corrigido via overlay `work/ychjl/game/en/multimedia/save/NewGame.TSF` (0 CJK).
- `hsj` `NewGame.TSF` (122,633 B): mantem template legado CP950 (`客棧房間` e slots `1..7`), mas `HsjNative.exe` resolve nomes por `Api.enc` (`charId=6` = `Yin Qianyang`) e agora sanitiza fallbacks/titulos nao-ASCII.

## 2. Achados de texturas fora do Bucket A e correcoes aplicadas

- Metodo: pranchas de contato em `work/_audit_sheets/` (removidas apos auditoria ou ignoradas no git) inspecionadas por subagentes `flash` (`read_file` isolado, zero imagem na sessao mestre).
- `ychjl` — 9 `.SF2` de UI em chines esquecidos fora do Bucket A (72 -> 81):
  - `MenusDir.DAT::MEN7001.SF2` (`f1` 153x181 `諸能/攻擊/護禦/命中/閃避` -> `Stats/ATK/DEF/HIT/EVA`): estava listado por engano em `BUCKET_B_MENUS_STEMS` sem override `hd/sf2_en/`; movido para Bucket A hibrido (`tools/ychjl/classify_assets.py`, `tools/ychjl/localize_bucket_a_sf2.py`), criado `work/ychjl/game/hd/sf2_en/menusdir/men7001/{f000,f001}.png` (4x 768x768), `hd/bucket_b_manifest.json` atualizado (`B=69`, `hybrid_zh=9`, `hybrid_en=9`, `men7001_en_crc=0xAAC33DCD`).
  - `MenusDir.DAT::MEN8008.SF2` (`f1` 149x75 `讀取中。。。` -> `Loading...`, emblema da serpente preservado).
  - `ItfDir.DAT::ITF0021.SF2`, `ITF021.SF2` (`f1/f2` `法寶` -> `Items`).
  - `ItfDir.DAT::ITF0022.SF2`, `ITF022.SF2` (`f1/f2` `絕學` -> `Skills`).
  - `ItfDir.DAT::ITF0024.SF2`, `ITF024.SF2` (`f1/f2` `退卻` -> `Flee`).
  - `ItfDir.DAT::ITF0400.SF2` (`f1` 241x315 `位階/命/氣/歷練` -> `Level/HP/MP/EXP`, barras vermelha/verde intactas a partir de `x=145`).
- `ychjl` `MEN9300.SF2` + `hd/sf2_en/menusdir/men9300/f000.png`: removidos residuos vermelhos/brancos de `y=10..45, x=115..525` (`men9300_en_crc=0x352AEF24`); revisao visual full-width confirmou 0 clipping e 0 residuos.
- `hsj` — 1 `.SF2` em chines esquecido fora do Bucket A (66 -> 68 com espelho solto):
  - `menusdir.DAT::MEN_8008.SF2` + solto `Multimedia/menus/men_8008.SF2` (640x480, 62 frames, 48,611 B): substituido bloco direito `寰神結/天地劫外章` por `HUAN SHEN JIE / TIANDI JIE GAIDEN [TJ]` com fade-in proporcional ao original; copyright EN inferior esquerdo preservado verbatim (`tools/hsj/classify_assets.py`, `tools/hsj/localize_bucket_a_sf2.py`).
- `smzz` fora do Bucket A: apenas selos/runas misticas (Bagua `FI_PRO.SAF`, `Mag_misc.saf` `元`, `Sp002l/r.saf` `封`, `Sp007l/r.saf` `元`); `GAMEOVER/p082.png` 4x EN revisado visualmente — marcas vermelhas sao petalas/arte da borda, nao restos de `敗陣`.
- Observacoes visuais conhecidas (nao bloqueantes):
  - `ychjl` `men4014/f057.png` mantem kanji diegetico na capa do livro (`煉金初要`) e `men4013/f028.png` mantem selo `雷`.
  - `hsj` `men_9300`/`men_9304` usam texto EN rotacionado 90° em colunas verticais; ha manchas sutis de preenchimento atras de `HUAN SHEN JIE`.
- QA visual final: `fixed_check.png` + `men9300_and_gameover_check.png` aprovados (`PASS`) por subagente `flash`.

## 3. Correcoes de runtime e progressao (`hsj`, `runtime/hsj/`)

- `eve_vm.h`, `eve_vm.cpp`:
  - Adicionado contexto `m_callerScript`/`m_callerMsg` (`retain_caller_context`, `active_script`, `active_msg`) limpo em `reset()`, `start_group()`, `stop()`.
  - Corrigido `0x3A` (`change_map`): nao chama mais `stop()`; preserva `EveVmState::Running` para executar instrucoes pos-`0x3A` (670/670 ocorrencias nos 230 `.EVE` de `Dat.dat` tem instrucoes apos `0x3A`).
  - Corrigido `0xA4`: polaridade alterada de `>=` para `>` estrito (provado por `MP0108.EVE grp[20]`).
  - Auditoria de saltos nos 230 `.EVE`: 0/3,157 destinos fora de faixa (todos sao indices de instrucao, nao byte offsets); todos os 9 usos de `0x04` em `MP0903.EVE grp 20..28` seguem `(8, target_idx)`.
- `field_map.h`, `field_map.cpp`: adicionado `find_touch_portal_group(int maxDistPx = 40) const` para portais `kind == 4`.
- `field_scene.h`, `field_scene.cpp`:
  - `load_map_and_scripts(..., bool resetVm = true)` inicia `group[0]` somente quando possui opcode diferente de `0x00`/`0x35` (evita bloquear `VK_ESCAPE` no frame 0 em mapas com stub `[0x35, 0x00]`, como todos os 230 base + 11 patch 1.06E).
  - Loop `mapChain < 8` em `step_tick_25hz()` retem caller `.EVE/.MSG` atraves de `0x3A` e continua executando instrucoes pos-`0x3A` no novo mapa.
  - Adicionada histerese `m_lastTouchedPortalGroup` (56 px disarm / 40 px trigger) impedindo bounce-loop entre `mp0309` e `mp0302`.
- `game_tables.cpp`, `camp_menu.h`, `camp_menu.cpp`:
  - `actor_display_name` sanitiza fallbacks com bytes `>= 0x80` para `"Hero #<id+1>"`.
  - `CampMenu` grava rotulos EN amigaveis (`mp0309` -> `Tianxuan Chamber`, etc.), sanitiza titulos CP950 legados em `refresh_save_slots_from_disk`, e expoe `refresh_save_slots_from_disk` e `save_slots()`.
  - Bonus de equipamento (`Ail2Item` em `effective_stats`) confirmado ativo em `CampMenu::render` e `BattleScene::start_encounter`.
- `tests/hsj_runtime_tests.cpp`: adicionado `test_forensic_audit_progression_portals_opcodes_and_saves()` cobrindo `0x3A` caller continuation, portal `kind==4` + histerese, `0xA4` `>` e sanitizacao de nomes/saves.

## 4. `Release/` empacotado (`py -3 tools/build_release.py --verify-smoke`)

| Jogo | Arquivos | Tamanho | Hardlinks / Copies | StarForce | Smoke 1080p |
| :--- | ---: | ---: | ---: | :--- | :--- |
| `smzz` (`1 - Tiandi Jie - Shenmo Zhizun Zhuan (1999)`) | 4,163 | 1,337.6 MB | 642 / 3,521 | `False` | `True` |
| `ychjl` (`2 - Tiandi Jie Prequel - Youcheng Huanjian Lu (2001)`) | 3,327 | 4,589.9 MB | 1,941 / 1,386 | `False` | `True` |
| `hsj` (`3 - Tiandi Jie Gaiden - Huan Shen Jie (2002)`) | 2,244 | 3,945.4 MB | 1,386 / 858 | `False` | `True` |

- `build_release.py --verify-smoke` concluiu em 14.41 s (nota: primeira execucao em paralelo com testes pesados de disco sofreu timeout em `ychjl` por contencao; reexecucao isolada e smoke direto de 2.68 s passaram com `rc=0`).
- Smoke headless direto de startup: `ychjl_title` (`rc=0`, 0.67 s, 3 PNGs), `hsj_title` (`rc=0`, 0.52 s), `hsj_field mp0309` (`rc=0`, 0.57 s), `smzz_start` (`rc=0`, 3.55 s, 5 PNGs, `WM_CLOSE` limpo).

## 5. Build e testes verdes (medido)

- `cmake --build runtime/hsj/build --config Release --parallel`: 0 erros, 0 warnings; `HsjNative.exe` (2,463,232 B) e `ddraw.dll` (1,953,792 B) copiados para `work/hsj/game/Exe/`.
- `hsj_runtime_tests.exe`: 11/11 suites PASS (0 falhas).
- `smzz_runtime_tests.exe`: 16/16 suites PASS (0 falhas).
- `ychjl_runtime_tests.exe`: PASS.
- `tools/audit_trilogy_l10n.py`: reforcado apos `/analise` com falha em overflow VWF / `font_widths.json` ausente, sentinela `-1` em `.MSG`/`.LIS` corrompidos, validacao de comprimento antes de `zip()`, paridade/CJK/vazios em `hsj` `Dat.dat::MP*.MSG`, `max_bytes` em `hsj` `.DAT/.ENC`, mirror de `.SF2` soltos em `hsj`, paridade SHA-256 (`en/`, `hd/`, binarios de runtime + arquivos extras obsoletos) e escrita atomica de `--out-json`.
- `tools/hsj/test_hsj_sf2_and_fmv.py`, `tools/hsj/test_hsj_bucket_a_and_hd.py`, `tools/ychjl/test_bucket_a_and_fmv.py`, `tools/ychjl/test_hd_pack.py`: contagens atualizadas para os novos Buckets (`hsj`: `A=68`, `C=6057`, `frames=538`, `menus=31`; `ychjl`: `A=81`, `B=69`, `hybrid=9`), aguardando execucao em ambiente com `numpy`.
- `field_scene.cpp`: removido `start_group(0)` duplicado no `init()` (agora apenas despacha `step_tick_25hz()` se `m_vm.is_busy()`, mantendo o loop `mapChain`).
- `tests/hsj_runtime_tests.cpp`: scope guard RAII para `tmpRoot` e comentario de `group[0]` corrigido.
- `tools/test_audit_trilogy_l10n.py`: 6/6 OK (+ sentinela `-1` em binarios corrompidos).
- `tools/test_build_release.py`: 3/3 OK.
- `tools/ychjl/test_ychjl_pipeline.py`, `tools/hsj/test_hsj_pipeline.py`, `tools/hsj/test_hsj_qa_harness.py`, `tools/hsj/test_hsj_native_formats.py`: 39/39 OK (somados aos 6 de `audit` = 45/45 OK).

## 6. Nao verificado / limites conhecidos

- 10 modulos de teste Python falham na importacao por ausencia de `numpy` no `py -3` do host (nao alterado): `tools/hsj/test_hsj_bucket_a_and_hd.py`, `tools/hsj/test_hsj_sf2_and_fmv.py`, `tools/smzz/test_smzz_phase4b.py`, `tools/smzz/test_smzz_qa_harness.py`, `tools/smzz/test_smzz_saf_codec.py`, `tools/smzz/test_smzz_text_pipeline.py`, `tools/ychjl/test_bucket_a_and_fmv.py`, `tools/ychjl/test_hd_pack.py`, `tools/ychjl/test_sf2_codec.py`, `tools/ychjl/test_ychjl_qa_harness.py`.
- `tools/{ychjl,hsj}/localize_bucket_a_sf2.py` foram atualizados para refletir 81/68 Bucket-A, mas nao foram reexecutados ponta a ponta neste ambiente sem `numpy` (os binarios live em `work/<slug>/game/en/` e `hd/sf2_en/` foram gerados e validados visualmente via script stdlib+`PIL` puro; `ITF0021..024` `frame_count=3` e `MEN_8008` `frame_count=62` verificados via stdlib).
- Playthrough humano completo em tempo real do inicio ao fim dos 3 jogos nao foi executado (validacao feita por testes unitarios/integracao, disassembly, auditoria binaria, pranchas visuais e smoke headless).
