# Mapa x86 Widescreen Real `428×200` — `Sm_win2.exe` (`smzz`, 1999)
Implementacao e mapa de disassembly verificado byte-a-byte da **Fase 2B** (widescreen real 16:9 `428×200` PAR `1:1.2` -> `1920×1080` / `3840×2160` sem esticar, com centralizacao 4:3 limpa em telas fixas e FMVs Bink).
Estado atual: **Fase 2B concluida** em `runtime/smzz/src/widescreen_patch.{h,cpp}` + `hooks.cpp`, validada contra `work/smzz/game/Sm_win2.exe` (`446,464 B`, PE32 `0x014C`, MSVC 6.0, `ImageBase = 0x00400000`, EP `0x00451FD0`).
Proximo passo: Fase 3 de `smzz` — parsers/repackers de texto (`tools/smzz/`), fonte/word-wrap ingles e localizacao `ZH -> EN` via `gametrans`.

## 1. Arquitetura medida da engine (`CCanvas` + `CMap` dinamicos)
- `CCanvas::Init` (`0x00405230`) calcula a largura alocada automaticamente a partir de `visWidth` (`[ecx+0x10]`) com guard band de 1 tile (`30 px = 0x1E` esq/dir, `24 px = 0x18` topo/base):
  - Original `320×200`: `tileCols = 11`, `allocW = 390`, `allocH = 264`, area visivel `[30..349, 24..223]`.
  - Fase 2B `428×200` (`0x1AC × 0xC8`): `tileCols = 15`, `allocW = 510`, `allocH = 264`, area visivel `[30..457, 24..223]`.
- `CMap::DrawFlat` (`0x0042DF70`), `CMap::DrawWrap` (`0x0042E210`), `CLayerManager::Draw` (`0x004212F4`) e `CSaf::DrawTile` (`0x0043D171`, `0x0043D1BF`) ja leem `[CCanvas+0x10]` (`visWidth`) dinamicamente.
- `Sm_win2.exe` e 100% dirigido por teclado (`GetKeyState` / `GetAsyncKeyState` / `WM_KEYDOWN`, zero imports de mouse); mesmo assim `Hook_WndProc` e `Hook_GetClientRect` atualizam `g_activeEngineClientW` dinamicamente (`640×400` em 4:3 <-> `856×400` em 16:9).
- Ordem de boot verificada (`WinMain` `0x00450335..0x004503F4`): `AdjustWindowRect` -> `CreateWindowExA` -> `ShowWindow` -> `CApp::CApp` -> `CApp::Init` (`0x00402FBF`). O patcher roda em `Hook_CreateWindowExA` (fora do Loader Lock e antes de `CApp::Init`), verificando 100% dos **41 sitios `.text`** e **5 slots de vtable `.rdata`** antes de qualquer escrita com `VirtualProtect` + `FlushInstructionCache`.

## 2. Deteccao de cena ativa (`0x0058B490`) e mapas estreitos (`< 428 px`)
- Tabela global de processadores em VA `0x0058B490` (`128` slots, stride `0x0C`: `{int32 order, int32 flags, uint32 procPtr}`; ativo quando `order != 0x7FFFFFFF && procPtr != 0`).
- Handles Bink globais em `[0x0058F394]` (`HBINK`) e `[0x0058F398]` (`HBINKBUFFER`): qualquer um != 0 -> `Fixed43_320`.

| Vtable VA | Classe | Regra de deteccao medida | Modo |
| :--- | :--- | :--- | :--- |
| `0x0045B258` | `CBinkPlayer` | Presente na tabela (ou `[0x0058F394]/[0x0058F398] != 0`) | `Fixed43_320` |
| `0x0045B5C8` | `CTitleSystem` | Presente na tabela | `Fixed43_320` |
| `0x0045B278` | `CCampProcessor` | Presente na tabela | `Fixed43_320` |
| `0x0045B37C` | `CGoPro` (Game Over) | Presente na tabela | `Fixed43_320` |
| `0x0045B51C` | `CShoPro` (Shop) | Presente na tabela | `Fixed43_320` |
| `0x0045B50C` | `CSfMan` (Save/Load) | Presente na tabela | `Fixed43_320` |
| `0x0045B598` | `CStaTit` (Stage Title) | `*(int32*)(proc + 0x0C)` em `1..3` | `Fixed43_320` |
| `0x0045B2FC` | `CFightTheater` (Battle) | `*(uint8*)(proc + 0x08) == 1` (`0x0040FE93`; permanece registrado no stage inteiro) | `Fixed43_320` |
| `0x0045B3CC` | `CLayerManager` | `*(uint8*)(proc + 0x10) != 0`; camada primaria visivel (`hidden[+0x44] != 1` e `flagIdx[+0x1C] == -1 || g_App->gameState->flags[flagIdx] != 0`, `kind[+0x08] == 0`, prefere `id[+0x00] == 1`, fallback para 1a camada de mapa visivel) em `layers = *(proc+0x18)` (stride `0x250`), `map = *(layer+0x2C)`, `colsW = *(int16*)(*(map+0x04)+7)` | `Widescreen428` se `mapPixelW > 320`, senao `Fixed43_320` |

- Em modo `Fixed43_320`, telas fixas desenham no bloco esquerdo `[0..319, 0..199]` do `CDib16` (`428×200`, `stride = 856 B`); `Hook_StretchDIBits` extrai `320×200` com `stride = 856 B` e envia ao `D3D11Presenter`, que alterna automaticamente para `1440×1080 @(240,0)` / `2880×2160 @(480,0)` (4:3 pillarboxed limpo).
- Inventario dos **94 mapas `.MPL`** em `work/smzz/game/`: `90/94 >= 450 px`; apenas 4 mapas sao `< 428 px` (todos camadas secundarias em `LAYER_*.DAT`):
  - `Stage\Stage06\Map06-1.MPL` (`300×312`, `10×13`, `L2` em `LAYER_06.DAT` atras de `Map06.mpl` `1020×480`): embora `CMap::DrawFlat` (`0x0042E0CC..0x0042E1CB`) proteja indices negativos preenchendo preto, `CMtraSys::MoveLeft` (`0x004372B0..0x004372FB`) e `CSsCon::GetCamTileX` (`0x004451A0`) calculam `(camX+10)/30` (que daria `-1` com `camX=-64`, passando `x=-1` a `CanWalk`). Por isso, quando visivel como mapa ativo, `Map06-1.MPL` fica em `Fixed43_320` com `camX = -10` (`GetCamTileX == 0`).
  - `Stage\Stage00\map00-3.MPL` (`390×264`), `Stage\Stage04\map04-1.MPL` (`390×336`), `Stage\Stage00\map00-1.MPL` (`420×336`): `clamp_camera_x` centraliza em `-((428 - mapPixelW)/2)` (`-19` e `-4`), mantendo `GetCamTileX = (camX+10)/30 == 0` e margens pretas limpas via `CMap::DrawFlat`.

## 2B. Hooks pre-draw de vtable (`vtable[1]`, `.rdata`) — Zero lag de 1 quadro e zero corte em `Fixed43_320`
Auditado no loop `CProcMgr` (`0x0044D4A0..0x0044D525`): primeiro roda `vtable[0]()` (`Update`) de todos os processadores (onde `CLayerManager::UpdateLayer` `0x0042110C` copia `layer+0x0C -> map+0x14`), depois o passe de desenho ordena `0x0058BAE0` e chama `vtable[1](const DrawTask*)` (`__thiscall`, `ret 4`), e so depois `CApp::OnPaint` chama `StretchDIBits`. Alem disso, auditoria exaustiva de callers provou que `CFightTheater` (`[proc+0x08] == 1` -> `Fixed43_320`) chama `CMlevPro::Start` (`0x0040E767 -> 0x00431A10`) mantendo `active == 1`, e `CMlevPro` chama `CMessageBox::Show` (`0x00431384`, `0x004313F4`).

| Slot RVA (`.rdata`) | Alvo original VA | Hook `__fastcall` | Acao sincrona ANTES de desenhar |
| :--- | :--- | :--- | :--- |
| `0x0005B3D0` | `0x004214D0` | `CLayerManager::Draw` | Clampa a camada exata de `drawTask->layerIdx` (`[drawTask+0x04]`, verificando `hidden[+0x44]` e flag condicional `layer+0x1C`) em `layer+0x0C`, `map+0x14` e `ScrollTo` target (`layerMgr+0x40`) antes de `CMap::DrawFlat` e sprites (`0x004212E1`) — zero lag no Quadro 0 e sem stall em `UpdateScroll` (`0x00421FF0`) |
| `0x0005B4B0` | `0x00435470` | `CMessageBox::Draw` | Recalcula dialogo X (`[+0x304] = (visW - [+0x2D4])/2 + 30`) e retrato direito X (`[+0x340] = (visW + 30) - [+0x30C]` quando `[+0x324] != 0`) para `visW = 320` em `Fixed43_320` ou `428` em `Widescreen428` |
| `0x0005B490` | `0x00431890` | `CMlevPro::Draw` | Recalcula X do painel de level-up (`[+0x8C] = (visW - [+0x9C])/2 + 30`), eliminando corte em batalhas `CFightTheater` |
| `0x0005B480` | `0x00430120` | `CMisBri::Draw` | Recalcula X do briefing (`[+0x34] = (visW - [+0x44])/2 + 30`) |
| `0x0005B460` | `0x0042ECD0` | `CMapView::Draw` | Alterna X do minimapa (`[+0x68]`: `108` em `320` vs `162` em `428`) |

## 3. Tabela completa dos 41 sitios de patch verificados (`Sm_win2.exe`)
Todos em `.text` (`ImageBase = 0x00400000`, `RVA = VA - 0x00400000`, `fileOffset == RVA`), validados automaticamente contra `work/smzz/game/Sm_win2.exe` por `smzz_runtime_tests.exe`:

| Grupo | RVA (`VA`) | Original -> Patched | Funcao / Papel |
| :--- | :--- | :--- | :--- |
| Core (8) | `0x002FBF` (`0x00402FBF`) | `68 40 01 00 00` -> `68 AC 01 00 00` | `CApp::Init` `CCanvas::Init` `320->428` |
| Core | `0x00300A` (`0x0040300A`) | `68 40 01 00 00` -> `68 AC 01 00 00` | `CApp::Init` `DirectDrawInit` `320->428` |
| Core | `0x0033DE` (`0x004033DE`) | `68 40 01 00 00` -> `68 AC 01 00 00` | `CApp::OnPaint` `CDib16::Create` `320->428` |
| Core | `0x003425` (`0x00403425`) | `68 5D 01 00 00` -> `68 C9 01 00 00` | `CApp::OnPaint` `BlitFromCanvas` `349->457` |
| Core | `0x003466` (`0x00403466`) | `C7 44 24 18 3F 01 00 00` -> `.. AB 01 00 00` | `CApp::OnPaint` `srcRect.right` `319->427` |
| Core | `0x00359E` (`0x0040359E`) | `68 3F 01 00 00` -> `68 AB 01 00 00` | `CApp::OnPresentDD` `319->427` |
| Core | `0x0035B2` (`0x004035B2`) | `68 40 01 00 00` -> `68 AC 01 00 00` | `CApp::OnPresentDD` `320->428` |
| Core | `0x00542F` (`0x0040542F`) | `68 5D 01 00 00` -> `68 C9 01 00 00` | `CCanvas::ApplyFade` `349->457` |
| Camera (16) | `0x007AB1`, `0x007BF1` | `83 F9 09` -> `83 F9 0D` | `CEvtPro` tile clamp `cmp ecx, 9->13` |
| Camera | `0x007AB6`, `0x007BF6` | `B9 08 00 00 00` -> `B9 0C 00 00 00` | `CEvtPro` tile clamp `mov ecx, 8->12` |
| Camera | `0x02AB76`, `0x02B196`, `0x045236` | `83 FE 0A` -> `83 FE 0E` | `CManMan`/`CManNav`/`CSsCon` screen edge `10->14` |
| Camera | `0x02AB84`, `0x02B1A4`, `0x045244` | `83 FE 09` -> `83 FE 0D` | `CManMan`/`CManNav`/`CSsCon` screen edge `9->13` |
| Camera | `0x037304`, `0x037397`, `0x0373B2`, `0x0373E7` | `04->06`, `09->0D`, `05->07`, `0A->0E` | `CMtraSys::MoveLeft/MoveRight` scroll & `mapCols-14` |
| Camera | `0x0227EA`, `0x0229ED` | `8D 84 12 6F FF FF FF` -> `.. 39 FF FF FF` | `CMagThe` camera center `-145 -> -199` |
| Map HUD (17) | `0x0076C2`, `0x0076CC`, `0x007720`, `0x007735` | `15Eh->1CAh`, `15Dh->1C9h` | `CEqPro` screen-shake edge & black fills |
| Map HUD | `0x00AE6A`, `0x014F98`, `0x037C02` | `68 5D 01 00 00` -> `68 C9 01 00 00` | `CEvtPro`/`CFiPro`/`CMtraSys` map fades `349->457` |
| Map HUD | `0x022643`, `0x02FF30`, `0x031247`, `0x035A44` | `B8 40 01 00 00` -> `B8 AC 01 00 00` | `CMagThe`/`CMisBri`/`CMlevPro`/`CMessageBox` center `320->428` |
| Map HUD | `0x027CCF`, `0x027D10`, `0x028247`, `0x028288` | `140h->1ACh`, `13Fh->1ABh` | `CManInt` panel center |
| Map HUD | `0x02E9F7` (`0x0042E9F7`) | `C7 41 68 6C 00 00 00` -> `.. A2 00 00 00` | `CMapView` minimap X `108 -> 162` (`+54 px`) |
| Map HUD | `0x034A6B` (`0x00434A6B`) | `B8 5E 01 00 00` -> `B8 CA 01 00 00` | `CMessageBox` right portrait `350 -> 458` |

## 4. Roteamento Bink FMV (`binkw32.dll` -> `D3D11Presenter`)
- Imports stdcall interceptados na IAT de `Sm_win2.exe`: `_BinkBufferOpen@16`, `_BinkBufferClose@4`, `_BinkBufferLock@4`, `_BinkBufferUnlock@4`, `_BinkBufferBlit@12`, `_BinkBufferSetOffset@12`, `_BinkBufferCheckWinPos@12` e `_BinkSetSoundSystem@8` (mudo em `--headless`).
- `VirtualBinkBuffer` expoe o layout exato lido por `CBinkPlayer` (`0x004038D7..0x0040391F`: `+0x00 Width`, `+0x04 Height`, `+0x10 SurfaceType = 3 [BINKSURFACE565]`, `+0x14 Buffer`, `+0x18 BufferPitch`).
- `BinkCopyToBuffer` decodifica diretamente para o buffer em RAM e `Hook_BinkBufferBlit` mantem `g_binkMutex` durante lookup + conversao `bink_buffer_to_rgba8` em `thread_local submitRgba` (eliminando TOCTOU com `Hook_BinkBufferClose` e churn de heap por quadro), solta o mutex e envia `320×200` para `D3D11Presenter::submit_frame` em 4:3 PAR `1:1.2` sem flicker GDI nem risco de deadlock; `Hook_StretchDIBits` ignora repaints `WM_PAINT` enquanto houver buffer Bink virtual ativo.
- Validacao real em smoke headless (`Sm_win2.exe --headless --qa-dump`): `Movie_00.mov` apresentou 37 quadros limpos (`aspect = 1.3333` exato, 0 janelas visiveis, 0 audio); suite `smzz_runtime_tests.exe` **`13/13` OK** (incluindo verificacao em disco dos 41 sitios `.text` + 5 slots `.rdata`, teste live de vtable pre-draw e testes de nao-corte `320` vs `428`).
