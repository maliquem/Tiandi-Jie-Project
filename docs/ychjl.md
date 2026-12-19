# `ychjl` — Especificação Técnica Medida (`天地劫序傳：幽城幻劍錄`, 2001 V2.0)

Finalidade: referência técnica de mídia, extração No-CD, PE32 e containers binários de `ychjl` V2.0.
Estado atual: Fase 1 concluída (`1.372` arquivos / `3.401.455.754 B` extraídos em `work/ychjl/game/`).
Próximo passo: traduzir o corpus em `traducao/ychjl/` (Claude Opus/Sonnet) e adaptar o proxy COM `IDirectDraw4` + loader `ddraw.dll` em `runtime/`.
Detalhes de localização, codecs de texto e `gametrans`: `docs/ychjl_localization.md`.

---

## 1. Mídia Original (`Jogos/`) e Merge No-CD (`work/ychjl/game/`)

Medido via `tools/ychjl/extract_discs.py` sobre `Jogos/Tiandi Jie Prequel Youcheng Huanjian Lu (天地劫序傳：幽城幻劍錄, 2001)/` (somente leitura) e registrado em `work/ychjl/extract_manifest.json`:

| Disco | Arquivo `.mdf` | Tamanho (B) | Setores (`2352 B`, Mode 1 `+16 B`) | Volume ID (PVD) | Data PVD | Papel na Extração |
| :--- | :--- | ---: | ---: | :--- | :--- | :--- |
| CD1 | `幽城幻劍錄CD1.mdf` | 764.835.120 | 325.185 (`diff=2`) | `CASTLE_V20_D1` | `2002-03-30 11:21` | Raiz Wise `Setup.exe` (`665.600.000 B`), `Logo.ico` (`2.238 B`), `autorun.inf` (`65 B`) |
| CD2 | `幽城幻劍錄CD2.mdf` | 764.828.064 | 325.182 (`diff=2`) | `CASTLE_V20_D2` | `2002-03-30 11:21` | Volume Wise `Setup.W02` (`665.600.000 B`) |
| CD3 | `幽城幻劍錄CD3.mdf` | 159.228.048 | 67.699 (`diff=2`) | `CASTLE_V20_D3` | `2002-03-30 11:21` | Volume Wise `Setup.W03` (`138.273.106 B`) |
| CD4 | `幽城幻劍錄CD4.mdf` | 753.418.512 | 320.331 (`diff=0`) | `CASTLE_V0004_PLAYDISK_5` | `2001-11-04 01:18` | PlayDisk (`204` arquivos: `194` `MultiMedia/Map/*.DAT`, `10` `MultiMedia/Mov/*.Dat`) |
| CD5 | `幽城幻劍錄CD5.mdf` | 207.380.544 | 88.172 (`diff=2`) | `200ETC` | `2002-01-14 09:39` | Bônus `Kalpa2_200.EXE` (`14.069.621 B`) + `118` extras; contém mesmo `RPG.exe` (`CRC32 0x96F835A0`) |

- Streams multi-volume Wise (`CD1..CD3`): total concatenado `1.469.473.106 B`, `wise_base_delta = 0x23D9B`, streams `raw-deflate` (`zlib wbits=-15`) + CRC32 LE.
- Instalador Wise extraído em `work/ychjl/game/`: `1.176` arquivos (`2.778.747.328 B`), `100%` validados por CRC32.
- Merge CD4 (`CASTLE_V0004_PLAYDISK_5`): `196` arquivos únicos adicionados (`622.708.426 B`: `186` `multimedia/Map/*.DAT` + `10` `multimedia/Mov/*.Dat`).
- Precedência V2.0 medida: `8` mapas existem no Wise V2.0 (`2002-03-30`) e no CD4 (`2001-11-04`) com bytes distintos; `RPG.exe` (`C_File.cpp`) prioriza disco local (`..\MultiMedia\Map\%s`), logo os `8` do CD4 foram descartados (`mp0802a.DAT`, `mp0802b.DAT`, `MP0803.DAT`, `MP0804.DAT`, `MP0805.DAT`, `mp0806.DAT`, `mp1101.DAT`, `mp1905.DAT`).
- Sem faixas CD-DA: trilha sonora fica em `.MP3`/`.WAV` e `Music.DAT`, tocada por `Bass.dll`.
- Árvore unificada final em `work/ychjl/game/`: `1.372` arquivos, `3.401.455.754 B`.

---

## 2. Binários e Hashes Verificados (`work/ychjl/game/`)

| Arquivo | Bytes | CRC32 | SHA-256 | Papel Medido |
| :--- | ---: | :--- | :--- | :--- |
| `exe/RPG.exe` | 462.848 | `0x96F835A0` | `8294839343b1a7845ddae31ed16216b05850efd39a742e5ca7701aadca97287f` | Executável MSVC6 (`ImageBase 0x00400000`, `EntryPoint 0x00452C19`, `2002-01-09 09:39:35` UTC) |
| `exe/Bass.dll` | 88.412 | `0x71E2FB8F` | `a696c391432ceb19b3f491cc63f01df1c918c87569186cf340f2f6c6b82da514` | Áudio BASS (comprimido `.petite`, `DSOUND`/`WINMM`/`MSACM32`) |
| `exe/binkw32.dll` | 291.328 | `0x67CDA78D` | `8f920bcbfc446fdf400408e55cd7b66dc30e9b7630457086e1cf2aa8481eaebb` | RAD Game Tools Bink (`BIKi`, `640×480` @ `30 FPS`) |
| `exe/ijl10.dll` | 137.728 | `0x4C234F48` | `c04f5ad4d3b34f7cbbb16853d924d005655035cd037af5b02d8c63fab02abea6` | Intel JPEG Library 1.0 (ordinals `#2`, `#3`, `#4`) |
| `Kalpa2.Dyn` | 2 | `0x1B12AC00` | `87b810070b7c739690268360ea392429368787010a558a1837643058d2437dce` | Marcador na raiz do jogo |
| `multimedia/Font/font24.fnt` | 992.952 | `0x772DA351` | `37ccd58694209b0dee4e2d6d1b6eca8e7bd56e9f21bf67f95bf53fdd98f291b7` | Fonte bitmap `13.791 × 72 B` (`24×24` 1bpp BE) |
| `multimedia/Sys/Namelist.lis` | 1.677 | `0x2D5E11A4` | `b0dc08a249243bf26836b385c3dfd537ed4e77a092ff7e7610d652e66263faea` | Tabela de `117` slots (`116` nomes) autoritativa V2.0 |
| `multimedia/Sys/Sys.dat` | 65.025.813 | `0x36FEEA8C` | `fef92575d7ff968ac73d85c745ff35c24add5e17e1ffbc4caca095ad66e6c3ea` | Container VFS de UI/sistema (contém cópia antiga de `NAMELIST.LIS`) |
| `multimedia/public/Shopitem.dat` | 36.936 | `0x1B67B1B1` | `19b97bdf26818aa7a9b0002e5b8d34d279bc91160882cb3c20fcfce80b45026d` | Tabela binária de lojas/itens (sem texto) |

---

## 3. Subsistemas Runtime Medidos (`RPG.exe`)

- Seções PE de `RPG.exe`: `.text` (`0x5EF85`), `.rdata` (`0x7A62`), `.data` (`0x51B65C` virtual / `0x8000` raw), `.rsrc` (`0x3A0`).
- Imports (`8` DLLs): `KERNEL32.dll` (`72`), `USER32.dll` (`30`), `BASS.dll` (`22`), `WINMM.dll` (`9`), `binkw32.dll` (`9`), `ijl10.dll` (`3`), `DDRAW.dll` (`1`: `DirectDrawCreate`), `SHLWAPI.dll` (`1`: `SHGetValueA`).
- Zero `GDI32.dll` e zero `ADVAPI32.dll`: não usa GDI para texto nem abre chaves de registro do jogo (`SHGetValueA` lê apenas CPU/VRAM para log).
- Sem DRM comercial: checagem de CD em `0x00402A10..0x00402AA8` usa `GetDriveTypeA` buscando `DRIVE_CDROM` com `%c:\MultiMedia\Mov` (`0x004683B0`); não usa `GetVolumeInformationA`.
- Vídeo e DirectDraw4: resolução interna `640×480` 16-bit (`RGB555` blitter `0x0044B840..0x0044C715`, `RGB565` blitter `0x0044CB06..0x0044DAA0`), `IDirectDraw4` (`0x00405BD0`), `_BinkCopyToBuffer@28` (`BINKSURFACE555`/`565`).
- Timer lógico (`0x00404A70..0x00404D25`): tick base `100 Hz` (`10 ms` via `timeSetEvent`), loop normal a `20 Hz` (`0x00401930`) e playback Bink a `50 Hz` (`0x004018E0`).

---

## 4. Formatos `.DAT` e Política de Texturas `.SF2`

- Distribuição real de arquivos `.dat` no jogo (`359` arquivos):
  - `348` containers VFS `.DAT` (`tools/ychjl/dat_codec.py`): cabeçalho de **`49 B` (`0x31`)** (`ver=1`, `flag1=1`, `toc_end_quirk`, `flag2=1`, `top_count`, nome CP950 `25 B`, `first_off=0x31`) + entradas TOC de **`39 B`** (suporte plano e recursivo `*Dir`), validados com `100%` SHA-256 round-trip.
  - `10` vídeos `BIKi` (`multimedia/Mov/1.Dat..10.Dat`, `640×480` @ `30 FPS`).
  - `1` tabela binária `multimedia/public/Shopitem.dat` (`36.936 B`).
- Política decidida para sprites `.SF2` (`magic SF2\x05`, payload a partir de `0x217C`):
  - `4×` upscale + OCR/localização: UI, retratos, painéis e CGs (`MenusDir`, `ITF*`, `SYS.Dat`, `BakDir`, `EVENT*.SF2`).
  - `0×` (nativo preservado): sprites pixel-art de combate e mapa (`AttDir`, `EffDir`, `DefDir`, `FlrDir`, `ng*/nb*.SF2`).
