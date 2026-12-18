# Plano Mestre — Tiandi Jie Project
Plano tecnico de modernizacao (Win11, No-CD, 1080p/4K, CRT, 60 FPS) e traducao ZH -> EN da trilogia Tiandi Jie.
Estado atual: Fase 4A de `smzz` concluida (Fase 3B.2 commitada em `1ebd019`; codec lossless `SAF\x05` `tools/smzz/saf_codec.py` + `localize_saf.py` com `264/264` round-trips originais + `51/51` `en/` 100% lossless em `RGB555`; auditoria completa de `1.456` `.SAF` + `25` `.MOV` em `docs/smzz_textures.md` separando Bucket A = `51` texturas com texto, Bucket B = `92` artes 2D ilustradas c/ call sites `CSaf` mapeados, Bucket C = `1.315` sprites/pixel art travados em `0x`; **100% do Bucket A (`51/51` `.SAF`: `15` `Misc/` + `36` `Stage/*/TANM_00..35.SAF`) traduzido `ZH -> EN` em `work/smzz/game/en/`**, validado no `agy-vision` e em smoke headless `Sm_win2.exe --headless --lang=en --qa-dump`; `16/16` C++ + `22/22` Python testes verdes). Jogo ativo: `smzz` (1999).
Proximo passo: Fase 4B de `smzz` — upscale HD `4x` **APENAS** nas `92` artes 2D ilustradas do Bucket B composto nativamente no `D3D11Presenter` + legendas EN em runtime sobre os `11` `.MOV` com texto, seguida da Fase 5 (QA deterministico `agy-vision`).

## 1. Decisoes fechadas (decisao dela, 2026-12-18)
- Escopo e ordem: cronologica, um jogo por vez — 1) `smzz` (1999, Shenmo Zhizun Zhuan), 2) `ychjl` (2001, Youcheng Huanjian Lu), 3) `hsj` (2002, Huan Shen Jie).
- Idioma: chines (`zh`) -> ingles (`en`), alta qualidade editorial em texto e texturas que precisam de traducao.
- Orquestracao: Gemini com **Carbon** liderando o projeto.
- Modelos na traducao: usar **Opus** e **Sonnet** primeiro (cota completa disponivel); quando a cota acabar, fazer fallback para **Neon** e **Hydrogen** retomando dos checkpoints do `gametrans`.
- Toolchain de localizacao: `gametrans` (serie compartilhada `traducao/serie/` + projeto por jogo) + `agy-vision` (QA deterministico `L10N_*` + OCR).
- Modernizacao obrigatoria: Windows 11 sem montar CDs, **widescreen real 16:9 sem esticar a imagem** (expansao real de viewport horizontal em 1080p e 4K; centralizacao sem stretch em telas/cutscenes fixas 4:3), suporte a shaders CRT e 60 FPS preservando velocidade logica.
- Politica visual de texturas: **upscale HD apenas em arte 2D ilustrada** (retratos `Face/`, ilustracoes/CGs pintados), **proibido fazer upscale em pixel art / sprites / tiles**.

## 2. Inventario local (medido em 2026-12-18)
- `Jogos/Tiandi Jie Shenmo Zhizun Zhuan (天地劫：神魔至尊傳, 1999)/`: `天地劫神魔至尊传CD1..2.{mdf,mds}` (2 CDs).
- `Jogos/Tiandi Jie Prequel Youcheng Huanjian Lu (天地劫序傳：幽城幻劍錄, 2001)/`: `幽城幻劍錄CD1..5.{mdf,mds}` (5 CDs) + `Manual.pdf` + `Manual Images.zip`.
- `Jogos/Tiandi Jie Gaiden Huan Shen Jie (天地劫外傳：寰神結, 2002)/`: `寰神结CD1..4.{mdf,mds}` (4 CDs) + `寰神结台版1.06E补丁.7z` + `Manual.pdf` + `Manual Images.zip`.
- `traducao/serie/`: `series.redb`, `biblia_serie.md`, `glossario_serie.md` criados via `gametrans::series_init` (`slug=tiandi-jie`, `zh -> en`).

## 3. Medicoes confirmadas (`smzz`, `docs/smzz.md`) e hipoteses para `ychjl`/`hsj`
- Encoding (`smzz` confirmado): **Big5 / CP950** puro (edicao taiwanesa v1.00.000); renderizacao 100% por software via `Misc/Tfont.dat` (`330,984 B` = `13,791` glifos `12x12` 1bpp BE, com ASCII `< 0x80` half-width `6x12` nativo nos primeiros 256 slots — zero dependencia de locale chines no Windows 11).
- Video (`smzz` confirmado): framebuffer interno **`320x200` @ 16-bit `RGB555`** (`CDib16`, `pitch = 640 B`, videos Bink `BIKf` `320x200` @ 15 FPS), apresentado via `DirectDrawCreate` (`Swordman.exe`) ou `GDI32!StretchDIBits` (`Sm_win1.exe` 1x `320x200` / `Sm_win2.exe` 2x `640x400`). (`ychjl`/`hsj` provavelmente `640x480` 16-bit — medir na Fase 1 deles.)
- Protecao de CD (`smzz` confirmado): **zero DRM comercial**; apenas checagem `GetDriveTypeA == DRIVE_CDROM` + `GetVolumeInformationA == "SWORDMAN_2"` em `0x004129A0` e leitura de `HKLM\SOFTWARE\漢堂資訊\天地劫\1.00.000` em `0x00403169`. (`hsj` ainda deve ser medido para StarForce/SafeDisc.)
- Taxa de quadros (`smzz` confirmado): **`25.0 FPS` fixos** (`WINMM!timeSetEvent` com `uDelay = 40 ms` em `0x0044F695` e `cmp eax, 25` em `0x0044F6B0`). Exige presenter/interpolacao a 60 Hz desacoplado do tick logico de `25 Hz` para nao acelerar a jogabilidade em `2.4x`.
- Referencias externas conhecidas a investigar se util: `CastleReforge` (`ychjl`), `RPGViewer` (formatos Han-Tang), wrappers DirectDraw (`cnc-ddraw` / `dgVoodoo2` / `DxWnd`) e pipeline de shaders CRT.

## 4. Fases (executadas 1 jogo por vez: `smzz` -> `ychjl` -> `hsj`)
| Fase | Estado (`smzz`) | Entrega |
| :--- | :--- | :--- |
| 0. Bootstrap do projeto | Pronta | `.gitignore`, `README.md`, `AGENTS.md`, `docs/PLANO.md`, `traducao/serie/` (`series_init`) |
| 1. Extracao e diagnostico | Pronta | `CD1..2` extraidos em `work/smzz/{cd1,cd2}`, merge No-CD em `work/smzz/game/` (`2,270` arqs) e ficha completa em `docs/smzz.md` |
| 2A. Runtime moderno Win11 | Pronta | `runtime/smzz/` (`ddraw.dll` PE32 `0x014C` + `smzz_runtime.ini` em `work/smzz/game/`): No-CD + registro virtual + Big5->UTF-16 + presenter D3D11 1080p/4K 60 Hz (PAR `1:1.2`, sharp-pixel + CRT) + `--qa-dump` + mapa `docs/smzz_widescreen.md`; suite `smzz_runtime_tests.exe` 4/4 OK |
| 2B. Widescreen real `428x200` | Pronta | `runtime/smzz/src/widescreen_patch.{h,cpp}` + `hooks.cpp`: 41 sitios `.text` + 5 hooks pre-draw `vtable[1]` `.rdata` (`CLayerManager`, `CMessageBox`, `CMlevPro`, `CMisBri`, `CMapView`) verificados em `Sm_win2.exe`, transicao dinamica `428x200` (16:9) <-> `320x200` (4:3 pillarbox) sem corte de UI/retratos, clamp pre-draw de mapas `< 428 px`, Bink D3D11 lock-safe sem flicker, `--headless`; suite `13/13` OK + smoke Bink 4:3 real (`docs/smzz_widescreen.md`) |
| 3A. Toolchain texto/fonte + Passo 1 | Pronta | `docs/smzz_localization.md`, `tools/smzz/` (round-trip `SHA-256` `80 .MSG` + `40 .DAT`, `10/10` OK), `traducao/smzz/{font_atlas.png,font_widths.json}`, `gametrans` `traducao/smzz/` (`178` cenas, `5.294` linhas) + Passo 1 (`biblia_serie.md`, `glossario_serie.md`, `89` termos travados em `series.redb`) |
| 3B.1. VWF + Hook `.EXE` + Overlay `en/` + Onda 1 | Pronta | `runtime/smzz/src/l10n_hook.{h,cpp}` (`CFont` VWF `95/95` + `en/` overlay + `47` strings `.EXE` em RAM, `16/16` OK), `45/178` cenas (`1.431` linhas: `100%` `.EXE`, `40 .DAT`, `Misc/*.MSG`, `Stage00..01`, `Rpg00..01`) aprovadas (`124` termos travados), `work/smzz/game/en/` empacotado com `0` erros |
| 3B.2. Onda 2 `ZH -> EN` (`133` cenas `.MSG`) | Pronta | `178/178` cenas (`5.294/5.294` linhas, `100%`) aprovadas no `gametrans` (`0` hard errors Rust lint), `147` termos travados em `series.redb` (`149` em `smzz`), repack `100%` em `work/smzz/game/en/` (`80/80 .MSG`, `40/40 .DAT`, `47/47` `.EXE`, `0` erros `cmd_validate`), `16/16` C++ + `11/11` Python OK + smoke headless EN/VWF validado (`work/smzz/_diag/qa_l10n_smoke/`) |
| 4A. Codec `.SAF` + Auditoria OCR + Bucket A (`smzz`) | Pronta | `docs/smzz_textures.md`, `tools/smzz/{saf_codec,localize_saf,test_smzz_saf_codec}.py` (`264/264` originais + `51/51` `en/` round-trips lossless `RGB555`), auditoria de `1.456` `.SAF` + `25` `.MOV`, `51/51` `.SAF` do Bucket A (`15` `Misc/` + `36` `TANM_00..35.SAF`) traduzidos `ZH -> EN` em `work/smzz/game/en/`, validados no `agy-vision` + smoke headless `Title.saf`; `16/16` C++ + `22/22` Python OK |
| 4B. Upscale HD `4x` Bucket B + Legendas `.MOV` (`smzz`) | Proximo | Upscale HD `4x` **APENAS** nas `92` artes 2D ilustradas do Bucket B (`Face/`/`Camp/`/`Shop/`/`MAP_VIE`/`Title`/`GAMEOVER`) composto nativamente no `D3D11Presenter` + legendas EN sobre os `11` `.MOV` com texto, seguido da Fase 5 (QA deterministico `agy-vision`) e depois `ychjl` e `hsj` |

## 5. Decisoes arquiteturais adicionais (2026-12-18)
- **Proporcao de tela (FECHADO):** **Widescreen real (16:9) sem esticar a imagem** — expandir o viewport horizontal da engine/camera (ex.: em `smzz`, base `320x200` PAR `1:1.2` -> `426x200` / `428x200` PAR `1:1.2` para 16:9 nativo em `1920x1080` e `3840x2160`), mantendo telas fixas 4:3, menus estaticos e videos Bink `320x200` sem deformacao/stretch.
- **Escopo de texturas e upscale (FECHADO):** traduzir todas as texturas com texto (`gametrans` + `agy-vision`) e aplicar **upscale HD somente em arte 2D ilustrada** (retratos `Face/`, splash/CGs pintados), **nunca em pixel art, sprites de personagens/inimigos ou tiles de mapa**.
- **Runtime Win11 / 60 FPS:** wrapper/DLL hook + patch cirurgico de viewport/camera sobre o executavel original (`Sm_win2.exe` / `Swordman.exe`), com presenter GPU D3D11/OpenGL a 60 Hz + shaders CRT.
- **Papeis Opus/Sonnet na Fase 3 (`gametrans`):** definir no inicio da Fase 3 (`providers_config` vs sessoes locais; sugestao padrao: Opus para Biblia/Glossario + Passo 1/cenas-chave e Sonnet para Passo 2 volume + Passo 3 auditoria).
