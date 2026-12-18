# Ficha Tecnica Medida — `hsj` (`天地劫外傳：寰神結`, 2002 + Patch `1.06E`)
Diagnostico tecnico de Fase 1 e extracao No-CD completa (`CD1..CD4` + `Patch106e`) de `hsj` sobre `Jogos/` (somente-leitura).
Estado atual: **Fase 1 + 3A concluidas** (`work/hsj/game/` montado e verificado por CRC32 com `902` arquivos / `2,246,646,719 B` e `Exe/version.dat == "1.06e"`; StarForce `v3.03.017` auditado estaticamente com backup `Exe/Rpg_sforce_orig.exe`; toolchain loss-less `tools/hsj/` com `14/14` testes verdes e `0` falhas de round-trip SHA-256; corpus `100%` extraido e indexado em `traducao/hsj/` com Biblia propria de `hsj` como `pendente`).
Proximo passo: **Fase 2** (desempacotamento isolado de `Rpg.exe` `v1.06E` `.sforce` -> `Rpg_clean.exe` via ambiente/emulador x86 dedicado fora de drivers kernel no Win11 x64 + proxy `ddraw.dll` D3D11/widescreen) e **Fase 3B** (traducao literaria `ZH -> EN` das `373` cenas no `gametrans` com Claude Opus/Sonnet).
Detalhes de texto, fontes e corpus: `docs/hsj_localization.md`.

## 1. Midia Original e Extracao No-CD (`tools/hsj/extract_discs.py`)
- Origem (somente-leitura): `Jogos/Tiandi Jie Gaiden Huan Shen Jie (天地劫外傳：寰神結, 2002)/`.
- Comando: `python -m tools.hsj.cli extract-discs` -> monta `work/hsj/game/` e grava manifesto completo em `work/hsj/extract_manifest.json`.

| Fonte | Arquivo(s) | Setores / Modo | Volume ID / Tipo | Arquivos | Bytes Descompactados | Verificacao |
| :--- | :--- | :--- | :--- | ---: | ---: | :--- |
| **CD1..CD3** | `寰神结CD1..3.mdf` | Mode 1 (`2352 B`, `+16 B`) | `SETUP_1T..3T` (Wise multi-volume `Setup.exe` + `.W02` + `.W03`, delta `0x1FFAF`) | `465` (`464` sob `Nascence\` + `Nascence.dat`) | `1,595,495,750 B` | `100%` `uncomp_size` + `CRC32` OK |
| **CD4** | `寰神结CD4.mdf` (`744,551,472 B`) | Mode 1 (`2352 B`, `+16 B`, `316,561` setores) | `PLAY_DISC` (`dpm_present=false`, sem CD-DA) | `198` (`186` `Multimedia/Map/MP*.DAT` + `12` `Multimedia/Mov/1..12.dat`) | `647,716,776 B` | `0` colisoes com `Setup`; `SHA-256` gravado |
| **Patch 1.06E** | `寰神结台版1.06E补丁.7z` -> `Patch106e.exe` (`5,659,917 B`) | Wise stub `STUB32.EXE` (delta `0x1E6AC`) | Sobreposto por cima (`12` sobrescritos, `239` adicionados) | `251` (`225` `Mp*.msg`, `11` `Mp*.eve`, `4` pares `.DAT`/`.ENC`, `Rpg.exe`, `protect.dll`, `version.dat`, etc.) | `9,734,949 B` | `100%` `CRC32` OK; `Exe/version.dat == "1.06e"` |
| **Arvore final** | `work/hsj/game/` | Unificada (`Nascence\` removido) | Versao `1.06e` pronta para No-CD/codecs | **`902`** | **`2,246,646,719 B`** | Manifesto `work/hsj/extract_manifest.json` |

- `CD3/Patch101.exe` (`9` arquivos) foi auditado e integralmente superado pelo `Patch106e.exe`.
- Todos os 4 `.mds` (`486 B`, Alcohol 120% v1.3) possuem sessao unica de dados, sem faixas Redbook CD-DA e sem tabela DPM (`dpm_present = false`).

## 2. Executaveis PE32 e Analise Cirurgica StarForce `v3.03.017`
- **Status medido (`Exe/Rpg.exe` `v1.06E`):** protegido por **StarForce Copy Protection System `v3.03.017` (`BuildSignature: 3.03.017, 26.03.03`)**; backup imutavel preservado em `work/hsj/game/Exe/Rpg_sforce_orig.exe`.
- **Seguranca Windows 11 x64:** nenhum driver ou servico de `protect.dll` foi instalado e `Rpg.exe` protegido nao foi executado; toda a auditoria abaixo foi 100% estatica.

| Binario (`Exe/`) | Tamanho | ImageBase | Entry VA | SHA-256 (prefixo) | Papel Medido |
| :--- | ---: | :--- | :--- | :--- | :--- |
| `Rpg.exe` (`v1.06E`) | `649,728 B` | `0x00400000` | `0x009BD000` (`.start`) | `9aec7d07e21d995c` | Executavel principal MSVC6 cifrado em `.sforce` |
| `protect.dll` (`v1.06E`) | `2,465,142 B` | `0x00400000` | `0x0068CED0` (`.rdata`) | — | Runtime StarForce `3.03.017` (3 exports ordinais + overlay `2,427,766 B`) |
| `C_LogFile.dll` | `45,056 B` | `0x10000000` | `0x10001DEA` | — | Logger HanTang (`LogStart`, `LogString`) |
| `binkw32.dll` | `291,328 B` | `0x30000000` | `0x3002C325` | — | RAD Bink & Smacker `v1.0v` (`640×480`) |
| `Bass.dll` | `88,412 B` | `0x00400000` | `0x0043C03F` | — | BASS Audio (`Music.DAT`, `.mp3`, `.wav`; substitui `mss32.dll`) |
| `ijl10.dll` | `137,728 B` | `0x60000000` | `0x6001FFD0` | — | Intel JPEG Library `1.0` (`.JPG` dentro de `MP*.DAT`) |

### 2.1 Mecanismo Exato Medido em `Rpg.exe` + `protect.dll`
- **`Rpg.exe` secoes:**
  - `.sforce` #0 (`VA 0x00401000`, `VSize/RSize 0x09A000` = `630,784 B`, entropia **`7.999`**): `.text` + `.rdata` + `.data` originais cifrados.
  - `.RDATA` (`VA 0x0049B000`, `0x178 B`, zerada): slot da IAT reconstruida em runtime.
  - `.sforce` #2 (`VA 0x0049C000`, `0x10B0 B`, entropia **`7.044`**): descritor/metadados cifrados de secoes e imports.
  - `.idata` (`VA 0x0049E000`, `0x14 B`): cabecalho de metadados StarForce apontando para `.start` (`0x005BD000`).
  - `.brick` (`VA 0x0049F000`, `VSize 0x51B000`, `RSize 0`): arena BSS/desempacotamento.
  - `.rsrc` (`VA 0x009BA000`, `0x2B10 B`): recursos padrao.
  - `.start` (`VA 0x009BD000`, `0x2EF B`, Entry Point): executa apenas **2 instrucoes x86** (`68 4a 30 6a 10 ff 25 30 d1 9b 00` = `push 0x106A304A; jmp dword ptr [0x009BD130]`), transferindo controle imediato para `protect.dll!ORD#1`, seguido da IAT minima de 10 DLLs-ancora (`KERNEL32!Sleep`, `USER32!SetRect`, `IJL10!ORD#2`, `BASS!BASS_Init`, `DDRAW!DirectDrawCreate`, `WINMM!timeSetEvent`, `BINKW32!_BinkOpen@8`, `SHLWAPI!SHGetValueA`, `C_LOGFILE!?LogStart`, `PROTECT!ORD#1`).
- **`protect.dll` desempacotamento estatico (LZ77 proprio verificado em `0x00407000`):**
  - `EP = 0x0068CED0` executa `call 0x00407000` (`.sforce`, `350 B` LZ77 + tabela de relocacao em `0x004071F0`), descompactando 3 fluxos encadeados: `[0]` `0x004074F5 -> 0x00401000` (`.text`, `22,516 B` = `0x57F4`), `[1]` `0x0040AECE -> 0x0068D000` (`.data`, `2,048 B` = `0x800`), `[2]` `0x0040B21E -> 0x0068E92C` (`.rsrc`, `38,620 B` = `0x96DC`), e remenda `0x0068CED0` para `jmp 0x00403D26` (`DllMain`).
  - A `.data` descompactada (`0x0068D000`) revela literalmente:
    - Volume esperado: `"PLAY_DISC"` (`0x0068D000`) e chave de registro `"SOFTWARE\YellowX\Tie Of Heaven\Keys"` (`0x0068D00C`).
    - **3 drivers kernel x86 nao-assinados** embutidos no overlay cifrado de `2,427,766 B` (`0x00009200..0x00259D76`, mapeado em `.sforce` `VSize 0x284FE0`): `prodrv06.sys` (`\\.\PRODRV06`, Environment Driver v6), `prohlp02.sys` (`\\.\PROHLP02`, Helper Driver v2) e `prosync1.sys` / `prosync1.vxd` (`\\.\PROSYNC1`, Synchronization Driver v1).
    - Checagens anti-debug: `IsDebuggerPresent`, `\\.\SICE`, `\\.\WINICE`, `\\.\NTICE`, `\\.\NTICE0000`.
- **Por que `Rpg_clean.exe` fica para Fase 2 (descartado unpack user-mode direto no Win11 x64):**
  - A decifragem de `.sforce` (`0x00401000..0x0049B000`, entropia `7.999`) nao ocorre no stub LZ77 de `22.5 KB`; ela depende do core VM StarForce `v3.03.017` no overlay de `2.43 MB` + `DeviceIoControl` contra os 3 drivers kernel x86 (`prodrv06`/`prohlp02`/`prosync1`) + desafio de midia `PLAY_DISC` (cujo `.mds` em `Jogos/` nao tem DPM).
  - Na Fase 2: obter o dump limpo de `.text`/`.rdata`/`.data` + OEP + IAT em ambiente isolado x86/emulador dedicado (sem instalar drivers no host Win11 x64), gravar `work/hsj/game/Exe/Rpg_clean.exe` mantendo `Rpg_sforce_orig.exe`, e entao preencher `tools/hsj/exe_strings.py::USER_FACING_EXE_STRINGS` e os RVAs de `640×480`, `RGB555/RGB565`, `timeSetEvent` e fontes.
  - **Zero impacto sobre Fase 3A/3B:** 100% dos dados de texto (`.MSG`, `.DAT`, `.ENC`, `NAMELIST.LIS`, `PROMPT.LST`) e fontes (`.fnt`) sao 100% desprotegidos de StarForce e ja estao extraidos e verificados.

## 3. Video, Registro, Audio e Containers Medidos
- **Resolucao nativa medida:** `640×480` (12 videos Bink `BIKi` `Multimedia/Mov/1..12.dat` em `640×480` + `DDRAW.DLL!DirectDrawCreate` + `Exe/Debug_pro.TXT` com `ScreenMode Window`).
- **Profundidade de cor / `timeSetEvent` / rotinas de fonte:** falta medir por disassembly apos dump de `Rpg_clean.exe` na Fase 2 (hipotese baseada na engine irmã `ychjl`: 16-bit `RGB565`/`RGB555` e `25 Hz` / `40 ms`).
- **Registro (script Wise `Setup.exe` + `Patch106e.exe`):** `HKLM\SOFTWARE\Dynasty` com `product = "Nascence"`, `SetupDirectory = "%MAINDIR%"`, `Version = "1060"` (lido via `SHLWAPI!SHGetValueA`).
- **Containers VFS `.DAT`:** `243` arquivos (`Map/MP*.DAT`, `Map/Mp*.dat`, `Map/Dat/Dat.dat`, `Sys/Sys.DAT`, `menus/menusdir.DAT`, `Fight/*dir.DAT`, `Music/Music.DAT`), formato `0x31` (`49 B`) header + `39 B`/entrada TOC, contendo `5,870` `.SF2` (`SF2\x05`), `497` `.SCI`, `468` `.BAK`, `446` `.PAT`, `231` `.JPG`, `230` `.EVE`, `227` `.MSG`, `55` `.MP3`, `20` `.WAV`, `1` `.LIS`, `1` `.LST`, `1` `.MDT`.
- **Reuso direto de `runtime/smzz/src/` na Fase 2:** `iat_hook`, `png_writer`, `d3d11_presenter` (`pixelAspectY=1.0f`), `config` (`PLAY_DISC`), `pixel_math` (`\Multimedia\`, `Dynasty`), `hooks` (adicionar `SHGetValueA` e hooks `Bass.dll` para `--headless`), `ddraw_proxy` (implementar proxy COM `DirectDrawCreate` -> `IDirectDraw`/`IDirectDrawSurface` alimentando `D3D11Presenter`), `l10n_hook` (VWF sobre `13,791` glifos `font20`/`sfont20`/`Font24` + pares `.ENC`/`.DAT`).
