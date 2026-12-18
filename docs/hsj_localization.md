# Mapa Binario de Texto, Fontes e Localizacao — `hsj` (`天地劫外傳：寰神結`, 2002 + Patch `1.06E`)
Auditoria binaria dos formatos textuais, fontes bitmap, pipeline loss-less `tools/hsj/` e fundacao `gametrans` (`traducao/hsj/`) para localizacao `ZH -> EN`.
Estado atual: **Fase 3A concluida** (`8,205` entradas / `166,943` chars CJK / `223,822` chars totais extraidos com `0` Mojibake, `0` vazamentos `.sf2`/`.wav`/`.mp3`, `0` erros de validacao; round-trip `SHA-256` 100% byte-identico em todos os binarios; `14/14` testes `unittest` verdes; projeto `hsj` inicializado e indexado em `traducao/hsj/.gametrans/project.redb` vinculado a `traducao/serie/series.redb`, com Biblia propria de `hsj` sincronizada e `373/373` cenas em `pendente`).
Proximo passo: **Fase 3B** — traducao literaria `ZH -> EN` das `373` cenas no `gametrans` usando Claude Opus/Sonnet (nenhuma cena foi traduzida neste ciclo), e inclusao das strings `.data` de `Rpg_clean.exe` apos o unpack StarForce na Fase 2.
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
| **Total ativo no corpus `1.06E`** | **`232` fontes** | **`8,205`** | **`166,943`** (`223,822` chars totais) | **`0` falhas de round-trip em `243` VFS `.DAT` + `225` `.MSG` + `19` `.ENC`** | **`373` cenas (`368` `dialogo` [`312` `msg_*` + `56` `enc_*`] + `5` `sistema` [`3` `NAMELIST.LIS` + `2` `PROMPT.LST`]), `100%` `pendente`** |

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
- Comandos CLI verificados (`python -m tools.hsj.cli <cmd>`): `extract-discs`, `verify-roundtrip`, `export-font`, `extract`, `validate`, `repack`, `inspect-exe`.
- Suite `unittest`: `python -m unittest tools.hsj.test_hsj_pipeline -v` -> **`14/14` OK** (cobre tags `.MSG` e limites de buffer `.MSG`/`.EVE`, periodo XOR `255`, wordwrap/orcamentos sem falso-positivo em texto literal com `/` ou `=`, `_va_to_file_offset` rejeitando cauda BSS, testes diretos de `extract_discs.py` [ISO Mode 1 + Wise script/manifesto/CRC32/traversal], manifesto `1.06E`, auditoria StarForce + backup, round-trip completo de todos os `243` VFS `.DAT` + `225` `.MSG` + `227` `.MSG` empacotados + `2` `.LIS`/`.LST` + `19` `.ENC`, falantes `.EVE` `0x05`, 3 fontes, `repack` nao-destrutivo com sincronizacao `.ENC`+`.DAT` + `Sys.DAT` + validacao de chaves duplicadas/orcamentos, e higiene do corpus).
- Projeto `gametrans` (`traducao/hsj/.gametrans/project.redb`): slug `hsj`, `source_lang = zh`, `target_langs = ["en"]`, vinculado a `traducao/serie/series.redb` (`series_slug = tiandi-jie`, **`147` termos da trilogia herdados**), Biblia dedicada de `hsj` (2002) sincronizada em `traducao/hsj/docs/traducao/biblia.md`, perfil de insercao em `traducao/hsj/.gametrans/insertion_profile.toml` e **`373/373` cenas (`8,205` linhas, `223,822` chars) em `pendente`** (`312` `msg_*` + `56` `enc_*` em `dialogo`; `5` `lis_*` em `sistema` — na Fase 3B, selecionar tabelas `.ENC` pelo prefixo `enc_` e nao pela categoria `sistema`).
