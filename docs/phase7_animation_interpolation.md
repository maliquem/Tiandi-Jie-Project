# Fase 7 — Interpolacao e Fluidez de Animacoes (`25 Hz -> 60 Hz`)
Documenta o diagnostico de cadencia `25,0 Hz` (`40 ms`) e a interpolacao sub-pixel + temporal pre-CRT na trilogia Tiandi Jie (`smzz`, `ychjl`, `hsj`).
Estado atual: **Fase 7 (`7.1..7.4`) IMPLEMENTADA nos 3 jogos (`smzz`, `ychjl`, `hsj`)**, `1.0x` velocidade logica preservada e `0%` upscale Bucket C.
Proximo passo: validacao pos-edicao (`smzz_runtime_tests.exe`, `ychjl_runtime_tests.exe`, `hsj_runtime_tests.exe`, `tools/build_release.py --verify-smoke`, `tools/audit_trilogy_l10n.py`, `agy-vision`).

## 7.1 Diagnostico de Cadencia (`25,0 Hz` / `40 ms` -> `60 Hz+`)
- Os 3 motores originais avançam logica e deslocamento a `25,0 Hz` (`40 ms/tick`) enquanto monitores modernos operam a `60 Hz+` (`~16,67 ms`), gerando repeticao irregular `2-3-2-3` VSync (*judder* / *choppy*).
- **`smzz` (`Sm_win2.exe` 1999):** engine 16-bit GDI `StretchDIBits` (`CLayerManager` + `CProc` a `40 ms`). Camada principal de mapa guarda `camX` em `layer+0x0C` e `camY` em `layer+0x10` (`CLayerManager_DrawFlat` `0x004212C0`), e `kRvaProcTable` (`0x0018B490`) expoe classes modais (`CMessageBox`, `CMlevPro`, `CMisBri`, `CMapView`, `CTitleSystem`, `CCampProcessor`, `CGoPro`, `CShoPro`, `CSfMan`, `CStaTit`) e `CBinkPlayer`.
- **`ychjl` (`exe/RPG.exe` 2001):** engine DirectDraw4 a `40 ms`. Globais estaticos em `.data`: `kRvaActiveMapPtr` (`0x0049F804`), `camX` (`0x00578514`, VA `0x00978514`), `camY` (`0x00578518`, VA `0x00978518`), `kRvaMenuMgrPtr` (`0x004B01F0`), `kRvaUiOverlayFlag` (`0x0049F81E`) e `kRvaBinkPlayerPtr` (`0x0006F390`).
- **`hsj` (`HsjNative.exe` 2002):** motor C++20/D3D11 nativo reescrito com acumulador fixo `25,0 Hz` (`kTickMs = 40.0`) separado de `render(double alpha)` a `60 Hz+`.

## 7.2 Interpolacao Sub-Pixel de Movimento, Camera e Entidades
- **`hsj` (`runtime/hsj/`):** interpolacao nativa no loop `update(25 Hz) / render(60 Hz+)` para camera (`scrollX/Y`), entidades, batalha, cursor e subframes `.SF2`, com protecao de corte de cena (`sceneCut`), teleporte e pos-pass temporal GPU pre-`CRT-Lottes`.
- **`smzz` (`runtime/smzz/`) e `ychjl` (`runtime/ychjl/`):**
  - Telemetria SEH por frame via `FrameMotionMeta` (`query_active_motion_meta` em `smzz` com tracker por draw de `Hook_{CMessageBox,CMlevPro,CMisBri,CMapView}_Draw`; `query_ychjl_motion_meta` em `ychjl`).
  - Pre-pass GPU dedicada `PSInterpMain` em `1x` nativo (`m_interpTex`, `srcW x srcH`) antes de `compose_hd_quads` e `PSMain` (`CRT-Lottes`), evitando multiplicar custo por ~26 taps/pixel na GPU/WARP.
  - Em `PSInterpMain`, `SampleMotionTemporalSrgbPoint` / `SampleMotionTemporalSrgbLinear` busca candidatos `1x` em `-uCamDelta` e offsets locais (`±2, ±4 px` em `smzz`; `±3, ±6 px` em `ychjl`) por SAD bidirecional em centros de texel `1x` `(floor(p * res) + 0.5) / res` (`bestErr < 0.09`). Pixel art e sprites caminham em sub-passos a `60 Hz` mantendo nitidez `1x` integral (`0%` blur/upscale Bucket C).
  - Em `ychjl`, quads `4x` Bucket B de cenario (`HdQuadDraw::isBackdrop == true` em `hd_texture_pack.cpp`) aplicam o mesmo deslocamento `-(int)floor((1.0 - alpha) * (-dCam) + 0.5)` na composicao HD para alinhar `0,0 px` com a camada `1x`.

## 7.3 Pacing Temporal `.SAF`/`.SF2`, Controles `.ini` / CLI e Hotkey `F8`
- **Fallback temporal com protecao de texto/UI:** quando nao ha vetor de movimento coerente (pose `.SAF`/`.SF2` in-place ou FMV), `diff0` em `[0.004, 0.32]` faz `lerp(prev, curr, alpha)`; pixels identicos (`diff0 < 0.004`) ou bordas de alto contraste / fonte VWF (`diff0 > 0.32`) saem direto em `curr0` (`0` ghosting em dialogo).
- **Travamento instantaneo (Snap `alpha = 1.0` / `prev = curr`):** dispara automaticamente quando `motionInterp == false`, mudanca de resolucao, `compute_coarse_luma_diff > 0.14f` (corte/flash), transicao `isFmv`, abertura de UI (`uiOverlayActive && !prev.uiOverlayActive`) ou salto de camera `|dCamX| + |dCamY| > 48` (`smzz`) / `> 64` (`ychjl`).
- **Controles padronizados nos 3 jogos:**
  - `.ini` (`smzz_runtime.ini`, `ychjl_runtime.ini`, `hsj_runtime.ini`): `motion_interp=1` (padrao ativo).
  - Hotkey em runtime: `F8` alterna `motion_interp` ao vivo em `Hook_WndProc` / loop nativo com registro no log.
  - CLI: `--motion-interp=0|1`, `--no-motion-interp` e `--qa-interp-alpha=<0.0..1.0>` para captura deterministica em `alpha=0.5`.

## 7.4 Invariantes e Verificacao
- **Invariante 1 (`1.0x` velocidade logica):** nenhum contador de tick, IA, script ou audio altera cadencia de `25,0 Hz` (`40 ms`, EMA `[0.030s, 0.075s]` apenas para estimar fase visual `alpha`).
- **Invariante 2 (`0%` upscale Bucket C):** todo movimento/blend ocorre no buffer `1x` com amostragem em centro de texel `1x`, antes de `compose_hd_quads` e `CRT-Lottes`; artes ilustradas `4x` (Bucket B) preservam nitidez total.
- **Suites e pacotes validados:** `smzz_runtime_tests.exe`, `ychjl_runtime_tests.exe`, `hsj_runtime_tests.exe`, `tools/build_release.py --verify-smoke` (`Release/1..3` com `motion_interp=1` e `crt_mode=lottes`), `tools/audit_trilogy_l10n.py`, e `agy-vision` (`av_check_dump`) + inspecao visual em `1920x1080` `CRT-Lottes` com `--qa-interp-alpha=0.5`.
