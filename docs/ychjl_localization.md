# `ychjl` — Localização, Codecs Loss-less e Corpus `gametrans`

Finalidade: especificação das superfícies de texto, formatos binários, métricas `Font24.Fnt`, `RPG.exe` e projeto `gametrans` de `ychjl` V2.0.
Estado atual: `100%` extração + round-trip SHA-256 validados; **Fase 3B (Ondas 1–3) 100% concluída**: Bíblia dedicada + `208` termos do jogo / `188` travados na série (`tiandi-jie`); **`530/530` cenas (`13.031/13.031` linhas — `100,0%`)** aprovadas (`revisado`, `0` `pendente`, `0` `traduzido`, `0` hard errors Rust lint, `0` CJK residual, `0` violações `validate`) e reempacotadas em `work/ychjl/game/en/` (`317/317` `.MSG` soltos, `3/3` `.DAT`, `5/5` `.ENC`, `1/1` `.LIS`, `20` strings `RPG.exe`); **Fase 4A Final 100% concluída**: **`57/57` ativos `.SF2` Bucket A (`616/616` frames)** redesenhados `ZH -> EN` e reempacotados em `work/ychjl/game/en/` (`MenusDir.DAT`, `ItfDir.DAT`, `Sys.dat` mesclado com `Namelist.lis`, `men4010.SF2` solto) + **`7/7` vídeos Bink com texto ZH (`80` cues literários EN)** em `traducao/ychjl/fmv_subtitles_en.json` e `work/ychjl/game/en/ychjl_fmv_subtitles.json` (`mask_bottom_bar: true` em 100% dos cues de `7.Dat` e `8.Dat`).
Próximo passo: Fase 4B — upscale HD `4×` exclusivo dos `426` ativos Bucket B (arte 2D ilustrada) e smoke test visual integrado com o runtime `ddraw.dll`.
Especificação de mídia, disco e PE32: `docs/ychjl.md`.

---

## 1. Superfícies de Texto e Precedência V2.0 (`C_File.cpp`)

- Encoding `100%` Big5 / CP950 em todos os ativos (`tools/ychjl/msg_codec.py`, `enc_codec.py`, `exe_strings.py`, `font_tool.py`).
- Precedência V2.0 medida em `RPG.exe` (`0x00402670`, `0x004026DC`): arquivos soltos em `multimedia/` sobrescrevem cópias dentro de `.DAT`.
- `.MSG`: `317` soltos em `multimedia/Map/*/*.msg` + `3` exclusivos dentro de `MP*.DAT` (`MP0209.MSG`, `MP0301A.MSG`, `MP14065.MSG`) = **`320` fontes autoritativas V2.0**.
  - `123` `.MSG` dentro de `MP*.DAT` são versões V1.0 sombreadas por arquivos soltos V2.0 em `multimedia/Map/` e foram excluídas da extração do corpus (`discover_live_msg_sources`).
- `Namelist.lis`: arquivo solto `multimedia/Sys/Namelist.lis` (`1.677 B`, `117` slots, `116` preenchidos; troca oficial `111: 陽寰` / `112: 陰歙`) sobrescreve `SYS.Dat::NAMELIST.LIS` e fornece `speaker` para os `.MSG`.
- `.SCI` (`190` soltos + `782` em `.DAT`): apenas IDs internos de cena e filenames (`.SF2`, `.WAV`, `.MP3`, `DDDES.SCI`); **`0`** linhas de jogador.
- `.EVE` (`321` soltos + `328` em `.DAT`): bytecode de eventos; **opcode `0x33`** (`12 B`, `ins[4] = speaker_id`, `u16@ins[7] = line_idx`) vincula `(group_index, line_index)` do `.MSG` ao `Namelist.lis` (`6.718` falas mapeadas).

---

## 2. Formato `.MSG`, Tags Inline e Limites (`tools/ychjl/msg_codec.py`)

- Estrutura binária: header `u32 num_groups` + `u32 first_group_offset` (`8 + 16 * num_groups`) seguido de descritores `(off, line_count, reserved, g_size)` e blocos locais (`flags` + `line_count * u32` offsets globais).
- Delimitadores medidos nos `642` buffers (`.MSG` soltos + em `.DAT`): `0` opcodes `0x00 0x00`; `\x00\x01` = quebra de linha (`\n`), `\x00\x02` = terminador de linha (`39.464` slots sem terminador preservados no packer).
- Tags de controle em texto verificadas em `RPG.exe @ 0x00402EE0..0x00402FDF`:
  - `=0`, `=b`, `=r`: troca de cor (`0 px`).
  - `/X` (`2 B`, ex.: `/z` `122×`, `/t` `23×`, `/q` `9×`, `/H`, `/A`): códigos de espera/controle da engine (`0 px`).
- Métricas de caixa medidas: passo vertical **`22 px`** (`0x16` @ `0x00402F56`); maior linha ZH em `.MSG` mede **`576 px`** (`Mp0806.msg`).

---

## 3. Tabelas `multimedia/public/*.enc` (`tools/ychjl/enc_codec.py`)

Cifra exata medida em todos os `13` `.ENC`: **`byte[i] ^= (i % 255)`** (período **255**, não `256` / `i & 0xFF`).

| Arquivo `.enc` | Registros × Stride | Bytes | `user_facing` | Campos de Texto (`offset`, `slot_bytes`, `max_bytes`) | SHA-256 |
| :--- | ---: | ---: | :--- | :--- | :--- |
| `Ail2.ENC` | `700 × 926` | 648.200 | Sim (`809` regs) | `name` (`+0x000`, `20 B`, max `19`), `desc` (`+0x188`, `300 B`, max `299`) | `a24784316c2bd23fc2683637ab860c0e54f1b4175f6db990398843bd0a13c5d8` |
| `Firttech.enc` | `500 × 560` | 280.000 | Sim (`258` regs) | `name` (`+0x004`, `20 B`, max `19`), `desc` (`+0x17C`, `108 B`, max `107`) | `32b98193c037c8cd75a11534520e189c89c856c367bc1d6ac607e43d9cf52a5d` |
| `Api.enc` | `255 × 848` | 216.240 | Sim (`151` regs) | `name` (`+0x00C`, `20 B`, max `19`) | `ff9de0da24113242f352e0cb7be3cd6e3032403399d547952f8c5ab10e94d907` |
| `Magiccon.enc` | `500 × 64` | 32.000 | Sim (`137` regs) | `name` (`+0x004`, `20 B`, max `19`) | `f7e20cf1ceb9f62434401bc15d57b9b561ad3622623d7b664b82c5368e9fb01e` |
| `Battlegb.enc` | `66 × 94` | 6.204 | Sim (`56` regs) | `name` (`+0x018`, `32 B`, max `31`; `r049_name` tem `\r\n` nativo) | `696dd40c89b73e41dc7c7c27d3f6e0e5a94d0883e0d4d3d06be7283a313c700b` |
| `Enemy_ai.enc` | `283 × 56` | 15.848 | Não (`139` regs) | `name` (`+0x004`, `20 B`) — debug/IA interno; fora do corpus | `b12c5fd1e2c7881af5f997eca0d6e166e0855fa3095046308f11d91e110676fb` |
| `Layoutgr.enc` | `250 × 508` | 127.000 | Não (`177` regs) | `name` (`+0x044`, `40 B`) — grupos internos; fora do corpus | `00cb1508508644f20c5e94c7f1e721953d76da72a8266e05289ac461bb7e12dd` |
| `LayoutTeam.ENC` | — | 169.672 | Não | Encontros de desenvolvimento (`0` texto de jogador) | `12cf2727a328675f685c5663dc1233e53eaa4290ae71673defdbf901d2350057` |
| `Magictb.enc` | — | 3.672 | Não | Tabelas numéricas/IDs de magia (`0` texto de jogador) | `b0d2912cd89200473ff8de97e436b2ee551047191a51980ce149765fb0a87846` |
| `Miscinfo.enc` | — | 1.054 | Não | Parâmetros numéricos diversos | `79d2ec47548dae215050eb3e79f137a9c028d41b64fe6c196e9cdd21f1e9e3e3` |
| `Refinek.enc` | — | 1.156 | Não | Tabela numérica de refino | `7b252f5f31d60521dcd0893dec9da5cd67dc9f54995f8a62f7850f46e3bb45b7` |
| `Refinet.enc` | — | 504 | Não | Tabela numérica de refino | `f7636c554f45902f30cfa458c06ad4dbcf3005c37f2ac6332edc8f19c18f38b5` |
| `Levelup.enc` | — | 404 | Não | Curvas de XP / atributo | `38583a85b7747133d93f247ef8285a62b719f84f6fe1f19f7e23d3d62fb8dca0` |

- `Ail2.ENC` (`desc`) e `Firttech.enc` (`desc`) não possuem quebras de linha no binário (a engine quebra em runtime) e são limitados por `max_bytes` (`299 B` e `107 B`).

---

## 4. `Font24.Fnt` (`tools/ychjl/font_tool.py`) e Strings `.EXE` (`exe_strings.py`)

- `multimedia/Font/font24.fnt`: `992.952 B` (`13.791` glifos × `72 B`, `24×24` 1bpp Big-Endian, `3 B/linha`).
- Layout de glifos: slots `0..255` ASCII (`12 px` fixos via `sar ebx, 1` em `RPG.exe @ 0x00402FF8`), `256..13790` símbolos e Hanzi Big5 L1/L2.
- Inspeção dos `95` imprimíveis `0x20..0x7E`: **`0`** glifos vazios (`0x21..0x7E`), **`0`** overflows acima de `12 px` (`ink_max_x` entre `6..11 px`).
- Artefatos gerados: `traducao/ychjl/font_atlas.png` e `traducao/ychjl/font_widths.json` (`vwf_recommended_widths` para `95/95` ASCII, `line_step_px=22`).
- `exe/RPG.exe` (`CRC32 0x96F835A0`): **`20`** strings Big5 verificadas em `.data` (`0x004680D0..0x0046D000`) com VAs, `.text` xrefs (`push imm32` / `mov edi, imm32` / `mov [esp+d], imm32`) e `data_ptr_slots` conferidos contra o binário (`14` strings internas excluídas). Patch será em RAM via proxy `ddraw.dll` (`ychjl_exe_strings.json` gerado pelo `repack`).

---

## 5. Corpus Extraído, Projeto `gametrans` e Testes

| Métrica | Valor Medido | Arquivo / Banco |
| :--- | ---: | :--- |
| `.MSG` soltos (`317` arqs.) | 11.472 entradas (`360.329` CJK) | `traducao/ychjl/extracted/msg/` |
| `.MSG` exclusivos de `.DAT` (`3` arqs.) | 12 entradas (`275` CJK) | `traducao/ychjl/extracted/dat_msg/` |
| Falas com `speaker` via `.EVE` | 6.718 entradas | `traducao/ychjl/extracted/corpus.jsonl` |
| Slots `.MSG` sem terminador | 39.464 slots (preservados no pack) | `msg_codec.py` |
| `Namelist.lis` | 116 entradas (`362` CJK) | `traducao/ychjl/extracted/lis/` |
| `.ENC` user-facing (`5` arqs.) | 1.411 entradas (`16.178` CJK) | `traducao/ychjl/extracted/enc/` |
| `RPG.exe` user-facing | 20 entradas (`96` CJK) | `traducao/ychjl/extracted/exe/RPG_strings.json` |
| **Total no Corpus** | **13.031** entradas (`377.240` CJK) | `traducao/ychjl/extracted/corpus.jsonl` (`0` erros, `0` vazamentos `.sf2/.wav/.mp3`) |
| **Projeto `gametrans`** | **530** cenas, **13.031** linhas, **500.608** chars | `traducao/ychjl/.gametrans/project.redb` (**530** `revisado` / **13.031** linhas — `100,0%`) |
| **Glossário da Série / Jogo** | **188** série (`+41` promovidos) / **208** jogo (`+26` Onda 2, `+55` Onda 3) / **10** perfis de voz | `traducao/serie/series.redb`, `traducao/ychjl/docs/traducao/{biblia,glossario}.md` |

- Comandos CLI (`tools/ychjl/cli.py`): `extract-discs`, `verify-roundtrip`, `export-font`, `extract`, `merge-export`, `validate`, `repack`.
- **Progresso Final — Fase 3B Completa (`530/530` `revisado`, `13.031/13.031` linhas — `100,0%`, `0` hard errors Rust lint, `0` CJK residual, `0` erros `validate`, `0` erros tags/ASCII):**
  - `RPG.exe` UI (Onda 1): **`1/1`** cena (`20/20` strings) -> `work/ychjl/game/en/ychjl_exe_strings.json`.
  - `Namelist.lis` (Onda 1): **`3/3`** cenas (`116/116` falantes, `<= 144 px` VWF) -> `work/ychjl/game/en/multimedia/Sys/Namelist.lis`.
  - Tabelas `.ENC` user-facing (Onda 1): **`38/38`** cenas (`1.411/1.411` entradas em `Ail2.ENC`, `Api.enc`, `Firttech.enc`, `Magiccon.enc`, `Battlegb.enc`; `<= 19/31/107/299 B`) -> `work/ychjl/game/en/multimedia/public/`.
  - Abertura + Capítulo 1 (Onda 1, `.MSG` + `.DAT`): **`24/24`** cenas (`479/479` linhas em `Mp0000`, `mp0101_p001..p005`, `mp0102a..e`, `mp0104`, `mp0104a`, `mp0105`, `mp0105a`, `mp0106`, `mp0107a..e`, `mp0209.DAT`, `mp0301a.DAT`, `mp14065.DAT`).
  - Bloco `MP*`/`Mp*` + Capítulos 2–9 (Onda 2, `.MSG`): **`+182`** cenas (`+4.920` linhas: `76` cenas do bloco `MP1001e1..Mp3001_p012` + `106` cenas sequenciais `mp0202_p001..mp0907`; `+26` termos no glossário).
  - Capítulos 10 até o Final / True Ending (Onda 3 FINAL, `.MSG`): **`+282`** cenas (`+6.085` linhas: `mp1001a1..mp2502c` — Loulan, Nine-Sphere Celestial Orrery, Gantuo Temple, Crescent Spring, Gaochang Ruins, Ice Cave Maze, Ghostly Underworld Castle / Youcheng, Hall of the Zenith, Rahu e Normal/True Endings; `+55` termos canônicos no glossário) -> `work/ychjl/game/en/multimedia/Map/` (`317/317` `.MSG` soltos + `3/3` `.DAT`).
- Round-trip SHA-256 `100%` idêntico (`failures_count = 0`): `317` `.MSG` soltos, `325` `.MSG` em `.DAT`, `2` `.LIS`, `348` `.DAT` VFS, `13` `.ENC` XOR, `7` `.ENC` schema.
- **Fase 4A Final — Gráficos `.SF2` Bucket A (`57/57`) e Legendas FMV Bink (`7/7`):**
  - **Legendas FMV (`tools/ychjl/fmv_subtitles.py`, `traducao/ychjl/fmv_subtitles_en.json` -> `work/ychjl/game/en/ychjl_fmv_subtitles.json`):** auditoria frame-a-frame (`ffmpeg` + `agy-vision` PaddleOCR v4 `onnx_full` + revisão visual) dos `7/7` vídeos Bink com texto/diálogo ZH: **`80` cues sincronizados por frame** (`1.Dat`: `1`, `2.Dat`: `2`, `3.Dat`: `5`, `7.Dat` [final Bing Li, `mask_bottom_bar: true`]: `26`, `8.Dat` [final Murong Xuanji, `mask_bottom_bar: true`]: `26`, `9.Dat` [créditos + `THE END`]: `19`, `10.Dat` [`FALLEN IN BATTLE`]: `1`); `0` sobreposições, `0` CJK residual, `100%` ASCII.
  - **Gráficos `.SF2` Bucket A (`tools/ychjl/localize_bucket_a_sf2.py` + `sf2_codec.py` + `classify_assets.py`):** **`57/57` ativos (`616/616` frames)** localizados `ZH -> EN` preservando molduras/chanfros/transparência RGB555 e terminologia de `glossario_serie.md`:
    - `work/ychjl/game/en/multimedia/MenusDir.DAT`: `35` `.SF2` Bucket A (incl. tela de título `MEN9300`, tela de carga `MEN9400`, slots `MEN8001`/`MEN9304`, roda das Cinco Almas `MEN6001` [`Lie/Xun/Shen/Hun/Mo`], e os `334` cartões de itens `MEN4010..4014` restaurados a partir do template limpo `MEN4010 f83` com nomes canônicos de `Ail2.ENC` + `Water Mirror` em `MEN4013 f35`).
    - `work/ychjl/game/en/multimedia/menus/men4010.SF2`: cópia solta V2.0 byte-idêntica a `MenusDir.DAT::MEN4010`.
    - `work/ychjl/game/en/multimedia/fight/ItfDir.DAT`: `20` `.SF2` Bucket A (menus de combate, abas de categoria, status, resistências, placas de nome da equipe).
    - `work/ychjl/game/en/multimedia/Sys/Sys.dat`: `F-YESNO.SF2` (`Yes`/`No`) localizado + `NAMELIST.LIS` EN mesclado (`0` CJK), mantendo todos os demais ativos (`Bucket B/C`) `100%` SHA-256 inalterados.
  - **QA Visual + `agy-vision` PaddleOCR v4 (`onnx_full`):** `100%` dos `616` frames re-decodificados diretamente dos containers finais em `work/ychjl/game/en/`; `0` vazamentos CJK reais comprovados via `av_check_l10n` (`onnx_full`) + conferência visual das pranchas `qa_01..qa_07`.
- Suíte de testes: `python -m unittest discover -s tools/ychjl -p "test_*.py" -v` (`test_ychjl_pipeline.py` + `test_sf2_codec.py` + `test_bucket_a_and_fmv.py`, `31/31 OK`).
