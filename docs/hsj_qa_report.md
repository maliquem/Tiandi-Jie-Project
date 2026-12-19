# Relatorio QA Fase N5 e Certificacao Win11 — `hsj` (`天地劫外傳：寰神結`, 2002 `v1.06E`)

Conferencia visual multi-tela `--headless --qa-dump` (`1920x1080`) de `HsjNative.exe`, gates deterministicos `agy-vision` + `gametrans` e fechamento Win11 100% da trilogia Tiandi Jie.
Estado atual: **Fase N5 concluida** — `hsj` (2002 `v1.06E`) certificado localmente em `work/hsj/game/Exe/HsjNative.exe` (`0` erros / `0` warnings `-Wall -Wextra`, `hsj_runtime_tests.exe` `ALL PASSED`, `23/23` testes Python stdlib OK, `16/16` capturas `1920x1080` + `.rqabuf` nas `6` familias visuais + `2/2` presets CRT, `18/18` `av_check_dump` verdes, `insert_prepare` `8.205/8.205` linhas `0` bloqueantes, e **`0` vazamentos CJK reais em runtime**).
Proximo passo: trilogia `smzz` (1999) + `ychjl` (2001) + `hsj` (2002 `v1.06E`) **100% concluida e certificada em Windows 11**.

## 1. Gates Deterministicos (medido em 2026-12-19)

| Gate / Suite | Comando / Ferramenta | Resultado | Observacoes |
| :--- | :--- | :--- | :--- |
| Build Win32 x86 C++20/D3D11 | `cmake --build runtime/hsj/build --parallel` | **PASS (`0` erros, `0` warnings `-Wall -Wextra`)** | `HsjNative.exe` (`2.449.408 B`) + `ddraw.dll` (`1.953.792 B`) + `hsj_runtime.ini` (`1.476 B`) em `work/hsj/game/Exe/` |
| Testes C++ Runtime | `runtime/hsj/build/hsj_runtime_tests.exe` | **PASS (`ALL PASSED`, `0` falhas)** | `10` blocos (`BinaryVerify` StarForce, `PixelMath`, No-CD/`Dynasty`/`en/`, `125` cues FMV, HD `4x` + tiles `MP0701`/`MB1309`, `D3D11Presenter` + `RQABUF01`, Fases `N1..N4`) |
| Testes Python Toolchain (stdlib) | `py -3 -m unittest tools/hsj/test_hsj_native_formats.py tools/hsj/test_hsj_pipeline.py tools/hsj/test_hsj_qa_harness.py -v` | **23/23 PASS (`0` falhas)** | `test_hsj_native_formats` (`2`), `test_hsj_pipeline` (`16`), `test_hsj_qa_harness` (`5` stdlib puro); somado as `42/42` suites Fase 4B |
| Pack HD `4x` Bucket B (`ZH+EN`) | `work/hsj/game/hd/bucket_b_manifest.json` | **PASS (`0` vazamentos Bucket C)** | `69` `.SF2` (`57` B + `6` hibridos `ZH` + `6` hibridos `EN` em `hd/sf2_en/`) + `231` `.JPG` (`196` unicos SHA-256, tiles `<=2048 px`); `6.059` Bucket C `1x` intocados |
| `gametrans::insert_prepare` | `traducao/hsj` (`target_lang="en"`) | **PASS (`gate_passed: true`, `0` bloqueantes)** | `373/373` cenas (`8.205/8.205` linhas), `0` missing, `0` overflows, `0` glifos faltantes |
| `gametrans::insert_qa_vision` (`plan`) | `traducao/hsj/.gametrans/vision/qa_ledger.redb` | **PASS (`24` checkpoints `top_expansion`)** | Vinculado a `HsjNative.exe` BLAKE3 `80a7e9ded8641fb20fa0da7ebca59fe4877c943ac4bc9de34c06627dcf104366` |
| `agy-vision` `av_check_dump` (`profile="visual"`) | `16` cenas + `2` CRT (`_crt_aperture_grille`, `_crt_slot_mask`) | **18/18 PASS (`0` falhas)** | `failed_rules=[]` em todas; `delta_black <= 0.006`, `delta_white <= 0.006` |
| `agy-vision` `av_check_l10n` (`zh -> en`) + Inspeção Visual | Todas as `16` capturas `1920x1080` + pranchas `2x2` (`flash`) | **PASS (`0` vazamentos CJK reais, `0` overflow)** | `16/16` verdes em `L10N_BOX_OVERFLOW_CLIP`, `L10N_LINE_OVERLAP_EMPTY`, `L10N_EXPECTED_TEXT_MISMATCH`; `05_title_4x_en` `7/7` regras verdes |

## 2. Cobertura das 6 Familias Visuais (`1920x1080` Headless)

Manifesto completo: `work/hsj/_diag/qa_phase5_full/captures_manifest.json` (`16` capturas `.png` + `_final.rqabuf` + `_native_1x.rqabuf` + `2` smokes CRT `aperture_grille` / `slot_mask`, geradas por `tools/hsj/qa_harness.py` sob `--headless --lang=en --hd-2d=1 --widescreen=1 --qa-dump --qa-exit-after-dumps=1`, zero janela visivel, zero audio e **0% execucao de `Rpg.exe` / `protect.dll`**) e resumo em `work/hsj/_diag/qa_phase5_full/qa_audit_summary.json`.

| Familia | Capturas (`1920x1080`) | Geometria Medida (`RQABUF01` + `PNG`) | Veredito Visual |
| :--- | :--- | :--- | :--- |
| 1. FMVs Bink + Legendas EN (`125` cues / `9/12` filmes) | `01_fmv_1dat`, `02_fmv_6dat`, `03_fmv_11dat`, `04_fmv_12dat_credits` | `4:3` pillarbox (`640x480 -> 1440x1080`, `L=0, R=0`) e `12.dat` (`640x400 -> 1440x900`, `L=0, R=0`) | **PASS** — `1.dat` e `12.dat` sem stretch; `6.dat` e `11.dat` com tarja opaca `mask_bottom_bar=true` cobrindo 100% do CJK queimado + legenda EN nitida |
| 2. Titulo & Load (`4x` EN, `MEN_9300..9304`) | `05_title_4x_en`, `06_load_men9304_4x_en` | `4:3` pillarbox (`640x480 -> 1440x1080`, `L=0, R=0`) | **PASS** — `MEN_9300 4x` EN + placas verticais `MEN_9301..9303`; `MEN_9304 4x` EN com `Save01.TSF` sintetico (`Slot 01 - Wuxin Inn`) |
| 3. Campo Widescreen `16:9` + Quarto `< 856 px` | `07_field_ws_856_4x` (`mp0101`), `08_field_narrow_mp0104` (`mp0104`) | `07`: **`16:9` (`856x480 -> 1920x1080`, `L=81.8, R=50.9`)**; `08`: `640x480` centralizado (`L=0, R=0`) | **PASS** — `mp0101` (`3840x2160`) edge-to-edge com tiles `4x` e sprites `1x`; `mp0104` (`640x480 < 856 px`) centralizado sem stretch (`mp0309` mede `896x672` e e coberto em `09`) |
| 4. Dialogo VWF + Busto `4x` (`Sys.DAT::*-2.SF2`) | `09_dialogue_bust_4x_en` | `16:9` (`856x480 -> 1920x1080`, `L=74.4, R=32.8`) | **PASS** — `F-TALK`/`F-NAME` `1x`, busto `4x`, `font20.fnt` VWF EN e plaqueta `"Ying Fengren"` centralizada em `100x23 px` (`y=445`) |
| 5. Camp Menus, Cinco Almas, Alquimia e Loja | `10_camp_status_4x_en`, `11_camp_items_4x_en`, `12_camp_souls_en`, `13_camp_alchemy_en`, `14_shop_en` | `4:3` pillarbox (`640x480 -> 1440x1080`, `L=0, R=0`) | **PASS** — Status com cartao solido + busto `4x`; Items com `[WPN] Thunderlight Edge` integral; Cinco Almas (`MEN_6B01..6B05` `1x`); Alquimia (`Refinet`/`Refinek`); Loja `#1` (`Shopitem` EN) |
| 6. Combate Semi-Tempo-Real ATB & Victory | `15_battle_cmd_en`, `16_battle_victory_4x_en` | `4:3` pillarbox (`640x480 -> 1440x1080`, `L=0, R=0`) | **PASS** — Arena `Fight/flr/*.SF2` `1x`, sprites `*dir.DAT` `1x`, HUD `itf_0025/0053` `1x`, `itf_0012` `4x` e painel `itf_0210` `4x` + XP/recompensas EN |
| Smokes CRT Headless | `_crt_aperture_grille`, `_crt_slot_mask` | `4:3` pillarbox (`1920x1080`, `mean=147.3` vs `167.4` off) | **PASS** — `av_check_dump` `passed=true` em ambos os presets (`F9` alterna ao vivo) |

## 3. Resumo Arquitetural (`HsjNative.exe`, Fases N1..N5) e Correcoes Fase N5

- **Fases N1..N4 (`runtime/hsj/src/native/` + `runtime/hsj/native_main.cpp`):** executavel Win32 C++20/D3D11 autonomo (`HsjNative.exe`) sobre os `243` VFS `.DAT` e overlay `en/` + `hd/` (`0%` `Rpg.exe`, `0%` `protect.dll` StarForce `v3.03.017`): `Vfs`, `Sf2Sprite` (`Bucket B 4x` com oclusao `1x`, `0%` nos `6.059` Bucket C), `VwfFont` (`font20`/`sfont20`/`Font24`), `BinkPlayer` (`1..12.dat` + `hsj_fmv_subtitles.json`), `BassAudio` (mudo em `--headless`), `CampaignState` (`Save/*.TSF` `122.633 B`, `NAMELIST.LIS`, `PROMPT.LST`), `FieldMap` (`856x480` widescreen + tiles `.JPG 4x <=2048 px`), `DialogueBox` (`F-TALK`/`F-NAME`/`F-YESNO` + bustos `4x`), `EveVm` (`74` opcodes), `GameTables` (`public/*` XOR `i % 255`), `CampMenu` (Status/Items/Five Souls/Alchemy/Journal/Save/Shop) e `BattleScene` (ATB `4:3` + `Enemy_ai` + `Ail2.equipClass`).
- **Correcoes aplicadas na Fase N5 a partir da inspecao visual (`runtime/hsj/src/native/`):**
  - `dialogue_box.cpp`: centralizado o nome do falante dentro da janela util real de pergaminho de `F-NAME.SF2` (`100x23 px`, `tabX = hudX + 499` / `hudX + 42`, `y = 445`), eliminando toque na borda verde inferior/direita em `09_dialogue_bust_4x_en`.
  - `camp_menu.cpp`: cartao de informacoes inferior do Status (`20, 274, 186, 152`) tornado solido (`fill_rect_16`) para evitar vazamento do logo `MEN_0001` atras de `Copper`; painel esquerdo de `Items` ampliado (`376 -> 398 px`, espaco duplo reduzido para simples) e hitboxes sincronizados, exibindo `[WPN] Thunderlight Edge` sem truncamento.
  - `tools/hsj/qa_harness.py` + `tools/hsj/test_hsj_qa_harness.py`: harness 100% Python stdlib (`struct`/`zlib`/`json`/`subprocess`/`os.replace`) validando `PNG IHDR`, pixels `PNG`, `RQABUF01` (`L=0,R=0` vs `L>5,R>5`), `manifest.json` e backup/restauracao atomica de `Save01.TSF` com encerramento exclusivo por PID filho.

## 4. Notas Nao Bloqueantes

- Heuristica geometrica de `av_check_l10n` (sem `PP-OCRv4` ONNX instalado nesta estacao) sinaliza componentes densos de arte/cenario pintado, molduras esculpidas e glifos estreitos (`5x18`, `7x14`); a inspecao visual independente em `1920x1080` confirmou `0` vazamentos CJK reais na UI/dialogos/menus/combate (apenas textos diegeticos de mapa como `藥`/`華陀再世`, selo da espada em `11.dat` e caligrafia original do fluxo Bink em `1.dat`/`12.dat` acompanhados de legenda EN).
- As placas verticais do menu de titulo (`MEN_9300..9303`) mantem orientacao vertical fiel ao slot original `21x109 px` da Fase 4B.
- Backdrops `.JPG` do pacote HD usam o conjunto `starter` (`14` mapas gerados em `4x`, incl. `mp0101`, `mp0104`, `mp0309`, `mp0701`, `mp1309`; `231/231` catalogados no manifesto).

## 5. Checklist de Fechamento Local Win11 (`work/hsj/game/`)

- Execucao nativa Win11 No-CD sem ISO montada nem troca de System Locale: **`work/hsj/game/Exe/HsjNative.exe`** (`hsj_runtime.ini`, zero `Rpg.exe`, zero `protect.dll`).
- Overlay `en/` nao-destrutivo: `225/225` `.MSG` + `Dat.dat`, `Sys.DAT` (`F-YESNO` + `NAMELIST.LIS` `97` + `PROMPT.LST` `56`), `30` menus + `5` `Fight/Itf/*.SF2`, `5` pares `Public/*.DAT/.ENC`, `125` cues EN em `9/12` FMVs Bink, `Font20/sfont20/Font24` VWF.
- Overlay `4x` HD estrito em `hd/` + `hd/sf2_en/`: `69` `.SF2` + `231` `.JPG` (`<= 2048 px`), `0` dos `6.059` ativos Bucket C tocados.
- Widescreen real `856x480 -> 1920x1080` em mapas largos (`>= 856 px`), centralizacao limpa em quartos `< 856 px` (`mp0104`), `4:3` pillarbox `1440x1080` (e `1440x900` em `12.dat`), `60 Hz` D3D11 + shaders CRT (`F9` / `F11`).
