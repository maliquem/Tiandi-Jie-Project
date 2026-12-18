# Ficha Tecnica Medida — `hsj` (`天地劫外傳：寰神結`, 2002 + Patch `1.06E`)
Diagnostico tecnico de Fase 1 e extracao No-CD completa (`CD1..CD4` + `Patch106e`) de `hsj` sobre `Jogos/` (somente-leitura).
Estado atual: **Fase 1 + 2A + 3A/3B + 4A concluidas** (`work/hsj/game/` montado e verificado por CRC32 com `902` arquivos / `2,246,646,719 B` e `Exe/version.dat == "1.06e"`; auditoria comparativa `v1.00`/`v1.01`/`v1.06E` + unpack estatico completo de `protect.dll` `v3.03.017` concluido sem instalar drivers no Win11; corpus `100%` traduzido/revisado `373/373` cenas; Fase 4A concluida com codec `.SF2` `100%` loss-less sobre `5,870 + 312` `.SF2`, classificacao Bucket A=`66` / B=`288` / C=`6,059` com `0` violacoes, e legendas literarias EN completas dos `12` FMVs Bink [`9/12` com texto, `125` cues]).
Proximo passo: decidir com a usuaria a rota limpa para obter `work/hsj/game/Exe/Rpg_clean.exe` (dump isolado de `v1.06E` em VM XP x86 com disco/DPM real ou binario oficial/reissue sem StarForce), seguido pela Fase 2B (proxy `ddraw.dll` D3D11/widescreen + hook VWF/FMV) e Fase 4B (redesenho EN dos `36` stems Bucket A e upscale `4x` dos `294` ativos 2D ilustrados).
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
- **Comparativo `v1.00` vs `v1.01` vs `v1.06E` (100% estatico/user-mode em `work/hsj/_diag/exe_versions/`, ZERO drivers instalados):**
  - **`CD1..3` Wise `Setup.exe` (`v1.00`):** `Exe/Rpg.exe` (`400,896 B`, EP `0x009BD000` `.start`: `68 62 94 4d 5d ff 25 30 d1 9b 00` = `push 0x5D4D9462; jmp [Rpg.mdb!ORD#1]`; `.sforce` `0x00401000..0x0045F550` = `386,384 B`, entropia **`7.999`**; `.idata` `0x00460000` `20 B`; `.RDATA` `0x0049B000` `360 B`; `.brick` `0x00461000` / `0x0049C000`). **Tambem cifrado por StarForce** (versao anterior via `Rpg.mdb` = `ExeRPG.MDB`, `2,264,780 B`, LZ77 `.text` `18,768 B` + `.data` `1,536 B`, drivers `prodrv05.sys` `\\.\PRODRV05` + `prohlp01.sys` `\\.\PROHLP01` + `ntkernel.vxd`). Nenhum RVA MSVC6 limpo exposto.
  - **`CD3/Patch101.exe` (`v1.01`):** manifesto Wise contem apenas **`9` arquivos de dados** (`Mp0505.eve`, `Mp0903.{eve,msg}`, `Mp0308.dat`, `Layoutgr.{dat,enc}`, `LayoutTeam.{DAT,ENC}`, `Nascence.dat`) — **nao contem `Rpg.exe`**.
  - **`Patch106e.exe` (`v1.06E`):** `Exe/Rpg.exe` (`649,728 B`, EP `0x009BD000` `.start`: `push 0x106A304A; jmp [protect.dll!ORD#1]`; `.sforce` #0 `0x00401000` `630,784 B`, entropia **`7.999`**; `.RDATA` `0x0049B000` `376 B`; **`.sforce` #2 `0x0049C000` `4,272 B`**, entropia **`7.044`**, tabela estruturada/ofuscada de descritores com predominancia de `0x00` [311], `0x16` [292], `0x06` [248]; `.idata` `0x0049E000` `20 B` = `[0x005BD000, 0x0C, 0x3007, 0, 8]`).
- **Desempacotamento estatico completo de `protect.dll` (`v1.06E`, `2,465,142 B`) em Python puro (analise estatica de stub/overlay, sem emulacao de VM/drivers):**
  - **Estagio 1:** stub LZ77 (`0x00407000..0x004071F0`, tabelas `0x004071C8`/`0x004071D8`) reproduzido em Python puro, validando os 3 fluxos acima (`.text`, `.data`, `.rsrc`).
  - **Estagio 2 (overlay reverso PKWARE DCL `explode` `0x00009200..0x00259D76`, `2,427,766 B`, `0x00402FDC` / `0x00405D80`):** todos os **`7` blocos** (rodape `<II`: `tag = w0>>28`, `comp_size = w0&0x0FFFFFFF`, `mode = w1>>29`, `uncomp_size = w1&0x1FFFFFFF`) descompactados exatamente:
    - `tag=0` (`0x009200`, `46,583 -> 50,024 B`): `8 B` FILETIME + `50,016 B` PE `prodrv06.sys`
    - `tag=3` (`0x0147FF`, `82,175 -> 96,072 B`): `8 B` FILETIME + `96,064 B` PE `prohlp02.sys`
    - `tag=4` (`0x028906`, `20,224 -> 45,256 B`): `8 B` FILETIME + `45,248 B` VxD `ntkernel.vxd`
    - `tag=5` (`0x02D80E`, `3,527 -> 6,440 B`): `8 B` FILETIME + `6,432 B` PE `prosync1.sys` (`SCSIPORT.SYS`)
    - `tag=6` (`0x02E5DD`, `2,261 -> 7,184 B`): `8 B` FILETIME + `7,176 B` VxD `prosync1.vxd`
    - **`tag=14` (`0x02EEBA`, `2,239,923 -> 2,637,792 B` = `0x283FE0`):** **StarForce v3.03.017 Core VM** copiado por `DllMain` (`0x00403990..0x004039C7`) diretamente sobre `0x00407000..0x0068AFE0` (`ORD#1 = 0x00407000` `eb 14`, init `0x00407002` `eb 04` chamado com `0x0C972DD0`), contendo `PLAY_DISC` e `\\.\PRODRV06`.
    - `tag=15` (`0x251C75`, `33,017 -> 142,427 B`): skin GUI StarForce.
  - **`DeviceIoControl` `IoControlCode`s medidos em `.text`:**
    - `\\.\PROSYNC1` (`0x004020E8`): `0x92002400` (versao `4 B`), `0x920027C0` (status).
    - `\\.\PROHLP02` (`0x00402151`): `0x90002400` (versao `4 B`), `0x900027C0` (status).
    - `\\.\PRODRV06` (`0x004021BA`): `0x91002400` (versao `4 B`), `0x910027C0` (status).
    - Win9x VxDs (`0x00402AD7`/`0x00402B41`): `0x00000001`, `0x00000002`.
- **Veredito matematico sobre `Rpg_clean.exe` (por que nao e desempacotavel em user-mode puro sobre a midia atual):**
  - A chave de decifragem de `.sforce` #0 (`0x00401000..0x0049B000`, `630,784 B`, entropia `7.999`) e `.sforce` #2 (`0x0049C000`, `4,272 B`) nao reside em claro no stub de `22.5 KB`; `DllMain` (`0x004039C7 -> 0x004016A4`) exige a triade de drivers kernel `PRODRV06`/`PROHLP02`/`PROSYNC1` ativos e o Core VM (`tag=14`, `2.64 MB`) deriva/valida a chave via desafio optico SCSI/ATAPI + medicao angular DPM sobre `PLAY_DISC` (`prosync1.sys` / `PRODRV06` + `HKLM\SOFTWARE\YellowX\Tie Of Heaven\Keys\Serial`). Como `寰神结CD4.mds` em `Jogos/` tem `dpm_present=false` e drivers kernel nao-assinados sao proibidos no Win11 x64, obter `work/hsj/game/Exe/Rpg_clean.exe` requer: **(Opcao A)** binario oficial/reissue digital `v1.06E` sem StarForce, ou **(Opcao B)** dump unico de memoria/IAT/OEP em VM Windows XP x86 isolada com disco/imagem DPM fisica valida.
  - **Zero impacto sobre Fases 3A/3B/4A:** 100% dos textos, fontes, `.SF2`, `.JPG` e `12` FMVs Bink sao 100% desprotegidos e ja estao auditados/validados.

## 3. Video, Registro, Audio e Containers Medidos
- **Resolucao nativa medida:** `640×480` (12 videos Bink `BIKi` `Multimedia/Mov/1..11.dat` em `640×480`, `12.dat` em `640×400` + `DDRAW.DLL!DirectDrawCreate` + `Exe/Debug_pro.TXT` com `ScreenMode Window`).
- **Profundidade de cor / `timeSetEvent` / rotinas de fonte:** falta medir por disassembly apos dump de `Rpg_clean.exe` na Fase 2 (hipotese baseada na engine irmã `ychjl`: 16-bit `RGB565`/`RGB555` e `25 Hz` / `40 ms`).
- **Registro (script Wise `Setup.exe` + `Patch106e.exe`):** `HKLM\SOFTWARE\Dynasty` com `product = "Nascence"`, `SetupDirectory = "%MAINDIR%"`, `Version = "1060"` (lido via `SHLWAPI!SHGetValueA`).
- **Containers VFS `.DAT`:** `243` arquivos (`Map/MP*.DAT`, `Map/Mp*.dat`, `Map/Dat/Dat.dat`, `Sys/Sys.DAT`, `menus/menusdir.DAT`, `Fight/*dir.DAT`, `Music/Music.DAT`), formato `0x31` (`49 B`) header + `39 B`/entrada TOC, contendo `5,870` `.SF2` (`SF2\x05`), `497` `.SCI`, `468` `.BAK`, `446` `.PAT`, `231` `.JPG`, `230` `.EVE`, `227` `.MSG`, `55` `.MP3`, `20` `.WAV`, `1` `.LIS`, `1` `.LST`, `1` `.MDT`.
- **Reuso direto de `runtime/smzz/src/` na Fase 2:** `iat_hook`, `png_writer`, `d3d11_presenter` (`pixelAspectY=1.0f`), `config` (`PLAY_DISC`), `pixel_math` (`\Multimedia\`, `Dynasty`), `hooks` (adicionar `SHGetValueA` e hooks `Bass.dll` para `--headless`), `ddraw_proxy` (implementar proxy COM `DirectDrawCreate` -> `IDirectDraw`/`IDirectDrawSurface` alimentando `D3D11Presenter`), `l10n_hook` (VWF sobre `13,791` glifos `font20`/`sfont20`/`Font24` + pares `.ENC`/`.DAT`).

## 4. Fase 4A — Codec `.SF2`, Classificacao Bucket A/B/C e Legendas dos `12` FMVs Bink
- **Codec `.SF2` (`tools/hsj/sf2_codec.py`):** formato `SF2\x05` (header `0x42BC`, tiles RLE `RGB555` + zlib `0x6F` `'o'` ou raw `0x00`), validado com **round-trip SHA-256 100% byte-identico** sobre todos os **`5,870`** `.SF2` empacotados nos `243` VFS `.DAT` (`2,066` `0x6F` + `3,804` `0x00`) e todos os **`312`** `.SF2` soltos (`0` falhas).
- **Classificacao Estrita Bucket A/B/C (`tools/hsj/classify_assets.py` -> `work/hsj/asset_classification.json`):** `6,413` ativos visuais auditados via `agy-vision` PaddleOCR v4 ONNX + pranchas visuais (`0` violacoes em `assert_bucket_c_exclusions`):
  - **Bucket A (`UI_TEXT_ZH`):** **`66`** entradas (`36` stems unicos: `30` em `menusdir.DAT` & `Multimedia/menus/` [`60`], `5` em `Multimedia/Fight/Itf/`, `1` em `Sys.DAT::F-YESNO`), sendo `3` stems (`MEN_0001`, `MEN_9300`, `MEN_9304` × 2 = `6`) tambem arte 2D ilustrada.
  - **Bucket B (`ART_2D_4X_ELIGIBLE`):** **`288`** ativos exclusivamente 2D ilustrados (`231` `.JPG` de mapas pintados + `37` bustos de dialogo em `Sys.DAT` + `18` artes 2D em `menusdir.DAT`/`menus/` [`9` stems: `MEN_0002`, `MEN9001`, `MEN_9003`, `MEN4010..4015`] + `2` em `Fight/Itf/` [`ITF_0012`, `ITF_0210`]); total elegivel a `4x` = `294` (`288` B + `6` A+2D).
  - **Bucket C (`PIXEL_ART_1X_UNTOUCHABLE`):** **`6,059`** ativos `100%` travados em `1x` (`3,599` sprites `.SF2` de mapa + `1,876` sprites/FX em `16` `*dir.DAT` de combate + `185` animacoes de recuo `bakdir`/`Fight/Bak` + `91` pisos `Fight/flr` + `76` sprites soltos de combate + `102` chrome de menu + `32` chrome de batalha + `21` sprites/VFX de `Sys.DAT` + `77` stubs `0x0`).
- **Auditoria + Legendas Literarias EN dos `12` FMVs Bink (`tools/hsj/fmv_subtitles.py`):** todos os `12` `Multimedia/Mov/1.dat..12.dat` (`BIKi`, `44.1 kHz` estereo; `1..11.dat` em `640x480`, `12.dat` em `640x400`; `1.dat` `29.97 fps`, `10.dat` `15 fps`, demais `30 fps`; plus `Fight/video/move0002.bik` `640x480` `5.57s` sem texto) auditados por `ffprobe`, PaddleOCR v4 e transcricao visual `1:1`:
  - `3` CGs puros sem texto (`3.dat`, `4.dat`, `5.dat`).
  - `9` FMVs com texto chinês/creditos (`1.dat` splash Dynasty `1` cue, `2.dat` teaser caligrafico `2` cues, `6.dat` tutorial combate `36` cues, `7.dat` tutorial `寰神譜` `29` cues, `8.dat` tutorial alquimia `11` cues, `9.dat` prologo mural mitologico `8` cues, `10.dat` `敗陣` Game Over `1` cue, `11.dat` epilogo final + `終` `26` cues, `12.dat` creditos `11` cartelas) -> **`125` cues** validados e gravados em `traducao/hsj/fmv_subtitles_en.json` e `work/hsj/game/en/hsj_fmv_subtitles.json` (`0` overlaps, `0` CJK/non-ASCII).
