# `ychjl` — Runtime Moderno Windows 11 (`runtime/ychjl/ddraw.dll`)

Finalidade: especificação técnica e resultados medidos do proxy COM `DirectDraw4 -> D3D11` e shims Win11 de `ychjl` (`RPG.exe`, V2.0).
Estado atual: Fases 2A + 2B + 4A concluídas — build Win32 Release `/W4` (`0` erros / `0` warnings), suíte unitária C++ (`ychjl_runtime_tests`) + Python (`test_sf2_codec`) 100% verdes, widescreen `16:9` (`856×480` em mapas largos + pillarbox `4:3` `1440×1080` automático em FMV/Title/Menus/Combate), renderizador de legendas Bink FMV sincronizado por frame, e smokes `--headless --qa-dump` em `RPG.exe` validados (`exitCode=0`, `av_check_dump --profile visual` `passed=true` em FMV e Title).
Próximo passo: Fase 3/4B — tradução completa do corpus, redesenho EN dos `57` `.SF2` Bucket A, upscale `4×` exclusivo dos `426` Bucket B e expansão das legendas de `7.Dat`/`8.Dat`/`9.Dat`.
Referência do binário, corpus e auditoria: `docs/ychjl.md`, `docs/ychjl_localization.md`, `docs/ychjl_assets_and_widescreen.md`.

---

## 1. Arquitetura (`runtime/ychjl/`)

Build Win32 x86 C++20/CMake (`cmake -S runtime/ychjl -B runtime/ychjl/build -A Win32` + `cmake --build runtime/ychjl/build --config Release`), saída `ddraw.dll` + `ychjl_runtime_tests.exe`.

| Módulo | Responsabilidade |
| :--- | :--- |
| `src/ddraw_proxy.cpp`, `ddraw.def` | Exporta `DirectDrawCreate`, `DirectDrawCreateEx`, `DirectDrawEnumerateA/W`; intercepta `RPG.exe` via `verify_ychjl_binary` e delega processos não-alvo à `SysWOW64\ddraw.dll`. |
| `src/ddraw_com.{h,cpp}` | Proxy COM sem `dxguid.lib`: `IDirectDraw`, `IDirectDraw2`, `IDirectDraw4`, `IDirectDrawSurface`, `IDirectDrawSurface4`, `IDirectDrawClipper`, `IDirectDrawPalette` sobre estado compartilhado (`DeviceState`/`SurfaceState`). |
| `src/d3d11_presenter.{h,cpp}` | Apresentador D3D11 (hardware com fallback WARP) a `60 Hz` desacoplado do timer `timeSetEvent` (`20 Hz` jogo / `50 Hz` Bink), entrada `BGRA8`, PAR `1:1` (`1440×1080` em `4:3`, `1920×1080` em `16:9`), shaders CRT `off` / `aperture_grille` / `slot_mask`, pass alfa de legendas FMV (`1440×216` / `1440×302`) e `final.rqabuf` alinhado ao viewport ativo. |
| `src/widescreen_patch.{h,cpp}` | `25` patch sites transacionais verificados em `RPG.exe` (`856×480`, `bufW=984`, `x2=920`, NPC cull `856`, deadzone `364..492`, clamp seguro para mapas estreitos) + detector SEH de cena (`CBinkPlayer`, `CMenu`, `0x89F81E`, `CMap+0x219`, `mapMinX..mapMaxX`). |
| `src/fmv_subtitles.{h,cpp}` | Carregador JSON (`..\en\ychjl_fmv_subtitles.json`), lookup por filme + `BINK.FrameNum` (`HBINK+0x0C`) e rasterizador GDI RGBA8 com contorno e tarja opaca opcional (`mask_bottom_bar` para `7.Dat`/`8.Dat`). |
| `src/pixel_math.{h,cpp}` | Conversão `RGB555`/`RGB565 -> BGRA8`, cálculo de viewport PAR `1:1`, remapeamento de mouse (`1920×1080 -> logicalW×480`), `Big5 (CP950) -> UTF-16`, reescrita No-CD `%c:\MultiMedia\...` e matcher `Software\game\kalpa2`. |
| `src/png_writer.{h,cpp}` | Escritor PNG RGBA8/BGRA8 sem dependências, escritor binário `RQABUF01` (`64 B` header + payload `final` e `native_1x`) e `manifest.json` (`schema_version: 1`, `project_id: "ychjl"`, `binary_path`). |
| `src/l10n_hook.{h,cpp}` | Tabela VWF `Font24.Fnt` (`95` ASCII `0x20..0x7E`, `6..13 px`), patch transacional em `.text`, injetor transacional RAM de `ychjl_exe_strings.json` (`20` strings) e overlay somente-leitura `..\en\`. |
| `src/hooks.{h,cpp}`, `src/iat_hook.{h,cpp}` | Hooks IAT em `KERNEL32`, `SHLWAPI`, `ADVAPI32`, `USER32`, `BASS.dll`, `binkw32.dll` (incl. `_BinkOpen`/`_BinkClose`/`_BinkDoFrame`/`_BinkCopyToBuffer`); modo `--headless` oculto (`WS_POPUP` sem `WS_VISIBLE`) e mudo. |
| `src/config.{h,cpp}`, `ychjl_runtime.ini` | Configuração `.ini` + env (`YCHJL_*`, `QA_DUMP_DIR`) + CLI (`--headless`, `--qa-dump`, `--qa-dump-every`, `--qa-dump-max`, `--qa-exit-after-dumps`, `--qa-skip-intro`, `--pixel-format`, `--crt`, `--lang`, `--vwf`, `--widescreen`, `--fmv-subtitles`). |

---

## 2. Endereços e Contratos Binários Verificados (`RPG.exe`)

Medido em `work/ychjl/game/exe/RPG.exe` (`462.848 B`, `CRC32 0x96F835A0`, `ImageBase 0x00400000`, `BLAKE3 f95057735acd0069e9395ef97a8bcb1ecaad2e7231d6738626d4d4b1e77d6e68`).

| Subsistema | VA / RVA Medido | Contrato Verificado |
| :--- | :--- | :--- |
| `DirectDraw4` init (`C_DDW_PRO`) | `0x00405BD0..0x00406588` | `DirectDrawCreate` -> `QI(IID_IDirectDraw4)` -> `SetCooperativeLevel` -> `SetDisplayMode(640,480,16,0,0)` -> `CreateSurface` (`Primary` + `BackBuffer` `16-bit`) -> `GetSurfaceDesc` checa `dwGBitMask == 0x07E0` (`RGB565` vs `RGB555`, `[esi+0x3C] = 16` ou `15`). |
| Apresentação Bink e jogo | `0x00401BE3..0x00401C25`, `0x004064E0..0x00406568` | Bink escreve direto na `Primary` (`Lock -> _BinkCopyToBuffer@28 -> Unlock`); jogo usa `Primary->Flip` (fullscreen) ou `Primary->Blt` (windowed). Todos submetem `640×480` -> `BGRA8` -> `D3D11Presenter`. |
| No-CD check | `0x00402A10..0x00402AA8` | Varre `A:..Z:` via `GetDriveTypeA` (`DRIVE_CDROM`) + `_access("%c:\\MultiMedia\\Mov")` (`0x0045CCDE -> GetFileAttributesA`). Interceptado por `Hook_GetDriveTypeA` + `rewrite_nocd_path`. |
| VWF `Font24.Fnt` (`.MSG`) | `0x00402FE1..0x00402FFA` (`26 B`, contém `0x00402FF8: sar ebx, 1`) | Substituído por lookup inline `movzx ebx, byte ptr [eax + g_activeVwfWidths]` (`0` chamadas, `0` registros extras); verificado byte-a-byte antes de patchar. |
| VWF `Font24.Fnt` (UI C-string) | `0x00402D4E..0x00402D5A` (`13 B`, contém `0x00402D55: sar eax, 1`) | Substituído por lookup inline `movzx eax, byte ptr [ecx + g_activeVwfWidths]`; verificado byte-a-byte antes de patchar. |
| Strings `.data` em RAM | `20` VAs (`0x004680D0..0x0046CE34`) | Carregado de `..\en\ychjl_exe_strings.json` (fallback `..\en\exe\ychjl_exe_strings.json`); valida opcodes `.text` (`0x68`, `0xBF`, `0xBE`, `0xC7 0x44 0x24`) e `.data` slots com rollback transacional. |
| `BASS.dll` 1.x | `0x00404EA2` (`BASS_Init`, 4 args `__stdcall`) | Em `--headless`, redirecionado para device `-2` (BASS 1.x NoSound; fallback `0`) + volume `0` em `BASS_SetVolume`/`BASS_SetGlobalVolumes`/`BASS_SlideVolume`. |
| Teardown `WM_CLOSE` com Bink | `0x00401890..0x004019E4` | `WndProc` de `RPG.exe` processa Bink ativo no topo antes de `WM_DESTROY`; `Hook_WndProc` envia `WM_KEYDOWN(VK_ESCAPE)` em `WM_CLOSE` para encerrar o stream Bink antes de destruir `C_DDW_PRO` (elimina `0xC000041D` no fechamento). |

---

## 3. Verificação e Smoke Test Headless (`--headless --qa-dump`)

- Compilação: `cmake --build runtime/ychjl/build --config Release --parallel` — `0` erros, `0` warnings (`/W4`).
- Suíte C++: `runtime/ychjl/build/Release/ychjl_runtime_tests.exe` — `ALL PASSED` (Fase 2A + verificação dos `25` patch sites widescreen no `RPG.exe` real `CRC32 0x96F835A0`, clamp de câmera em mapas estreitos, geometria `Fixed43_640`/`Widescreen_856`/`NarrowMap`, parser/lookup e rasterização RGBA8 de legendas FMV).
- Smoke FMV (Fase 2B/4A, `widescreen=1`, `fmv_subtitles=1`, `--crt=off`):
  - Comando: `RPG.exe --headless --crt=off --qa-dump "<dir>" --qa-dump-every 4 --qa-exit-after-dumps 4`
  - Resultado: `exitCode=0`, widescreen `856×480` aplicado, `_BinkOpen@8 '..\MultiMedia\Mov\1.DAT'` com recorte automático `640×480` (`1440×1080` em `1920×1080`, bordas `240 px` = `100%` `#000000ff`), legenda EN `"Dynasty International Information Co., Ltd."` renderizada ao vivo (`av_check_l10n`: `L10N_EXPECTED_TEXT_MISMATCH` `passed=true`), e `av_check_dump --profile visual`: **`passed=true`, `failed_rules=[]`, `delta_black=0.000`, `delta_white=0.000`**.
- Smoke Title (Fase 2B/4A, `widescreen=1`, `--qa-skip-intro`, `--crt=off`):
  - Resultado: `exitCode=0`, `CMap::m_suspended` / `0x89F81E` detectado automaticamente (`mode=0 crop=640x480`), posição do cursor idêntica ao baseline `widescreen=0` (`x=818..896, y=369..434`), `av_check_dump --profile visual`: **`passed=true`, `failed_rules=[]`, `delta_black=0.000`, `delta_white=0.000`**.
