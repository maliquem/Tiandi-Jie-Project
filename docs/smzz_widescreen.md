# Mapa x86 Widescreen Real `428×200` — `Sm_win2.exe` (`smzz`, 1999)
Blueprint de disassembly para a **Fase 2B** (expansao real de viewport `320×200` -> `428×200` PAR `1:1.2` = `16:9` nativo sem esticar).
Estado atual: medido sobre `work/smzz/game/Sm_win2.exe` (`446,464 B`, PE32 `0x014C`, MSVC 6.0, EP `0x00451FD0`).
Proximo passo (Fase 2B): aplicar patch em `CApp`/`CCanvas`/`CDib16` e validar cenas de mapa (`CMap`/`CLayerManager`) vs telas fixas 4:3 (`CBinkPlayer`/`CTitleSystem`/`CCampProcessor`) (secao 5).

## 1. Descoberta-chave da engine (`CCanvas` + `CMap` ja sao dinamicos)
- `CCanvas::Init` (`0x00405230`) calcula a largura alocada automaticamente a partir de `visW` (`[ecx+0x10]`) com margem de guarda de 1 tile (`30 px` = `0x1E` esq/dir, `24 px` = `0x18` topo/base):
  - Formula medida (`0x00405256..0x004052C6`): `tileCols = ceil(visW / 30)`, `allocW = (tileCols + 2) * 30`, `tileRows = ceil(visH / 24)`, `allocH = (tileRows + 2) * 24`.
  - Original `320×200`: `tileCols = 11`, `allocW = 390`, `tileRows = 9`, `allocH = 264`, area visivel `[30..349, 24..223]` (`0x1E..0x15D`, `0x18..0xDF`).
  - Alvo Fase 2B `428×200` (`0x1AC × 0xC8`): `tileCols = 15`, `allocW = 510`, `tileRows = 9`, `allocH = 264`, area visivel `[30..457, 24..223]` (`0x1E..0x1C9`, `0x18..0xDF`).
- `CMap::DrawFlat` (`0x0042DF70`, especificamente `0x0042E035..0x0042E06E`) e `CLayerManager::Draw` (`0x004212F4..0x00421328`) **ja leem `CCanvas->visWidth` (`[ecx+0x10]`) e `CCanvas->bufWidth` (`[ecx+0x08]`) dinamicamente** para calcular `numVisibleCols = (visWidth - subtileOffX) / 30 + 1`.
- Isso permite widescreen 16:9 real nos mapas taticos (`CStageSystem`) e RPG (`CRpgSystem`) sem esticar pixel art.

## 2. Layouts de structs medidos (`Sm_win2.exe`)
| Classe | Tamanho | Instancia global / dono | Offsets criticos |
| :--- | ---: | :--- | :--- |
| `CApp` | `0x28C` | `[0x0058F38C]` | `+0x04 HWND`, `+0x26C bWindowed`, `+0x270 audioMode`, `+0x274 bReady`, `+0x275 bShowFps`, `+0x276 bRegOk`, `+0x278 CFileArchive*`, `+0x27C CFont*`, `+0x280 CCanvas*`, `+0x284 CDib16*`, `+0x288 CGameSystem*` |
| `CCanvas` | `0x5DC` | `CApp+0x280` | `+0x00 bTilePadded`, `+0x04 numBuffers (2)`, `+0x08 bufWidth (390->510)`, `+0x0C bufHeight (264)`, `+0x10 visWidth (320->428)`, `+0x14 visHeight (200)`, `+0x18 rowBytes`, `+0x1C frameBytes`, `+0x20 pAllocBase`, `+0x24 curBufIdx`, `+0x28 pFrontBuf`, `+0x2C bUseBackBuf`, `+0x2D bVisible`, `+0x2E bFade`, `+0x30..0x38 fadeRGB`, `+0x3C sinTable[360]` |
| `CDib16` | `0x14` | `CApp+0x284` | `+0x00 LPBITMAPINFOHEADER`, `+0x04 void* pBits (bottom-up RGB555)`, `+0x08 width (320->428)`, `+0x0C height (200)`, `+0x10 pitch4Aligned (640->856)` |
| `CMap` | — | `CLayerManager+0x2C` | `+0x04 mapHdr* (+7=colsW, +9=rowsH)`, `+0x10 wrapMode`, `+0x14 camX`, `+0x18 camY`, `+0x1C wrapX`, `+0x20 wrapY` |
| `CMapView` (minimapa) | — | popup de mapa | `+0x30 dstX`, `+0x34 dstY`, `+0x38 pBuf`, `+0x3C scrollX`, `+0x40 scrollY`, `+0x44 mapW (clamp 0xA2=162)`, `+0x48 mapH (clamp 0x6F=111)`, `+0x68 boxW`, `+0x6C boxH` |
| `CFightTheater` | — | batalha animada | `+0x1B8..0x1C8` sprite/dim esq, `+0x1EC leftX (0x1E)`, `+0x1F0 leftY (0xE0-h)`, `+0x1F4..0x204` sprite/dim dir, `+0x228 rightX (0x15E-w)`, `+0x22C rightY (0x18)` |
| `CBinkPlayer` | — | cutscene Bink | `+0x08 prevFlag`, `+0x0C savedCanvasVis`, `+0x18 HBINK` (`[0x0058F394]`), `+0x1C HBINKBUFFER` (`[0x0058F398]`, nativo `320×200`) |
| `CMessage` | `>=0x10C` | dialogo `.MSG` | `+0x00 pRaw`, `+0x04 pTable`, `+0x08 count`, `+0x0C curIdx`, `+0x1C pEntries`, `+0x20 pStrings` |
| `CCampProcessor` | — | tela de acampamento | `+0x10 state (0..9)`, `+0x14 bBusy`, `+0x1D bSubMode`, `+0x48 CSaf* bg`, `+0x4C CCampMenu*` |

## 3. Pontos exatos de patch em `Sm_win2.exe` (`320 -> 428`)
Constantes: `320 = 0x140 -> 428 = 0x1AC`, `319 = 0x13F -> 427 = 0x1AB`, `349 = 0x15D (30+319) -> 457 = 0x1C9 (30+427)`, `350 = 0x15E (30+320) -> 458 = 0x1CA (30+428)`. Guard band horizontal (`0x1E = 30`) e altura (`0xC8 = 200`, `0xDF = 223`, `0xE0 = 224`) permanecem inalterados.

| Classe / Funcao | VA (`Sm_win2.exe`) | Instrucao atual | Papel | Acao Fase 2B |
| :--- | :--- | :--- | :--- | :--- |
| `CApp::Init` | `0x00402FBF` | `push 140h` | `CCanvas::Init(1, 2, 320, 200)` | `140h -> 1ACh` (`428`) |
| `CApp::Init` | `0x0040300A` | `push 140h` | `DirectDrawInit(hwnd, 320, 200, 16)` (modo fullscreen) | `140h -> 1ACh` (se aplicavel) |
| `CApp::OnPaint` | `0x004033DE` | `push 140h` | `CDib16::Create(320, 200)` | `140h -> 1ACh` (`428`) |
| `CApp::OnPaint` | `0x00403425` | `push 15Dh` | `CDib16::BlitFromCanvas` `srcRight = 30+319` | `15Dh -> 1C9h` (`457`) |
| `CApp::OnPaint` | `0x00403466` | `mov [esp+18h], 13Fh` | `srcRect.right = 319` para `StretchDIBits` | `13Fh -> 1ABh` (`427`) |
| `CApp::OnPresentDD` | `0x0040359E` / `0x004035B2` | `push 13Fh` / `push 140h` | Blit DirectDraw (`Swordman.exe` / fullscreen) | `13Fh -> 1ABh`, `140h -> 1ACh` |
| `CCanvas::ApplyFade` | `0x0040542F` | `push 15Dh` | Fade fullscreen `[0x1E..0x15D, 0x18..0xDF]` | `15Dh -> 1C9h` (`457`) |
| `CDib16::Create` | `0x00405BD0..0x00405C6B` | dinamico (`[esp+14h]`) | Aloca `pitch = ((w*2+3)&~3)` (`856 B` para `428`) | Nenhum patch necessario |
| `CMap::DrawFlat` | `0x0042DF70..0x0042E080` | le `[CCanvas+0x10]` | Loop de tiles usa `visWidth` dinamicamente | Nenhum patch necessario |
| `CLayerManager::Draw` | `0x004212F4..0x00421328` | le `[CCanvas+0x10]` | Clamping de objetos no mapa usa `visWidth` | Verificar clamp maximo da camera (`CStageSystem`/`CRpgSystem`) |
| `WinMain` (windowed) | `0x004502FA` / `0x0045031C` | `sub eax, 140h` / `add ecx, 280h` | Janela `640×400` (`Sm_win2`); `ddraw.dll` ja substitui em `CreateWindowExA` | Nao requer patch no `.exe` |

## 4. Cenas fixas 4:3 e centralizacao UI (`offset X = +54 px`)
Ao expandir o canvas para `428×200`, artes/cenas fixas `320×200` precisam de deslocamento horizontal `+54 px` (`(428 - 320) / 2`) ou sinalizacao de modo `320×200` ao presenter D3D11 (que centraliza automaticamente em `1440×1080` / `2880×2160` sem esticar).

| Modulo | VAs medidos (`140h` / `13Fh` / `15Dh` / `15Eh`) | Comportamento medido | Estrategia Fase 2B |
| :--- | :--- | :--- | :--- |
| `CCampProcessor` (`Ccamppro.cpp`) | `0x00404545` (`push 15Dh` fade) | Fundo `Camp/Image/*.saf` e `320×200` fixo | Centralizar `+54 px` ou alternar buffer ativo para `320×200` |
| `CFightTheater` (`cfigthe.cpp`) | `0x00410485` (`mov ecx, 15Eh`), `0x0040AE6A`, `0x0040C1D3..0x0040C4A8`, `0x0040E7C7..0x004100CC`, `0x004119D7..0x004119E6` | Arena de combate animada usa fundos `320×200` e ancora atacante/defensor em `0x1E` e `0x15E-w` | Manter `320×200` centralizado (ou preencher laterais com fundo de batalha estendido) |
| `CBinkPlayer` (`Cbinpla.cpp`) | `0x00403A5B..0x00403AB5` | `BinkBufferOpen` + `BinkBufferBlit` renderiza videos Bink `320×200` direto no HWND | Interceptar `BinkCopyToBuffer` na Fase 2B para rotear videos pelo presenter D3D11 4:3 centralizado |
| `CTitleSystem` (`Ctitsys.cpp`) | `0x0044DA16`, `0x0044DB76`, `0x0044DCDA`, `0x0044E341`, `0x0044E3F0` | Telas de titulo/logo `320×200` (`Title.saf`) + fade `0x15D` | Centralizar em `320×200` (4:3 limpo) |
| `CMessageBox` / `CMessage` | `0x0042FF30`, `0x00431247`, `0x00434A6B`, `0x00435A44`, `0x00437C02` | Centraliza caixa de texto usando `(320 - boxW)/2 + 30` | Atualizar `140h -> 1ACh` nos calculos de centralizacao HUD ou manter ancorado em `+54` |
| `CMapView` (minimapa) | `0x0042ECD0..0x0042F130` (`0xA2=162`, `0x6F=111`) | Janela popup do minimapa (`162×111`) | Centralizar deslocando `[esi+0x30]` em `+54 px` |
| `CMan*` / `CSaf` fades | `0x00414F98`, `0x00416960`, `0x0041B9B4..0x0041BE5B`, `0x00422643`, `0x00427CCF..0x00428288`, `0x0043D7FA`, `0x0043F7D0` | Centralizacao de popups/fades (`(320 - w)/2 + 30`, fade `0x15D`) | Revisar os 60 sitios catalogados pelo script `work/smzz/_diag/find_map_camera.py` |

## 5. Checklist de execucao da Fase 2B
1. Implementar patch dinamico em memoria dentro de `runtime/smzz/` (ativavel por `widescreen=1` em `smzz_runtime.ini`, com verificacao de bytes antes de gravar).
2. Expandir `CApp::Init` (`0x00402FBF`), `CApp::OnPaint` (`0x004033DE`, `0x00403425`, `0x00403466`) e `CCanvas::ApplyFade` (`0x0040542F`) para `428×200` quando em cenas de mapa (`CStageSystem`/`CRpgSystem`), e reportar `320×200` em cenas fixas (`CTitleSystem`/`CCampProcessor`/`CFightTheater`/`CBinkPlayer`) para o presenter D3D11 aplicar 4:3 centralizado automaticamente.
3. Mapear e ajustar o clamp de scroll maximo da camera do mapa (`mapPixelW - visWidth`) em `CStageSystem`/`CRpgSystem` para mapas menores que `428 px` (centralizacao limpa sem lixo fora do mapa).
4. Validar com `--qa-dump` + `agy-vision` em mapa tatico, mapa RPG, batalha, acampamento e cutscene Bink.
