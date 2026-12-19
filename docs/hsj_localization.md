# Mapa Binario de Texto, Fontes e Localizacao — `hsj` (`天地劫外傳：寰神結`, 2002 + Patch `1.06E`)
Auditoria binaria dos formatos textuais, fontes bitmap, pipeline loss-less `tools/hsj/` e fundacao `gametrans` (`traducao/hsj/`) para localizacao `ZH -> EN`.
Estado atual: **Fase 3B.2 + Fase 4A + Fase 4B Grafica concluidas — `100%` do corpus textual (`373/373` cenas / `8,205` entradas), `100%` das legendas dos `12` FMVs Bink (`9/12` com texto / `125` cues), `66/66` `.SF2` Bucket A redesenhados `ZH -> EN` (`0` CJK residual no PaddleOCR v4 ONNX + QA visual aprovado) e Pack HD `4x` exclusivo 2D (Bucket B = `57` `.SF2` + `6` hibridos `ZH` + `6` hibridos `EN` + `231` `.JPG` deduplicados por SHA-256 em `196` unicos, `0%` nos `6,059` ativos Bucket C)**; suite `tools/hsj/` `100%` verde.
Proximo passo: decidir rota limpa para `Rpg_clean.exe` (Fase 2A comprovou dependencia de drivers kernel + DPM em `v1.00` e `v1.06E`) e integrar runtime `ddraw.dll` com overlay VWF, `hsj_fmv_subtitles.json` e `hd/bucket_b_manifest.json`.
Detalhes tecnicos de midia e StarForce `v3.03.017`: `docs/hsj.md`.

## 1. Superficie Textual Auditada (`work/hsj/game/`, `v1.06E`)

| Superficie | Arquivos | Entradas Ativas | Chars CJK | Codec / Round-trip | Escopo `ZH -> EN` |
| :--- | ---: | ---: | ---: | :--- | :--- |
| `Multimedia/Map/Dat/Mp*.msg` (soltos `1.06E`) | `225` | `5,943` (`+27,947` vazios preservados; `3,868` com falante) | `137,286` | `tools/hsj/msg_codec.py` (`225/225` SHA-256 OK) | Dialogos principais (`312` cenas `msg_*`, categoria `dialogo`) |
| `Multimedia/Map/Dat/Dat.dat` (`.MSG` empacotados) | `227` internos | `0` exclusivos reais (`225` sombreados pelo `1.06E` + `2` testes dev `TEST.MSG`/`TEST1.MSG`) | `0` | `tools/hsj/dat_codec.py` + `msg_codec.py` (`227/227` SHA-256 OK) | Somente verificacao loss-less; testes dev excluidos |
| `Multimedia/Sys/Sys.DAT::NAMELIST.LIS` | `1` interno | `97` (`102` slots, indices `1..97`) | `262` | `msg_codec.py::parse_lis_bytes` (`SHA-256` OK) | Nomes de falantes (`3` cenas `lis_*`, categoria `sistema`) |
| `Multimedia/Sys/Sys.DAT::PROMPT.LST` | `1` interno | `56` (`57` slots, indices `0..55`) | `612` | `msg_codec.py::parse_lis_bytes` (`SHA-256` OK) | Diario de objetivos da campanha (`2` cenas `lis_*`, categoria `sistema`) |
| `Multimedia/public/*.ENC` + `*.DAT` (user-facing) | `5` pares (`Ail2`, `Api`, `Firttech`, `Magiccon`, `Battlegb`) | `2,109` | `28,783` | `tools/hsj/enc_codec.py` (`XOR (i % 255)`, pares `.ENC`+`.DAT` sincronizados `SHA-256` OK) | Itens, personagens, tecnicas, condicoes, cenarios (`56` cenas `enc_*` em `dialogo`: `39` `ail2`, `4` `api`, `7` `firttech`, `4` `magiccon`, `2` `battlegb`) |
| `Multimedia/public/*.ENC` + `*.DAT` (internos/numericos) | `14` `.ENC` (`Enemy_ai`, `Layoutgr`, `Layoutg`, `LayoutTeam`, `Levelup`, `Magictb`, `Miscinfo`, `Refinek`, `Refinet`, `Shopitem`, backups) | `0` user-facing | `0` | `enc_codec.py` (`19/19` XOR OK; `12/12` pares `.DAT`/`.ENC` exatos) | Excluidos do corpus (labels de debug/tabelas numericas) |
| `Exe/Rpg.exe` (`v1.06E`) | `1` | `0` (aguarda unpack StarForce Fase 2) | `0` | `tools/hsj/exe_strings.py` (guarda StarForce ativa) | Adicionar apos `Rpg_clean.exe` na Fase 2 |
| **Total ativo no corpus `1.06E`** | **`232` fontes** | **`8,205`** | **`166,943`** (`223,822` chars totais) | **`0` falhas de round-trip em `243` VFS `.DAT` + `225` `.MSG` + `19` `.ENC`** | **`373` cenas (`368` `dialogo` [`312` `msg_*` + `56` `enc_*`] + `5` `sistema` [`3` `NAMELIST.LIS` + `2` `PROMPT.LST`]), `373/373` `revisado` (`0` `pendente`)** |

## 2. Formatos `.MSG`, `.EVE` e `.LIS`/`.LST`
- **`.MSG` (`Mp*.msg`):** header `8 B` (`num_groups = 130`, `first_group_offset = 2088`) + diretorio `130 × 16 B` (`group_offset, line_count, reserved, group_byte_size`) + blocos de grupo (`uint32 flags` + `uint32 line_offsets[line_count]` absolutos + payloads CP950 terminados em `0x00 0x02`, quebra de linha `0x00 0x01`).
- **Tags inline de largura zero medidas nos `225` `.MSG`:** `/s` (`1,251`, velocidade lenta), `/n` (`1,251`, velocidade normal), `=0` (`557`, cor padrao), `=b` (`403`, azul), `=r` (`155`, vermelho), `/t` (`94`, item de escolha), `/q` (`40`, fim de escolhas), `/z` (`23`, sim/nao). Largura maxima medida em fonte `20×20` no original ZH: `460 px` (`23` CJK); orcamento conservador adotado: `500 px`.
- **Atribuicao de falantes via `.EVE` (diferenca medida vs `ychjl`):** em `hsj`, o opcode de dialogo no `.EVE` e **`0x05`** (`12 B`: `uint32 op=0x05`, `uint8 speaker_id`, `uint8 expr`, `uint8 side`, `uint16 line_idx`, `uint16 res`, `uint8 mode`), e nao `0x33` como em `ychjl`. Precedencia: `11` `Mp*.eve` soltos do `1.06E` sobrescrevem os `230` `MP*.EVE` de `Dat.dat`, cruzando `speaker_id` com `Sys.DAT::NAMELIST.LIS` -> **`3,868 / 5,943` (`65.1%`)** falas com falante verificado.
- **`.LIS` / `.LST` (`Sys.DAT::NAMELIST.LIS` e `Sys.DAT::PROMPT.LST`):** header `28 B` (`version=1, gw=24, gh=24, count, 0, file_len-24, 0`) + tabela `count × uint32` de offsets absolutos + strings CP950 terminadas em `0x00 0x02`.

## 3. Schemas `Multimedia/public/*.ENC` + `*.DAT` (`XOR (i % 255)`)
- Cifra exata verificada: `ENC[i] = DAT[i] ^ (i % 255)` (periodo **`255`**, nao `256`).
- No `repack`, `tools/hsj/cli.py` grava **sempre o par `.ENC` e `.DAT` sincronizado** (`repack_enc_and_dat_bytes`) para manter compatibilidade total caso `Rpg.exe` leia um ou outro.
- Nota de limpeza: `6` campos `name` originais (`Ail2` `r0412/r0415/r0416/r0417/r0421`, `Battlegb` `r0049`) tinham `\r\n` residual no fim; `extract` limpa `.rstrip("\r\n")` no corpus preservando round-trip 100% byte-identico no codec binario.

| Tabela (`.ENC` + `.DAT`) | Tamanho | Stride | Registros | Campos Textuais | Entradas Extraidas | Escopo |
| :--- | ---: | ---: | ---: | :--- | ---: | :--- |
| `Ail2` | `1,037,120 B` | `926 B` | `1,120` | `name` (`+0x000`, `20 B`, max `19 B`), `desc` (`+0x188`, `300 B`, max `299 B`) | `1,525` (`835` + `690`) | User-facing (`gametrans`) |
| `Api` | `1,273,696 B` | `848 B` | `1,502` | `name` (`+0x00C`, `20 B`, max `19 B`) | `141` | User-facing (`gametrans`) |
| `Firttech` | `1,019,760 B` | `560 B` | `1,821` | `name` (`+0x004`, `20 B`, max `19 B`), `desc` (`+0x17C`, `108 B`, max `107 B`) | `248` (`163` + `85`) | User-facing (`gametrans`) |
| `Magiccon` | `32,000 B` | `64 B` | `500` | `name` (`+0x004`, `20 B`, max `19 B`) | `139` | User-facing (`gametrans`) |
| `Battlegb` | `6,204 B` | `94 B` | `66` | `name` (`+0x018`, `32 B`, max `31 B`) | `56` | User-facing (`gametrans`) |
| `Enemy_ai` | `15,848 B` | `56 B` | `283` | `name` (`+0x004`, `20 B`) | `142` (ignorado) | Debug interno |
| `Layoutgr` / `Layoutg` | `130,556 B` / `20,828 B` | `508 B` | `257` / `41` | `name` (`+0x044`, `40 B`) | `192` / `33` (ignorado) | Debug interno |

## 4. Fontes Bitmap (`Multimedia/Font/*.fnt`) e `font_widths.json`
- Todas as 3 fontes usam a tabela HanTang de **`13,791` glifos** (256 ASCII + 13,535 Big5), 1bpp MSB-first (`3 B`/linha), com **`0` glifos ASCII imprimiveis vazios** (`0x21..0x7E`).

| Fonte | Tamanho | Grade / Bytes por Glifo | Avanco Fixo (ASCII / CJK) | Max `ink_x` ASCII | Papel |
| :--- | ---: | :--- | :--- | ---: | :--- |
| `font20.fnt` | `827,460 B` | `20×20` (`60 B`) | `10 px` / `20 px` (`line_step=22`) | `8` (`0` overflows) | Fonte primaria de dialogo (`font_atlas.png` + `font_widths.json`) |
| `sfont20.fnt` | `827,460 B` | `20×20` (`60 B`) | `10 px` / `20 px` (`line_step=22`) | `10` (`'A'` toca `x=10`) | Fonte de dialogo/UI sombreada/alternativa (auditada em `fonts.sfont20`) |
| `Font24.fnt` | `703,341 B` | `24×17` (`51 B`) | `12 px` / `24 px` (`line_step=19`) | `7` (`0` overflows) | Fonte larga/UI compacta vertical (auditada em `fonts.Font24`) |

- Exportado em `traducao/hsj/{font_atlas.png, font_widths.json}` (espelhado em `traducao/hsj/.gametrans/`), com larguras VWF recomendadas para todas as 3 fontes e tabela `tag_widths_px` zerando `=0`, `=b`, `=r`, `/s`, `/n`, `/t`, `/q`, `/z`, `#c%x`.

## 5. Toolchain `tools/hsj/` e Projeto `gametrans` (`traducao/hsj/`)
- Comandos CLI verificados (`python -m tools.hsj.cli <cmd>`): `extract-discs`, `verify-roundtrip`, `export-font` (espelha `font_widths.json` e `font_atlas.png` atomicamente em `.gametrans/`), `extract`, `merge-export` (rejeita `line_id` duplicado/desconhecido e grava atomicamente via `.tmp`), `validate`, `repack` (espelha automaticamente todo `Multimedia/Map/Dat/*.msg` traduzido tambem na entrada correspondente case-insensitive de `Multimedia/Map/Dat/Dat.dat`), `inspect-exe`.
- Suite `unittest`: `python -m unittest tools.hsj.test_hsj_pipeline -v` -> **`16/16` OK** (inclui `test_repack_mirrors_loose_msg_into_dat_vfs`, `test_merge_export_atomic_and_duplicate_rejection` e verificacao de espelhamento `.gametrans/font_widths.json` em `export-font`, alem de round-trip completo de `243` VFS `.DAT` + `225` `.MSG` + `227` `.MSG` empacotados + `2` `.LIS`/`.LST` + `19` `.ENC`, falantes `.EVE` `0x05`, 3 fontes, `repack` nao-destrutivo e higiene do corpus).
- Projeto `gametrans` (`traducao/hsj/.gametrans/project.redb`): slug `hsj`, `source_lang = zh`, `target_langs = ["en"]`, vinculado a `traducao/serie/series.redb` (`series_slug = tiandi-jie`, **`188` termos travados da trilogia herdados** + **`57` termos de `hsj`** (`245` linhas em `glossario.md`) + **`15` perfis de voz literaria** em `biblia.md`, com `蕭熇` unificado como `Xiao Hao`), perfil de insercao em `traducao/hsj/.gametrans/insertion_profile.toml` e **`373/373` cenas em `revisado` (`0` `pendente`, `0` `traduzido`)**.
- Cobertura fechada `100%` (`revisado`, `0` hard errors `text_lint`, `0` issues `validate`, `0` CJK residual, `0` non-ASCII, `0` tag mismatches):
  - `5/5` cenas `sistema` (`100%` `lis_*`, `153` entradas): `NAMELIST.LIS_p001..003` (`97` falantes, `<= 140 px`) + `PROMPT.LST_p001..002` (`56` prompts, `<= 480 px`).
  - `56/56` cenas `enc_*` (`100%` das tabelas user-facing, `2,109` entradas): `ail2` (`39`), `api` (`4`), `battlegb` (`2`), `firttech` (`7`), `magiccon` (`4`).
  - `312/312` cenas `.MSG` (`100%` dos `225` arquivos `Mp*.msg`/`MP*.MSG`, `5,943` falas, `<= 500 px`, tags `/s /n =0 =b =r /t /q /z` 100% preservadas): Onda 1 (`24` cenas, `Mp0000..Mp0107`) + Onda 2 FINAL (`288` cenas, `MP0204a..MP2106b` e `Mp0108..Mp3001`).
- Repack final validado em `work/hsj/game/en/` (`work/hsj/exports/hsj_en.json` -> `traducao/hsj/extracted/translations_en.jsonl`, `8,205` linhas): `225/225` `.MSG` soltos + `Multimedia/Map/Dat/Dat.dat` espelhado (`225/225` entradas `.MSG` byte-identicas aos arquivos soltos) + `5/5` pares `.ENC`/`.DAT` sincronizados (`XOR (i % 255)`) + `Multimedia/Sys/Sys.DAT` (`NAMELIST.LIS` + `PROMPT.LST`) + `hsj_fmv_subtitles.json` (`125` cues sincronizados com `traducao/hsj/fmv_subtitles_en.json`).

## 6. Fase 4A — Texturas `.SF2` (Bucket A/B/C) e Legendas dos `12` FMVs Bink
- **Codec `.SF2` (`tools/hsj/sf2_codec.py`):** `5,870/5,870` `.SF2` nos `243` `.DAT` + `312/312` soltos com round-trip SHA-256 `100%` byte-identico e suporte a troca de frame RGBA (`replace_sf2_frame_rgba`).
- **Classificacao (`tools/hsj/classify_assets.py`):** `6,413` ativos visuais — **Bucket A = `66`** (`36` stems unicos com texto ZH assado: `30` menus + `5` `Fight/Itf` + `1` `Sys.DAT::F-YESNO`), **Bucket B = `288`** (exclusivamente arte 2D ilustrada `4x`: `231` `.JPG` de mapas + `37` bustos `Sys.DAT` + `18` artes 2D de menu + `2` `Fight/Itf`), **Bucket C = `6,059`** (`1x` intocavel, `0` violacoes).
- **Legendas Bink (`tools/hsj/fmv_subtitles.py` -> `traducao/hsj/fmv_subtitles_en.json` + `work/hsj/game/en/hsj_fmv_subtitles.json`):** todos os `12` `Multimedia/Mov/1.dat..12.dat` auditados; `9/12` com texto (`1.dat`, `2.dat`, `6.dat`–`12.dat`) receberam **`125` cues** literarios EN alinhados a `biblia.md` e `glossario.md` (`0` overlaps, `0` CJK, `0` non-ASCII).

## 7. Fase 4B — Localizacao Grafica Bucket A (`66/66`) e Pack HD `4x` Exclusivo 2D (Bucket B)
- **Redesenho `ZH -> EN` (`tools/hsj/localize_bucket_a_sf2.py`):** todos os **`66/66` `.SF2` Bucket A (`36` stems unicos / `414` frames re-empacotados)** gerados nao-destrutivamente em `work/hsj/game/en/`:
  - `30` stems de menu gravados byte-identicos em `Multimedia/menusdir.DAT` e soltos em `Multimedia/menus/*.SF2` (incl. animacao completa de `74` frames do titulo `MEN_9300` alinhada a `0.00 px` com `MEN_9301..9303`, orbes `MEN_6B01..6B05` `Xun/Lie/Shen/Mo/Hun`, nomes da equipe `MEN_0004` e splash `MEN_9304`).
  - `5` stems de combate soltos em `Multimedia/Fight/Itf/` (`ITF_0020`, `ITF_0025`, `ITF_0030`, `ITF_0053`, `ITF_0400`).
  - `1` stem em `Multimedia/Sys/Sys.DAT::F-YESNO.SF2` (`Yes / No`) mesclado de forma idempotente preservando `NAMELIST.LIS` (`97` entradas EN) e `PROMPT.LST` (`56` entradas EN) com `0` CJK (ordem obrigatoria: rodar `tools/hsj/localize_bucket_a_sf2.py` **apos** `python -m tools.hsj.cli repack`, pois `cli.py repack` remonta `Sys.DAT` a partir do original).
  - **Gate `agy-vision` PaddleOCR v4 (`onnx_full`) + QA visual:** `221/221` frames unicos re-decodificados diretamente dos `66` binarios finais em `work/hsj/game/en/` auditados com **`0` vazamentos CJK reais** e aprovacao visual integral nas `4` pranchas comparativas `[ZH | EN]` em `work/hsj/_diag/bucket_a_qa/`.
- **Pack HD `4x` Exclusivo 2D (`tools/hsj/build_hd_pack.py` -> `work/hsj/game/hd/bucket_b_manifest.json`):**
  - Bloqueio matematico via `classify_assets.assert_bucket_c_exclusions`: **`0` dos `6,059` ativos Bucket C** (pixel art, sprites de combate/mapa, `bakdir.dat`, `flrdir.dat`, efeitos, cursores) tocados.
  - **`69` entradas `.SF2` `4x`** (`57` Bucket B [`37` bustos `Sys.DAT` + `18` artes 2D de menu incl. `MEN4010..4015` + `2` `Fight/Itf`] + `6` hibridos `ZH` + `6` hibridos `EN` [`MEN_0001`, `MEN_9300`, `MEN_9304` em `hd/sf2_en/` com fingerprints canonicos duplos `zh` + `en`]), com deduplicacao SHA-256 dos espelhos `menusdir.DAT`/soltos.
  - **`231` backdrops `.JPG` de mapa** registrados com deduplicacao SHA-256 (`196` unicos + `35` duplicados compartilhando o mesmo `hd_dir` `<c_slug>__<e_slug>`) e ladrilhamento `512x512 1x -> <=2048x2048 4x` (mantendo `MP0701` `4288x1008` [`17152x4032 @ 4x`] e `MB1309` `4096x2544` [`16384x10176 @ 4x`] abaixo do teto D3D11 de `16,384 px`); starter gerado com `--jpg-mode starter` e modo `--jpg-mode all` pronto.
- **Testes (`tools/hsj/test_hsj_bucket_a_and_hd.py`):** suíte completa `python -m unittest discover -s tools/hsj -v` `100%` verde.
