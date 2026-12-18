# Relatório QA Fase 5 e Fechamento Win11 — `smzz` (`天地劫：神魔至尊傳`, 1999)
Conferência visual multi-tela `--headless --qa-dump`, gate determinístico `gametrans` + `agy-vision`, e correções finais Win11 x86.
Estado atual: **Fase 5 concluída** — `smzz` (1999) certificado localmente em `work/smzz/game/` (`18/18` C++ + `34/34` Python OK, `0` erros / `0` warnings `/W4`, `0` erros bloqueantes em `insert_prepare`, `20` capturas `1920×1080` verificadas nas `7` famílias visuais).
Próximo passo: iniciar **Fase 1 de `ychjl`** (`天地劫序傳：幽城幻劍錄`, 2001) conforme `docs/PLANO.md` e `docs/ROTEIRO_EXECUCAO.md`.

## 1. Gates Determinísticos (medido em 2026-12-18)
| Gate / Suíte | Comando / Ferramenta | Resultado | Observações |
| :--- | :--- | :--- | :--- |
| Build Win32 x86 Release | `cmake --build build/smzz --config Release` | **PASS (`0` erros, `0` warnings `/W4`)** | Instalado em `work/smzz/game/ddraw.dll` |
| Testes C++ Runtime | `build/smzz/Release/smzz_runtime_tests.exe` | **18/18 PASS (`0` falhas)** | Inclui CLI Fase 5, `CBinkPlayer` ocioso, `41` sítios WS + `6` VWF/CChaTur + `47` `.EXE` + `6` HD2D |
| Testes Python Toolchain | `python -m unittest discover -s tools/smzz -p "test_*.py" -v` | **34/34 PASS (`0` falhas)** | `11` texto + `11` SAF + `7` Fase 4B + `5` `test_smzz_qa_harness.py` |
| `gametrans::insert_prepare` | `traducao/smzz` (`target_lang=en`) | **PASS (`gate_passed: true`, `0` bloqueantes)** | `5.294/5.294` linhas (`178/178` cenas), `0` overflows, `0` glifos faltantes |
| `agy-vision` OCR / Plano | `insert_qa_vision(action="ocr_status"|"plan")` | **PRONTO (`onnx_full` PaddleOCR v4)** | `12` checkpoints em `traducao/smzz/.gametrans/vision/qa_ledger.redb` (`ddraw.dll` BLAKE3 `c8a3583a25ce...`) |
| `agy-vision` `av_check_l10n` (`1×` SAF + `1080p`) | `Title`, `TANM_00`, `Cha_tur` Ally/Enemy, `Man_bri`, `MIS_BRI`, `Movie_09`, `GAMEOVER` | **PASS (`7/7` verdes em `Title`/`TANM_00`/`Cha_tur` Ally; `0` vazamentos CJK em todas)** | OCR exato `1.0` em `"Yue'er..."` (`Movie_09`) e `"DEFEAT"` (`GAMEOVER`); ver notas heurísticas na Seção 4 |

## 2. Cobertura das 7 Famílias Visuais (`1920×1080` Headless)
Manifesto completo: `work/smzz/_diag/qa_phase5_full/captures_manifest.json` (`20` capturas geradas por `tools/smzz/qa_harness.py` sob `--headless --lang=en --hd-2d=1 --crt=0`, zero janela visível e zero áudio).

| Família | Capturas (`1920×1080`) | Modo | Veredito Visual (Inspeção Independente) |
| :--- | :--- | :--- | :--- |
| 1. FMVs + Legendas EN | `01_fmv_title`, `02_fmv_movie00`, `03_fmv_movie09` | 4:3 pillarbox | **PASS** — `Title`/`Movie_00` limpos; `Movie_09` sem macroblocos (seed buffer `Hook_BinkOpen`->`Hook_BinkBufferOpen`) e tarja opaca `0.72..1.00` (`alpha=255`) ocultando `100%` do CJK queimado + legenda EN nítida |
| 2. Title `4×` + Menu VWF | `04_title_4x` | 4:3 pillarbox | **PASS** — `Title.saf 4×` EN + menu `1×` VWF (`Start/Load/Continue/Quit`) centralizado sem oclusão nem CJK |
| 3. Cartão Capítulo + Briefing | `05a_tanm_00`, `06e_mis_bri` | 4:3 (`TANM_00`) / 16:9 (`CMisBri`) | **PASS** — `TANM_00.SAF` (`ACT 0 / Lone Path`) nítido; `CMisBri` (`MIS_BRI.SAF` `TRN 010`, `Victory Conditions`, `Defeat Conditions`) sem overflow nem CJK |
| 4. Diálogo + Retrato `4×` HD | `05b_dialogue_face_4x`, `05c_dialogue_face_4x_2` | 16:9 widescreen | **PASS** — `CMessageBox` VWF (`<= 184 px`, `4` linhas) + retratos `Face/*.SAF 4×` nítidos, Z-order limpo, `0` CJK |
| 5. Batalha Widescreen `16:9` + Turno Decimal `>= 11` | `06a_battle_widescreen`, `06b_man_pro_4x`, `06c_map_view_4x`, `06d_battle_menu`, `06f_enemy_phase_t10`, `06g_ally_phase_t11` | 16:9 edge-to-edge | **PASS** — mapa `428×200 -> 1920×1080` real, sprites/tiles `1×` sharp-pixel, `Man_bri` (`HP/MP/MV 23+0`), `MAN_PRO`/`MAN_FACE 4×`, `MAP_VIE 4×`, banners `ENEMY PHASE T. 1 0` e `ALLY PHASE T. 1 1` (decimal `>= 11` validado ao vivo) |
| 6. Load, Camp `4×`, Alchemy & Shop `4×`/`1×` | `07a_load_slots`, `07b_camp_4x`, `07c_camp_alchemy`, `08a_shop_4x`, `08b_shop_1x_npc` | 4:3 pillarbox | **PASS** — `Load` (`Act 1: Fateful Ties`), `camp01.saf 4×` + menu EN, Alchemy (`Select` `<= 8` chars sem corte nem `'S'` vazado), `Shop05.saf 4×` + NPCs `1×`, `Shop08.saf` (Bucket C) NPC estritamente `1×` sharp-pixel + lista `.DAT` `Herbs` traduzida |
| 7. Game Over `4×` | `09_gameover_4x` | 4:3 pillarbox | **PASS** — `GAMEOVER.SAF` `DEFEAT 4×` + pétalas/respingos carmesim disparado organicamente em turno `>= 100` (`0x0044A152`), placa restaurada via frequency-split sem emendas verticais nem invasão de bordas |

## 3. Correções Aplicadas a Partir do QA da Fase 5
- `runtime/smzz/src/widescreen_patch.cpp::detect_scene_seh`: corrigido bloqueio em `4:3` causado por `CBinkPlayer` ocioso (`state [+0x10] == -1`) e handles Bink residuais após pular FMVs de abertura; batalha e cutscenes voltaram a renderizar em `428×200 -> 1920×1080` 16:9 real.
- `runtime/smzz/src/hooks.cpp`: janela `--headless` `WS_POPUP` com área cliente exata `1920×1080`, validação contra path traversal em `--qa-movie`, e seek determinístico com seed buffer (`Hook_BinkOpen` -> `Hook_BinkBufferOpen`) eliminando blocos pretos estáticos em `Movie_09.mov`.
- `runtime/smzz/src/d3d11_presenter.cpp`: `maskBottomBar=true` ampliado para `topFrac=0.72` / `barFrac=0.28` com `bgAlpha=255` opaco, ocultando `100%` da legenda ZH queimada em `Movie_09.mov`.
- `runtime/smzz/src/config.cpp`: suporte a valores entre aspas e flags `--crt`, `--qa-dump-every`, `--qa-dump-max`, `--qa-movie`, `--qa-movie-frame`.
- `tools/smzz/localize_saf.py` + `tools/smzz/upscale_bucket_b.py`: rótulo `"MV"` em `en/Misc/Man_bri.saf` deslocado `2 px` à esquerda (`(9,15,23,29) -> (7,15,21,29)`) eliminando aperto sobre `MV 23+0`; reconstrução frequency-split (`heal_gameover_plaque`) em `GAMEOVER.SAF` `1×`/`4×` preservando bordas (`y=25..171`) e grão de pergaminho sem emendas nem pétalas duplicadas.
- `tools/smzz/exe_strings.py` + `traducao/smzz/extracted/scenes/exe/Sm_win2_strings.json`: orçamento de `exe_ui_select_item` / `exe_ui_preview` travado em `48 px` (`<= 8` ASCII) respeitando o `shr` sem sinal em `0x00413897` / `0x00413E6A` (`"Select Item"` -> `"Select"`, eliminando corte à esquerda e `'S'` sobrando em Alchemy).
- `tools/smzz/qa_harness.py` + `tools/smzz/test_smzz_qa_harness.py`: harness multi-tela determinístico com backup/restauração atômica de `GAMEDATA.GCF`/`GD00.GSF`, encerramento exclusivo por PID filho, captura de `TANM_00`, `CMisBri`, `ENEMY PHASE T. 1 0` / `ALLY PHASE T. 1 1`, `Shop05 4×` / `Shop08 1×` e `GAMEOVER 4×` + `5` testes unitários.

## 4. Notas e Limitações Conhecidas (Não Bloqueantes)
- `av_check_l10n` usa `cell_h=12` (escala nativa `320×200`) e heurística de bloco sólido em componentes isolados (`7×8` pontos de reticências em `"Yue'er..."`, pétalas `11×12` em `GAMEOVER.SAF`, rebites `5×11` de moldura em `MIS_BRI`/`Cha_tur` Enemy, ou fundo ilustrado semi-transparente); PaddleOCR v4 ONNX (`onnx_full`) + conferência visual independente confirmaram `0` vazamentos CJK e `0` overflows em todas as `20` capturas.
- Itens compostos de `Item_dat.dat` sob limite fixo binário de `<= 10` bytes (ex.: `SkyIncense`) mantêm grafia compacta conforme `docs/smzz_localization.md`.
- Os `12` checkpoints automáticos de `qa_ledger.redb` incluem falas de capítulos tardios (`Stage03..29`) cuja captura ao vivo exigiria saves avançados; todas as `5.294/5.294` linhas já passaram `100%` no gate determinístico `insert_prepare` (`0` erros, `0` overflows).

## 5. Checklist de Fechamento Local Win11 (`work/smzz/game/`)
- Execução No-CD sem ISO montada nem mudança de System Locale global (`ddraw.dll` + `smzz_runtime.ini`).
- Overlay `work/smzz/game/en/` não-destrutivo (`80/80 .MSG`, `40/40 .DAT`, `51/51 .SAF` Bucket A, `47/47` `.EXE`, `118` legendas em `10` `.MOV`).
- Overlay `4×` HD estrito em `work/smzz/game/hd/` + `en/hd/` (`92/92` Bucket B, `0` Bucket C / `0` mapas tocados).
- Widescreen real `428×200 -> 1920×1080 / 3840×2160` + `4:3` pillarbox limpo + `60 Hz` D3D11 + presets CRT (`F9` / `F11`).
