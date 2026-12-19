# `ychjl` — Codec `.SF2`, Auditoria Bucket A/B/C, Widescreen `16:9` e Subtítulos Bink FMV

Finalidade: especificação binária do formato `.SF2` (`SF2\x05`), manifesto determinístico Bucket A/B/C dos `348` containers VFS `.DAT`, mapa de disassembly de widescreen `16:9` (`856×480` + pillarbox `4:3` automático) em `RPG.exe` e auditoria dos `10` vídeos Bink (`1.Dat..10.Dat`).
Estado atual: Fases 2B e 4A implementadas e validadas (`1.366/1.366` `.SF2` SHA-256 byte-idênticos, `8.335` assets visuais classificados com `0` violações de Bucket C, `25` patch sites widescreen verificados em `RPG.exe`, `ddraw.dll` Win32 Release `/W4` `0` warnings, `ychjl_runtime_tests` + `test_sf2_codec` 100% verdes, smokes FMV e Title verdes no `agy-vision`).
Próximo passo: Fase 5 concluída em `docs/ychjl_qa_report.md` (`72` gráficos Bucket A localizados, `86` `.SF2` + `355` `.JPG` Bucket B catalogados com deduplicação SHA-256, `80` cues de legenda em `7` FMVs).
Referências: `docs/ychjl.md`, `docs/ychjl_runtime.md`, `tools/ychjl/sf2_codec.py`, `tools/ychjl/classify_assets.py`, `tools/ychjl/fmv_subtitles.py`, `runtime/ychjl/src/widescreen_patch.{h,cpp}`, `runtime/ychjl/src/fmv_subtitles.{h,cpp}`.

---

## 1. Formato Binário `.SF2` (`SF2\x05`) e Codec Loss-less (`tools/ychjl/sf2_codec.py`)

Disassembly em `RPG.exe` (`CRC32 0x96F835A0`): loader `CSF2::Load` (`0x004070D0..0x00407360`, `0x00428CB0..0x00428E6B`), conversor `RGB555 -> RGB565` in-place (`0x0044CD7B`), zlib `uncompress` (`0x0044EAD0`), blitters RLE (`0x0044BAA4..0x0044DAA0`).

### Cabeçalho fixo (`0x0000..0x42BC`, `17.084 B`)
| Offset | Tipo | Campo | Notas medidas |
| :--- | :--- | :--- | :--- |
| `0x0000` | `4 B` | `magic` | `SF2\x05` (`0x53 0x46 0x32 0x05`); `9` stubs legados em `.DAT` usam `SAF\x05` (intocáveis, Bucket C). |
| `0x0004` | `3 B` | `flags_pad` | Preservados integralmente no round-trip. |
| `0x0007` | `u16` | `tile_w` | `64`, `48` ou `256` px. |
| `0x0009` | `u16` | `tile_h` | `48` px. |
| `0x000B` | `u8` | `compression` | `0x6F` (`'o'`) = zlib em `+0x42C4` com `u32 uncompressed_total` duplicado em `+0x42BC` e `+0x42C0`; `0x00` = corpo cru em `+0x42BC`. |
| `0x000C` | `u32, u32` | `canvas_w, canvas_h` | Dimensão lógica do sprite/UI (alguns placeholders vazios têm `0×0`). |
| `0x0014` | `u16, u32, u32` | `anim_count, anim_off, anim_size` | Tabela de animações (`16 B`/item + sequências de frames). |
| `0x001E` | `u16, u32, u32` | `frame_count, frame_off, frame_size` | Tabela de frames: cada frame traz bbox, grid de tiles (`u16 tile_idx`, `0xFFFF` = vazio) e metadados. |
| `0x0028` | `u16, u32, u32` | `tile_count, tile_off, tile_size` | Tabela de offsets + payloads RLE de tiles **RGB555** (`u16` LE). |
| `0x0032` | `u16, u32, u32` | `sound_count, sound_off, sound_size` | Metadados/índices de áudio vinculados a frames (preservados 1:1). |

### Codificação RLE de Tiles (`RGB555`, `0x0044BAA4..0x0044DAA0`)
| Byte de controle `op` | Contagem `n = (op & 0x3F) + 1` | Semântica |
| :--- | :--- | :--- |
| `0x40..0x7F` | `1..64` pixels | Skip transparente (sem payload). |
| `0x80..0xBF` | `1..64` pixels | Literal run (`n` palavras `u16` RGB555). |
| `0xC0..0xFF` | `1..64` pixels | Solid RLE repeat (`1` palavra `u16` RGB555 repetida `n` vezes). |

- `RPG.exe` converte cada palavra RGB555 dos runs `0x80..0xFF` para RGB565 na carga via `0x0044CD7B` quando `ddpf.dwGBitMask == 0x07E0`.
- Validação exaustiva em ativos reais (`Sys.dat`, `MenusDir.DAT`, `ItfDir.DAT`, `BakDir.DAT`, `EffDir.DAT`, `FlrDir.DAT`, `Map/mp0101.DAT`, `Map/mp0102a.DAT`):
  - **`1.366 / 1.366`** `parse_sf2_bytes -> pack_sf2_bytes` com **SHA-256 100% byte-idêntico**;
  - **`1.366 / 1.366`** corpo descomprimido reconstruído byte-idêntico (`0` falhas);
  - **`60 / 60`** ciclos `decode_sf2_frame_rgba -> encode_sf2_frame_rgba -> pack -> decode` pixel-idênticos.
- Suíte de regressão rápida (`tools/ychjl/test_sf2_codec.py`): valida continuamente `5` `.DAT`s reais (`>=400` `.SF2` SHA-256 + `15` ciclos RGBA), invariantes sintéticos e exclusão Bucket C em `< 5 s`.

---

## 2. Classificação Estrita Bucket A / B / C (`tools/ychjl/classify_assets.py`)

Varredura completa sobre `work/ychjl/game/`: **`348` VFS `.DAT`s + arquivos soltos = `8.335` ativos visuais** (`assert_bucket_c_exclusions`: **`0` violações**).

| Bucket | Política | Total | Subcategorias medidas |
| :--- | :--- | ---: | :--- |
| **Bucket A** (`UI_TEXT_ZH`) | Redesenho / localização `ZH -> EN` via `sf2_codec.py` | **72** | `MenusDir.DAT` (`50`, incl. `MEN0001`, `MEN0003`/`MEN0009`, numerais `MEN0028..1029`, `MEN9301..9303`) + solto `men4010.SF2` (`1`) = `51`, `ItfDir.DAT` (`20`), `Sys.dat` `F-YESNO.SF2` (`1`). Obs.: `8` itens ilustrados (`MEN0001`, `MEN4010..MEN4014`, `MEN9300`, solto `men4010`) têm flag dupla (`localize_zh_en=True`, `upscale_4x=True`). |
| **Bucket B** (`ART_2D_4X_ELIGIBLE`) | **Único grupo elegível a upscale HD `4×`** (arte 2D ilustrada) | **425** | `Map/*.DAT` backdrops `.JPG` (`355`: `324` únicos SHA-256 + `31` deduplicados; `259 >= 856 px`, até `4480 px`), `Sys.dat` retratos de diálogo `*-2.SF2`/`1-21`/`50-1` (`57`), `ItfDir.DAT` retratos/painéis (`8`), `MenusDir.DAT` arte 2D/retratos (`5`). |
| **Bucket C** (`PIXEL_ART_1X_UNTOUCHABLE`) | **`1×` nativo INTOCÁVEL (`0%` upscale)** | **7.838** | `Map/*.DAT` sprites/props `.SF2` (`4.832`), combate sprites/FX em `Att/Def/Eff/End/Hit/Lup/Mag/Mis/Mov/Red/Sho/Stn/Use/WekDir.DAT` (`2.326`), **`BakDir.DAT` animações de recuo em combate (`190` — NÃO são fundos!)**, `FlrDir.DAT` arenas (`174`), stubs vazios/`SAF\x05` (`98`), `ItfDir` chrome/barras (`72`), `Fight/*` soltos (`68`), `MenusDir` chrome/ícones (`49`), `Sys.dat` sprites `1..8.SF2`/cursores (`21`), fallback seguro (`8`). |

- Auditoria visual + OCR determinístico (`agy-vision` PaddleOCR v4 `onnx_full`): confirmados todos os `72` gráficos Bucket A (ex.: `MEN0001` `LV`, `MEN0003`/`MEN0009` abas de Camp, `MEN0005` `確定使用`, `MEN9301..9303` botões de título, `F-YESNO` `是/否`).
- Invariante de código (`assert_bucket_c_exclusions` + `test_sf2_codec.py`): bloqueia qualquer `upscale_4x=True` em `FORBIDDEN_BUCKET_C_DATS` (`16` `.DAT`s de combate incl. `BakDir.DAT` e `FlrDir.DAT`), qualquer `.SF2` sob `Map/` e qualquer stub `SAF\x05`.

---

## 3. Widescreen `16:9` Não-Esticado (`856×480`) + Pillarbox `4:3` Automático (`runtime/ychjl/src/widescreen_patch.{h,cpp}`)

Disassembly de `C_DDW_PRO`, `CMap`, `CMapBg`, `CSF2`, `CFont24` e `cam_update` em `RPG.exe` (`0x0040153C..0x0044E677`):
- `DDDes.Sci` (`0x0040153C..0x0040157F`) define `marginX=64`, `marginY=48`, `screenW=640`, `screenH=480`.
- `C_DDW_PRO::AllocOffscreen` (`0x00405960`), `Present` (`0x00406330`), `CMapBg::Draw` (`0x004069F4`), `CSF2::Draw` (`0x004075E0`/`0x00407AC0`), `CFont24` (`0x00402C70`/`0x00402EE0`) e `CMenuOrFight` (`0x00439942`) leem `mode->width` dinamicamente — **não há buffer estático fixo bloqueante para o backbuffer principal**.
- Largura widescreen escolhida: **`856×480`** (`856/480 = 1.7833`, múltiplo de `8 px` para alinhamento de pitch 16-bit, `bufW = 856 + 2×64 = 984 = 0x3D8`, `x2 = 64 + 856 = 920 = 0x398`). Dos `354` `.JPG` de mapa, `323` são `> 640 px` e **`259` são `>= 856 px`**.

### `25` Patch Sites Transacionais Verificados em `RPG.exe` (`CRC32 0x96F835A0`)
| Grupo | Quant. | RVAs reais (`ImageBase 0x00400000`, `widescreen_patch.cpp`) | Transformação |
| :--- | ---: | :--- | :--- |
| `DDDes.Sci` `mode->width` | 1 | `0x0000155D` (`11 B`) | `mov dword ptr [ecx+4], 856 (0x358)` |
| Snapshots menu/tela (`bufW`) | 3 | `0x00003843`, `0x0000D49B`, `0x0004AA4F` | `push 0x300 (768)` -> `push 0x3D8 (984)` (cópia de destino permanece `640×480`, sem overflow) |
| Camadas de paralaxe (`bufW`) | 4 | `0x000068E3`, `0x00006922`, `0x00006983`, `0x000069C5` | `push 0x300 (768)` -> `push 0x3D8 (984)` *(limitação conhecida: `dstX2=704` em `0x000068C7`/`0x00006962` e wrap `640` em `0x00006916` mantêm nuvens de paralaxe limitadas às colunas `0..639` sem repetir sobre `640..855`)* |
| Fade/tint/flash (`bufW`) | 6 | `0x00006E11`, `0x00006E4F`, `0x00006E82`, `0x00006E9A`, `0x00007047`, `0x00007071` | `push 0x300 (768)` -> `push 0x3D8 (984)` |
| Limite direito fade/flash (`x2`) | 5 | `0x00006E02`, `0x00006E40`, `0x00006E68`, `0x00007038`, `0x00007062` | `push 0x2C0 (704)` -> `push 0x398 (920)` |
| Cull horizontal de NPC/prop | 1 | `0x0000A802` | `add ecx, 0x280` -> `0x358` (`856`) |
| Deadzone horizontal da câmera | 4 | `0x0004B381`, `0x0004B38D`, `0x0004B3B2`, `0x0004B3BE` | `[256..384]` -> `[364..492]` (centrado em `428 ± 64`) |
| Clamp X seguro para mapas estreitos | 1 | `0x0004B415` (`45 B`) | Inverte ordem do clamp (`<= mapMaxX - viewW` primeiro, `>= mapMinX` depois) para mapas `< 856 px` nunca gerarem coordenadas negativas |

### Detector de Cena em Tempo Real (`detect_active_scene_geometry`)
Inspeciona sob SEH:
- `0x0046F390` (`CBinkPlayer*`, `+0x0A` `isPlaying`) + hook `_BinkOpen`/`_BinkClose`
- `0x008B01F0` (`CMenu*`, não-nulo em menus/combate)
- `0x0089F81E` (`uint8` flag modal UI/menu/FMV)
- `0x0089F804` (`CMap*`, `+0x219` `m_suspended` verificado em `0x0040B053` / setado em `0x0040B0A1`)
- `0x00978524..0x0097852C` (`int32 mapMinX`, `mapMaxX`)

Modos de saída (`D3D11Presenter`, PAR `1:1` rigoroso, zero estiramento):
1. **Mapa largo (`>= 856 px`)** sem FMV/menu/`m_suspended` -> `Widescreen_856` (`856×480` -> `1920×1080` cheio).
2. **Mapa intermediário (`641..855 px`)** -> `NarrowMap` (recortado à largura par do mapa, centralizado com PAR `1:1`).
3. **FMV, Tela de Título, Menus, Combate ou mapas `<= 640 px`** -> `Fixed43_640` (recorte `640×480` -> **pillarbox `4:3` exato `1440×1080` em `1920×1080`**, bordas `240 px` 100% `#000000ff`).

---

## 4. Auditoria dos `10` Vídeos Bink (`multimedia/Mov/1.Dat..10.Dat`) e Engine de Legendas

Contrato binário em `RPG.exe` (`0x00401BA0..0x00401D2D`): struct `BINK` expõe `Frames` em `HBINK + 0x08` e `FrameNum` (1-based) em `HBINK + 0x0C`. Hooks IAT em `_BinkOpen@8`, `_BinkClose@4`, `_BinkDoFrame@4`, `_BinkCopyToBuffer@28` sincronizam o frame exato e alimentam o pass de legenda RGBA8 em alta resolução (`1440×216` / `1440×302`, contorno + tarja opcional `mask_bottom_bar`) no `D3D11Presenter`, carregando `..\en\ychjl_fmv_subtitles.json`.

| Arquivo | Res. | Frames | FPS | Duração | Áudio | Texto ZH? | `mask_bottom_bar` | Conteúdo auditado |
| :--- | :---: | ---: | ---: | ---: | :---: | :---: | :---: | :--- |
| `1.Dat` | `640×480` | `5.731` | `30.00` | `191.0 s` | `44.1 kHz 2ch` | **SIM** | `false` | Splash `漢堂國際資訊` + abertura CG ruínas/Xiahou Yi |
| `2.Dat` | `640×480` | `361` | `30.00` | `12.0 s` | `44.1 kHz 2ch` | **SIM** | `false` | Medalhão serpentes gêmeas + título `幽城幻劍錄` |
| `3.Dat` | `640×480` | `1.650` | `30.00` | `55.0 s` | `22.05 kHz 2ch` | **SIM** | `false` | Sonho de prólogo (`「……我為何來到這裡？」`) |
| `4.Dat` | `640×480` | `245` | `30.00` | `8.2 s` | `44.1 kHz 2ch` | Não | `false` | Vórtice escuro revelando cidadela flutuante |
| `5.Dat` | `640×480` | `1.690` | `30.00` | `56.3 s` | `44.1 kHz 2ch` | Não | `false` | Tempestade de areia / ruínas / cavaleiro |
| `6.Dat` | `640×480` | `320` | `30.00` | `10.7 s` | `22.05 kHz 2ch` | Não | `false` | Feixe vertical de luz nas nuvens |
| `7.Dat` | `640×480` | `3.600` | `30.00` | `120.0 s` | `44.1 kHz 2ch` | **SIM** | **`true`** | Clímax Xiahou Yi vs Bingli (legendas ZH queimadas no letterbox inferior) |
| `8.Dat` | `640×480` | `3.600` | `30.00` | `120.0 s` | `44.1 kHz 2ch` | **SIM** | **`true`** | Final alternativo (legendas ZH queimadas no letterbox inferior) |
| `9.Dat` | `640×480` | `3.024` | `30.00` | `100.8 s` | `44.1 kHz 2ch` | **SIM** | `false` | Créditos finais + epílogo no deserto |
| `10.Dat` | `640×480` | `102` | `23.98` | `4.3 s` | `44.1 kHz 2ch` | **SIM** | `false` | Game Over caligrafia vermelha (`敗陣`) |

---

## 5. Resultados de Testes e Smokes Headless

- Python (`python -m unittest tools.ychjl.test_sf2_codec -v`): **`6/6` OK** (round-trip SHA-256 em `.SF2` reais, encode/decode RGBA com deduplicação de tiles, invariantes de exclusão 100% Bucket C, validação/exportação de `ychjl_fmv_subtitles.json`).
- C++ (`cmake --build runtime/ychjl/build --config Release --parallel` + `ychjl_runtime_tests.exe`): **`0` erros, `0` warnings `/W4`**, **`ALL PASSED`** (incl. verificação dos `25` patch sites no `RPG.exe` real em disco, clamp de câmera em mapas estreitos, seleção `Fixed43_640`/`Widescreen_856`/`NarrowMap`, parser/lookup e rasterização de legendas Bink).
- Smoke FMV (`RPG.exe --headless --crt=off --qa-dump ... --qa-dump-every 4 --qa-exit-after-dumps 4`):
  - `exitCode=0`, widescreen `856×480` aplicado, `1.DAT` detectado com recorte automático `640×480` (`1440×1080` em `1920×1080`, barras laterais `240 px` = `0` max), legenda EN `"Dynasty International Information Co., Ltd."` renderizada ao vivo e confirmada por `av_check_l10n` (`L10N_EXPECTED_TEXT_MISMATCH` `passed=true`), `av_check_dump --profile visual`: **`passed=true`**, `delta_black=0.000`, `delta_white=0.000`.
- Smoke Title (`RPG.exe --headless --crt=off --qa-skip-intro --qa-dump ...`):
  - `exitCode=0`, `CMap::m_suspended` / `uiOverlay` detectado automaticamente (`mode=0 crop=640x480`), coordenadas do cursor idênticas ao baseline `widescreen=0` (`x=818..896, y=369..434`), `av_check_dump --profile visual`: **`passed=true`**, `delta_black=0.000`, `delta_white=0.000`.
