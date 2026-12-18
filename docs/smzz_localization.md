# Mapa Binario de Texto, Fonte e Localizacao — `smzz` (`天地劫：神魔至尊傳`, 1999)
Auditoria binaria em disassembly de `Sm_win2.exe`, limites fisicos de tela/struct, pipeline loss-less `tools/smzz/` e fundacao Passo 1 (`gametrans`) para localizacao `ZH -> EN`.
Estado atual: **Fase 3B.2 concluida** (Fase 3B.1 commitada em `a84aea2`; modulo C++ `runtime/smzz/src/{l10n_hook,hooks}.cpp` integrado ao `ddraw.dll` com VWF real em `4` sitios `.text` — `CFont`/`CMessageBox`/`CMisBri`/`CTitle`, overlay nao-destrutivo `work/smzz/game/en/` controlado por `lang=en|zh`, injecao transacional em RAM das `47` strings de `Sm_win2.exe` com guarda de opcode contra xrefs nao-string e `Hook_InvalidateRect` + timestamp `BinkBufferBlit` para `--headless`; `font_widths.json` sincronizado 1:1 com VWF e `FontMetrics` do `gametrans`; **100% do texto traduzido e aprovado no `gametrans`: `178/178` cenas / `5.294/5.294` linhas, `0` hard errors no Rust lint e `0` vazamentos CJK**, com `147` termos travados em `series.redb` / `149` em `smzz`; empacotado `100%` em `work/smzz/game/en/` com `80/80 .MSG`, `40/40 .DAT`, `47/47` `.EXE`, `0` erros no `cmd_validate`, `16/16` C++ + `11/11` Python testes verdes e smoke headless EN/VWF validado em `work/smzz/_diag/qa_l10n_smoke/`).
Proximo passo: **Fase 4** — pipeline de texturas `.SAF` (traducao `ZH -> EN` de texturas com texto via `gametrans` + `agy-vision`, e upscale HD `4x` **APENAS** em arte 2D ilustrada `Face/`/CGs, nunca em sprites/tiles) + QA deterministico completo (`agy-vision`).
Detalhes de runtime/widescreen: `docs/smzz_widescreen.md`; plano mestre: `docs/PLANO.md`.

## 1. Superficie de texto auditada (`work/smzz/game/` + `Sm_win2.exe`)

| Superficie | Arquivos | Registros / Entradas | Chars CJK | Verificacao em `Sm_win2.exe` | Escopo `ZH -> EN` |
| :--- | ---: | ---: | ---: | :--- | :--- |
| `.MSG` (`Misc/`, `Rpg/`, `Stage/`) | `80` | `4.370` ativas (`+1.851` vazias) | `122.079` | `CMessage::Load` `0x0042F830`, `CMessageBox` `0x00434240..0x00435CB8` | Traduzir e reempacotar (`tools/smzz/msg_codec.py`) |
| `.DAT` com texto (`Item_dat`, `Mag_dat`, `Man_base`, `STA_SCR`, `SDES_*`) | `40` | `1.067` campos | `11.719` | `0x0041C7E0`, `0x004221A0`, `0x004264F0`, `0x00417ED0`, `0x0042FA30..0x00430380` | Traduzir respeitando `max_bytes` (`tools/smzz/dat_codec.py`) |
| `Sm_win2.exe` `.data` (`0x0045E000..0x0046C000`) | `1` | `47` visiveis (`+29` excluidas) | `397` | Xrefs `.text` (`push imm32`) e 7 tabelas de ponteiros `.data` | Injetar em RAM via `ddraw.dll` na Fase 3B (disco intacto) |
| `.COD` (`EVENT_*`, `JUDGE_*`, `XY_*`) | `137` | `0` strings | `0` | `0x0040AB50` / `0x0043B964` / `0x00448FA2` — bytecode numerico (IDs de `.MSG`) | Nenhuma traducao necessaria |
| `GAMEDATA.GCF` (`8.138 B`, `XOR 0xA5`) | `1` | `0` strings | `0` | `0x00417530..0x00417860` (`0x00416DC0` XOR `0xA5`) — estado inicial/save numerico | Nenhuma traducao necessaria |
| Outros `.DAT` (`MAN_*`, `MEVT_*`, `TEVT_*`, `LAYER_*`, `RPG_*`, `CAMP*`, `KMAN_*`, `MAG_OPP`, `TER_EFF`, `XY_*`) | `241` | `0` strings | `0` | Tabelas numericas puras (varredura Big5 = 0) | Nenhuma traducao necessaria |
| Sobras de desenvolvimento no CD (`SEDS_01..02.DAT`, `Sprite/man004/Stg4.txt`, `map18/20/25.CSP`, `S1-41.SAP`) | `7` | N/A | N/A | Nao referenciados por `Sm_win2.exe` (`SDES_%02d.DAT` em `0x004697E4`) | Ignorados (nao carregados pelo jogo) |
| **Total traduzivel** | **`121`** | **`5.484`** | **`134.195`** | **Round-trip `SHA-256` 100% identico em 120/120 binarios** | Indexado em `traducao/smzz/` (`178` cenas, `5.294` linhas `gametrans`) |

## 2. Formato `.MSG` (`CMessage` + `CMessageBox`)
- Header (`8 B`): `uint32 num_groups`, `uint32 first_group_offset` (`== 8 + num_groups * 16`).
- Diretorio de grupos (`num_groups * 16 B` em `+0x08`): `{uint32 group_offset, uint32 line_count, uint32 reserved(0), uint32 group_byte_size}`.
- Bloco de grupo (em `group_offset`): `uint32 group_flags(0)`, `uint32 line_offsets[line_count]` (offsets **absolutos** desde o inicio do arquivo, somados a `basePtr` em `0x0043450D`), seguido pelos fluxos de bytes.
- Codigos de controle verificados em `CMessageBox::ParseCtrlCode` (`0x00434240`) e `CMessageBox::TickTypewriter` (`0x00434C30`):
  - `0x00 0x00 <uint32 1> <R_out G_out B_out> <R_fg G_fg B_fg>` (`12 B`): troca cor de contorno (`[esi+0x2A0]`) e texto (`[esi+0x29C]`) -> tag `<COLOR:#RRGGBB,#RRGGBB>`.
  - `0x00 0x00 <uint32 2> <uint16 slot>` (`8 B`): substituicao dinamica de variavel em `[esi + 0x45 + slot*33]` (ate `32 B`, 8 ocorrencias no corpus) -> tag `<VAR:slot>`.
  - `0x00 0x01` (`2 B`): quebra de linha explicita (`\n`).
  - `0x00 0x02` (`2 B`): fim de entrada (presente em `4.370/4.370` entradas nao vazias; `1.851` slots vazios de `0 B` preservados via `has_terminator=False`).
  - Nenhum outro byte de controle existe nos 80 arquivos `.MSG` (`0` anomalias; `0` falhas de round-trip `CP950`).

## 3. Schemas `.DAT` com texto (limites fisicos de struct)

| Arquivo | Stride | Regs | Campo | Offset | Slot (B) | `max_bytes` | Quebra da engine | Verificacao `Sm_win2.exe` |
| :--- | ---: | ---: | :--- | ---: | ---: | ---: | :--- | :--- |
| `Misc/Item_dat.dat` (`68.068 B`) | `182` (`0xB6`) | `374` | `name` | `+0x70` | `10` | `10` | 1 linha (`60 px`) | `0x0041C854` (div `182`), `0x0041EF9D` copia `4+4+2 B` + NUL local |
| `Misc/Item_dat.dat` | `182` | `374` | `desc` | `+0x7A` | `60` | `60` | `42 B/linha` x `2` (`252 px`) | `0x0041EB87` `rep movsd` `15*4 B` + NUL; wrap `0x0041C070` (`cmp edi, 0x2A`) |
| `Misc/Mag_dat.DAT` (`15.264 B`) | `144` (`0x90`) | `106` | `name` | `+0x4A` | `10` | `10` | 1 linha (`60 px`) | `0x00423486` copia `4+4+2 B` + NUL em `[ebp+0xFA]` |
| `Misc/Mag_dat.DAT` | `144` | `106` | `desc` | `+0x54` | `60` | `60` | `42 B/linha` x `2` (`252 px`) | Mesmo renderizador de barra de ajuda `0x0041C070` |
| `Misc/Man_base.dat` (`6.728 B`) | `58` (`0x3A`) | `116` | `name` | `+0x30` | `10` | `10` | 1 linha (`60 px`) | `0x00426782` (`29*2=58`), `0x0042678E` copia `4+4+2 B` + NUL local |
| `Misc/STA_SCR.DAT` (`936 B`) | `26` (`0x1A`) | `36` | `title` | `+0x02` | `24` | `23` | 1 linha (`138 px`) | `+0x00` `uint16` + `+0x02` `char[24]` NUL-terminado (`0x00417ED0`) |
| `Stage/*/SDES_*.DAT` (`128 B`, 36 arqs) | `128` (`0x80`) | `1`/arq | `title` | `+0x00` | `24` | `24` | 1 linha (`144 px`, centrado) | `0x0042FB0B` `rep movsd` `6*4 B` + NUL; centro `12*12=144 px` (`0x0042FB41`) |
| `Stage/*/SDES_*.DAT` | `128` | `1`/arq | `win_cond` | `+0x18` | `52` | `52` | `26 B/linha` x `2` (`156 px`) | `0x0042FBC7` quebra fixa em `0x1A` (`26 B`), teto `0x34` (`52 B`) |
| `Stage/*/SDES_*.DAT` | `128` | `1`/arq | `lose_cond` | `+0x4C` | `52` | `52` | `26 B/linha` x `2` (`156 px`) | `0x0042FD04` quebra fixa em `0x1A` (`26 B`), teto `0x34` (`52 B`) |

- Nota critica de quebra em `.DAT`: `0x0041C070` (`42 B`) e `0x0042FBC7`/`0x0042FD04` (`26 B`) ignoram `\n` e quebram por contagem de bytes. `tools/smzz/wordwrap.py::wrap_fixed_column_dat` preenche a linha 1 com espacos ate a coluna exata (`26` ou `42`) para que a linha 2 comece sempre em fronteira de palavra sem estourar `max_bytes`.

## 4. Strings hardcoded em `Sm_win2.exe` (`.data` `0x0045E000..0x0046C000`)
- **47 strings visiveis catalogadas** em `tools/smzz/exe_strings.py` (todas verificadas contra `work/smzz/game/Sm_win2.exe` por VA, slots de ponteiro `.data` e operandos `imm32` em `.text`):
  - Titulo da janela (`1`, slot `0x0046A650`), menu inicial (`4`, `0x0046A49C..0x0046A4A8`), menu de acampamento (`6` adicionais, `0x0045E2F0..0x0045E308`), pausa (`0x00469D28..0x00469D2C`, reutiliza `前歷再續`/`今況記入`), acoes de item (`5`, 12 slots `0x004688D4..0x00468900`), nomes de loja (`3`, `0x0046898C..0x00468994`), status de batalha encerrados (`13`, `0x004699AC..0x004699DC`), cabecalhos `CMisBri` (`2`: `勝利條件`/`失敗條件`), prompts de confirmacao (`7`), labels de forja/bolsa (`4`) e aviso de concurso pos-jogo (`2`).
- **29 strings excluidas** (documentadas em `EXCLUDED_EXE_STRINGS`): caminho de registro (`0x0045E0A0`), 4 alertas de CD ja neutralizados pelo No-CD, contador debug `平均更新率 : %d` e 23 logs internos de erro (`CApp::WriteLog` `0x004035F0`).
- **Injecao implementada (Fase 3B.1):** `runtime/smzz/src/l10n_hook.{h,cpp}` carrega `<exeDir>\en\smzz_exe_strings.json`, verifica 100% dos VAs, slots `.data` e operandos `imm32` em `.text` antes de escrever (rollback em falha, zero alteracao em disco), aloca strings imortais no heap, aplica `VirtualProtect` + `FlushInstructionCache` e injeta `exe_win_title` em UTF-16 via `Hook_CreateWindowExA`. Verificado em disco em `smzz_runtime_tests.exe` (`47/47` sitios).

## 5. Fonte `Misc/Tfont.dat`, VWF real (`CFont`) e orcamentos de caixa (`CMessageBox`)
- `Misc/Tfont.dat` (`330.984 B` = `13.791` glifos x `24 B`, `12x12` 1bpp Big-Endian); blitters `0x004021FD` e `0x0040229B` ja rasterizam todas as `12` colunas horizontais (`[esi+0x00]=12`) tambem para ASCII `<= 0x80` (nenhum corte dos `23` glifos serifados largos `M/W/m/w/%/@`).
- **VWF real implementado em RAM (`runtime/smzz/src/l10n_hook.cpp`, 4 sitios `.text` disjuntos dos 41 sitios widescreen):**
  - `CFont::DrawText` (`RVA 0x016477`, `9 B`): substitui avanco fixo `sar eax, 1` (`6 px`) por `movzx eax, byte ptr [eax + g_activeVwfWidths]` (`3..11 px`, espaco `4 px`; em `lang=zh` retorna `6 px`).
  - `CMessageBox::TickTypewriter` (`RVA 0x034C89`, `23 B`): usa `g_activeVwfWidths[al]` no teste de margem direita (`curX + w <= rect.right`).
  - `CMisBri::Draw` (`RVA 0x02FB23`, `23 B`): centralizacao do titulo da fase via `measure_cmisbri_title_px` (clamped `<= 144 px`).
  - `CTitle::DrawMenuLoop` (`RVA 0x04DC7F`, `5 B`): centralizacao horizontal VWF dos 4 itens do menu inicial (`Start`/`Load`/`Continue`/`Quit`) dentro do quadro visual de `62 px` (`<= 1.5` game-px de simetria, zero overflow).
- **Sincronizacao 1:1:** `kSmzzVwfAsciiWidths[95]` em `l10n_hook.h` e `"widths"`/`"glyph_widths"` em `traducao/smzz/font_widths.json` e `traducao/smzz/.gametrans/font_widths.json` (com `FontMetrics` nativo do `gametrans`) validados `95/95` em `smzz_runtime_tests.exe`.
- **Overlay nao-destrutivo `en/`:** `Hook_CreateFileA`, `Hook_GetFileAttributesA` e `Hook_OpenFile` resolvem leituras de assets contra `<exeDir>\en\<relPath>` quando `lang=en` (`smzz_runtime.ini` `[l10n] lang=en`, `--lang=en|zh`, `SMZZ_LANG`), mantendo `work/smzz/game/` ZH intacto e passando escritas/saves (`SAVE*`, `*.SAV`, `GAMEDATA.GCF`, `*.INI`, `*.LOG`) direto para `<exeDir>`.
- Caixa `CMessageBox` (`Misc/MSG_BOX.SAF` quadro 0 = **`315x61 px`** medido via decoder RLE `0x004015CF`; `CMessageBox::SetTextRect` `0x00434200` com `charGap=0`, `lineGap=1`, `step=13 px`):
  - **Sem retrato** (`0x00435B98` / `0x00435CB2`): `X=[9..306]` (`297 px`), `Y=[4..57]` -> **`4` linhas/pagina** (auto-paginado pelo motor em `\n`).
  - **Com retrato esq/dir** (`0x00435C64` `X=[122..306]` / `0x00435C8B` `X=[9..193]`): **`184 px`**, **`4` linhas/pagina**.
  - **Escolha (`mode 1/2`, `0x00434490`/`0x00434700`):** 1 linha sem auto-wrap; teto seguro `<= 168 px`.
  - Todo dialogo EN e pre-quebrado por palavra com `\n` (`0x00 0x01`) via `tools/smzz/wordwrap.py` sob larguras VWF reais.

## 6. Comandos `tools/smzz/` e progresso `gametrans` (`100%` concluido)
- Verificar round-trip 100% byte-identico: `python -m tools.smzz.cli verify-roundtrip --game-dir work/smzz/game` (`80 .MSG + 40 .DAT -> 0 mismatches`; ignora overlay `en/`).
- Exportar atlas e metricas VWF: `python -m tools.smzz.cli export-font --game-dir work/smzz/game --out-dir traducao/smzz`.
- Extrair corpus completo + cenas `gametrans`: `python -m tools.smzz.cli extract --game-dir work/smzz/game --out-dir traducao/smzz/extracted`.
- Validar limites fisicos (VWF): `python -m tools.smzz.cli validate --corpus work/smzz/smzz_en_corpus.jsonl --widths traducao/smzz/font_widths.json --field target` (`0` erros).
- Empacotar overlay `en/` (nao destrutivo): `python -m tools.smzz.cli repack --game-dir work/smzz/game --translations work/smzz/smzz_en_corpus.jsonl --out-dir work/smzz/game/en --widths traducao/smzz/font_widths.json` (`80 .MSG`, `40 .DAT`, `47` overrides `.EXE`).
- Testes automatizados: `python -m unittest discover -s tools/smzz -p "test_*.py" -v` (`11/11 OK`) e `build/smzz-win32/Release/smzz_runtime_tests.exe` (`16/16 OK`, 0 warnings `/W4`).
- **Progresso `gametrans` (`traducao/smzz/` vinculado a `traducao/serie/series.redb`, `147` termos travados na serie / `149` no jogo):**
  - **Aprovadas (`revisado`, Ondas 1 + 2): `178/178` cenas (`5.294/5.294` linhas — `100%`, `0` hard errors Rust lint, `0` erros `cmd_validate`, `0` vazamentos CJK):**
    - `Sm_win2.exe` UI: `2` cenas (`47/47` strings; labels de menu 4-char calibrados <= `48 px` VWF: `Start`, `Items`, `Souls`) -> `work/smzz/game/en/smzz_exe_strings.json`.
    - Bancos `.DAT`: `28` cenas (`1.067/1.067` campos em `40/40` arquivos: `Item_dat.dat`, `Mag_dat.DAT`, `Man_base.dat`, `STA_SCR.DAT`, `36` `SDES_*.DAT`).
    - Sistema `Misc/*.MSG`: `5` cenas (`30/30` linhas em `5/5` arquivos).
    - Campanha completa: `143` cenas (`4.150/4.150` linhas em `Stage00..35` e `Rpg00..26`, `75/75` arquivos `.MSG`).
  - **Smoke headless EN/VWF (`work/smzz/_diag/qa_l10n_smoke/`):** `Sm_win2.exe --headless --lang=en --qa-dump` validado com titulo UTF-16 `Tiandi Jie: Shenmo Zhizun Zhuan`, menu inicial (`Start`, `Load`, `Continue`, `Quit`) centralizado via hook VWF `0x04DC7F` (`<= 1.5` game-px de simetria), zero overflow/corte/mojibake e remocao de 4 xrefs `.text` falso-positivos de tabelas de animacao/loop (`0x0044E253`, `0x00403D53`, `0x0041F411`, `0x00441324`).
