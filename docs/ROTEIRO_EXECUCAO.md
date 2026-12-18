# Roteiro Completo de Execução e Handoff — Tiandi Jie Project

> **Atualizado em:** `2026-12-18`
> **Repositório:** `C:\src\Tiandi Jie Project` (branch `master`, commit base Fase 4A `73b1f3b`)
> **Jogo Ativo:** `1/3 — smzz` (*Tiandi Jie: Shenmo Zhizun Zhuan* / `天地劫：神魔至尊傳`, 1999)
> **Fase Atual:** **Fase 4B concluída** (upscale HD `4×` exclusivo das `92` artes 2D do Bucket B composto no `D3D11Presenter` com oclusão exata `RGB555` + fade, correção decimal `CChaTur::DrawTurnNumber`, e `118` legendas literárias EN em runtime sobre os `10` `.MOV` com texto; `18/18` C++ + `29/29` Python testes verdes) → **Próxima ação imediata: Fase 5 (QA determinístico completo `agy-vision` + fechamento Win11 local de `smzz`)**

## 1. Escopo Fechado e Regras Inegociáveis

1. **Ordem Cronológica Estrita (um jogo completo por vez):**
   - `1. smzz` — *Tiandi Jie: Shenmo Zhizun Zhuan* (`天地劫：神魔至尊傳`, 1999) — **EM EXECUÇÃO**
   - `2. ychjl` — *Tiandi Jie Prequel: Youcheng Huanjian Lu* (`天地劫序傳：幽城幻劍錄`, 2001)
   - `3. hsj` — *Tiandi Jie Gaiden: Huan Shen Jie* (`天地劫外傳：寰神結`, 2002)
2. **Modernização Nativa para Windows 11:**
   - **No-CD completo:** execução 100% local a partir de `work/<jogo>/game/` sem montar ISOs/MDFs nem exigir drive óptico.
   - **Zero mudança de System Locale global:** conversão `Big5/CP950 -> UTF-16` confinada ao processo via hooks Win32.
   - **60 FPS na apresentação sem acelerar lógica:** swapchain D3D11 a `60 Hz` desacoplada do loop lógico original (`25,0 Hz` / `40 ms` em `smzz`).
   - **Shaders CRT configuráveis:** `off`, `aperture_grille` e `slot_mask` em `smzz_runtime.ini`, com amostragem *sharp-pixel* respeitando PAR `1:1.2`.
3. **Widescreen Real (16:9 sem esticar a imagem):**
   - Expandir o viewport horizontal real da câmera de mapa e batalha tática (em `smzz`: de `320×200` PAR `1:1.2` para **`428×200` PAR `1:1.2`**, preenchendo `1920×1080` e `3840×2160` sem distorção horizontal).
   - Manter telas estáticas 4:3, menus de fundo fixo e vídeos Bink `320×200` centralizados em `4:3` (`1440×1080` / `2880×2160`) com pillarboxing limpo, nunca esticados.
4. **Política Estrita de Texturas e Upscale:**
   - **Traduzir texturas com texto (`ZH -> EN`)** via pipeline `gametrans` + inspeção `agy-vision`.
   - **Aplicar upscale HD (`4×`) APENAS em arte 2D ilustrada** (retratos pintados `Face/FACE*.SAF`, CGs e telas ilustradas).
   - **NUNCA aplicar upscale em pixel art, sprites de personagens/inimigos/magias (`Sprite/`, `Magic/`, `Eanm_*`) ou tiles de mapa (`.FB2`).**
5. **Localização `ZH -> EN` de Alta Qualidade Editorial:**
   - Banco compartilhado da trilogia em `traducao/serie/series.redb` (`slug=tiandi-jie`, `zh -> en`, trava Passo 1 -> Passo 2 -> Passo 3 do `gametrans`).
   - Priorizar **Opus** e **Sonnet** enquanto houver cota disponível, com fallback transparente por checkpoint para **Neon** e **Hydrogen**.
   - Gate determinístico obrigatório com `agy-vision` (`--qa-dump` -> `av_plan_l10n` -> `av_check_l10n` -> `insert_qa_vision`).
6. **Regras Operacionais de Sessão e Git:**
   - Nunca abrir janelas do jogo com foco ou áudio audível enquanto a usuária estiver usando o PC (validar sempre por testes *headless* e `--qa-dump`).
   - Nunca encerrar processos por nome (`Stop-Process -Name`); encerrar apenas o PID exato criado pelo teste.
   - Nunca adicionar `Co-Authored-By` em commits e nunca executar `git push` sem pedido explícito.
   - Em ciclos puros de C++/disassembly evitar subagentes redundantes (o orquestrador já executa `/analise` e `/analise-fix`); já **em ciclos de tradução e texturas do `gametrans` (Fase 3B e Fase 4), `invoke_subagent` está LIBERADO e recomendado** para paralelizar lotes `Passo 1 -> Passo 2 -> Passo 3`.

## 2. Estado Consolidado de `smzz` (`天地劫：神魔至尊傳`)

### Concluído
- **Fase 0 — Governança e Repositório (`d40483c`):**
  - Estrutura do repositório inicializada (`AGENTS.md`, `docs/PLANO.md`, `.gitignore` bloqueando `Jogos/`, `work/`, `build/` e `*.redb`).
  - Descoberta dinâmica de repositórios ativa em `c:\src\Agy-gemini-orchestrator` (`127.0.0.1:4877` / `https://desktop-3avklar.tail872cbf.ts.net/mcp`).
- **Fase 1 — Extração e Diagnóstico Binário ([docs/smzz.md](./smzz.md)):**
  - `CD1` (`679` arquivos, `480.755.747 B`, Mode 2 XA Form 1 `+24 B`, PVD `SWORDMAN_1`) e `CD2` (`1.624` arquivos, `659.429.152 B`, Mode 1 `+16 B`, PVD `SWORDMAN_2`) extraídos em `work/smzz/cd1/` e `work/smzz/cd2/`.
  - Árvore unificada No-CD montada em `work/smzz/game/` (`2.270` arquivos, `1.136.996.206 B`) sobrepondo `CD1` (`1999-07-30`) sobre `CD2/SWORDMAN` (`1999-07-21`) para preservar os 14 hotfixes mais novos (`Stage02/04/08/13/15/23/28/29/30/31/35` + `Rpg17`).
  - Binários auditados (`PE32 0x014C`, MSVC 6.0, `ImageBase = 0x00400000`): `Swordman.exe` (Fullscreen), `Sm_win1.exe` (Windowed 1×), `Sm_win2.exe` (Windowed 2× — alvo primário do runtime).
  - Framebuffer interno `CDib16` `320×200` `RGB555` (`pitch = 640 B`) via `GDI32!StretchDIBits`; vídeos Bink `BIKf` (`25` arquivos `.mov`) `320×200` @ `15 FPS`; timer lógico `WINMM!timeSetEvent` `40 ms` (`25,0 FPS` em `0x0044F6C5`); fonte `Misc/Tfont.dat` (`330.984 B`, `13.791` glifos `12×12` 1bpp BE com ASCII half-width `6×12` nativo nos slots `0..255`, `sar eax, 1` em `0x0041642F`).
- **Fase 2A — Runtime Win11 x86 + Blueprint Widescreen ([docs/smzz_widescreen.md](./smzz_widescreen.md), `runtime/smzz/`):**
  - Proxy `ddraw.dll` (`PE32 0x014C`, C++20, 0 erros e 0 warnings `/W4`) compilado e instalado em `work/smzz/game/{ddraw.dll, smzz_runtime.ini}`.
  - Virtualização No-CD de `SWORDMAN_2` (letra `C..Y`, default `Y`, respeitando `cmp esi, 0x17` em `0x00412A00`), registro virtual `HKLM\SOFTWARE\漢堂資訊\天地劫\1.00.000`, shim `CP950 -> UTF-16` (`CreateWindowExA`, `SetWindowTextA`, `DefWindowProcA`), interceptação `StretchDIBits` `RGB555 -> BGRA8`, presenter Direct3D 11 1080p/4K 60 Hz com PAR `1:1.2`, presets CRT e `--qa-dump` / `QA_DUMP_DIR`.
  - Suíte `smzz_runtime_tests.exe` com **`6/6` testes verdes** em GPU hardware (`work/smzz/_diag/qa_preview.png`) e auditoria `/analise` + `/analise-fix` aprovada.
  - Descoberta-chave provada em `docs/smzz_widescreen.md`: `CCanvas::Init` (`0x00405230`), `CMap::DrawFlat` (`0x0042DF70`) e `CLayerManager::Draw` (`0x004212F4`) **já calculam colunas de tiles dinamicamente a partir de `CCanvas->visWidth` (`[ecx+0x10]`)** (`320 -> allocW 390`; `428 -> 15 colunas, allocW 510`).
- **Fase 2B — Widescreen Real `428×200` + Centralização 4:3 e Bink D3D11 ([docs/smzz_widescreen.md](./smzz_widescreen.md), `runtime/smzz/`):**
  - Fase 2A commitada localmente (`6d1ced3`) antes da implementação da Fase 2B.
  - `runtime/smzz/src/widescreen_patch.{h,cpp}` implementado com verificação transacional 100% dos **41 sítios `.text`** (8 core canvas/DIB/fade, 16 câmera/scroll, 17 HUD/diálogos/minimapa/screen-shake) + **5 hooks pre-draw `vtable[1]` `.rdata`** (`CLayerManager::Draw`, `CMessageBox::Draw`, `CMlevPro::Draw`, `CMisBri::Draw`, `CMapView::Draw`) antes de `VirtualProtect` + `FlushInstructionCache`, controlado por `widescreen=1` em `smzz_runtime.ini` e `--widescreen=0|1` / `--no-widescreen`.
  - Detecção dinâmica de cena ativa via tabela global `0x0058B490` (respeitando visibilidade `hidden[+0x44] != 1` das camadas `CLayerManager`) alternando `428×200` (16:9 edge-to-edge) <-> `320×200` (4:3 pillarboxed) sem stretch, com clamp pre-draw sincronizado em `layer+0x0C`, `map+0x14` e `ScrollTo+0x40` para mapas `< 428 px` (`Map06-1` em `320` `camX=-10`, `map00-3`/`map04-1`/`map00-1` em `428`), reposicionamento dinâmico `320 <-> 428` de `CMessageBox`/`CMlevPro`/`CMisBri`/`CMapView` (zero corte em level-ups dentro de `CFightTheater` ou em `Map06-1`) e remapeamento dinâmico de mouse (`640×400` <-> `856×400`).
  - Hooks IAT em `binkw32.dll` (`VirtualBinkBuffer` `BINKSURFACE565`, lock-safe sob `g_binkMutex` sem TOCTOU nem inversão de lock) roteando FMVs `320×200` diretamente ao `D3D11Presenter` em 4:3 sem flicker GDI, mais modo `--headless` silencioso/invisível.
  - Build Win32 x86 Release 0 erros / 0 warnings `/W4`, instalado em `work/smzz/game/`, suíte `smzz_runtime_tests.exe` **`13/13` testes verdes** (incluindo verificação em disco dos 41 sítios `.text` + 5 slots `.rdata`, clamp pre-draw e não-corte `Fixed43_320`) e smoke headless validado em `Movie_00.mov` (`aspect = 1.3333` exato). Commit local `bed6663`.
- **Fase 3A — Auditoria Binária de Texto/Fonte, Toolchain Loss-less e Passo 1 ([docs/smzz_localization.md](./smzz_localization.md), `tools/smzz/`, `traducao/`):**
  - Disassembly verificado em `Sm_win2.exe` de `CFont` (`0x004162F8..0x00416624`), `CMessage`/`CMessageBox` (`0x0042F830`, `0x00434240..0x00435CB8`, `MSG_BOX.SAF` `315×61 px` -> `184 px` com retrato / `297 px` sem retrato, `4` linhas/página), loaders dos 5 schemas `.DAT` com texto (`Item_dat.dat` `182 B`, `Mag_dat.DAT` `144 B`, `Man_base.dat` `58 B`, `STA_SCR.DAT` `26 B`, `36` `SDES_*.DAT` `128 B`), prova de zero texto em `137 .COD` e `GAMEDATA.GCF` (`XOR 0xA5`), e catálogo verificado das `47` strings visíveis de `Sm_win2.exe` `.data` para injeção em RAM via `ddraw.dll`.
  - Suíte determinística `tools/smzz/` implementada (`msg_codec.py`, `dat_codec.py`, `exe_strings.py`, `font_tool.py`, `wordwrap.py`, `cli.py`, `test_smzz_text_pipeline.py`) provando **round-trip `SHA-256` 100% byte-idêntico** em todos os `80 .MSG` + `40 .DAT`, validação de limites físicos e `10/10` testes verdes. Commit local `75180ee`.
- **Fase 3B.1 — VWF Real em `CFont`, Overlay `en/`, Hook RAM `.EXE` e Onda 1 `gametrans` ([docs/smzz_localization.md](./smzz_localization.md), `runtime/smzz/src/l10n_hook.{h,cpp}`):**
  - `runtime/smzz/src/l10n_hook.{h,cpp}` integrado ao `ddraw.dll` (build Win32 x86 Release 0 erros / 0 warnings `/W4`, instalado em `work/smzz/game/`): (a) overlay não-destrutivo `work/smzz/game/en/` controlado por `lang=en|zh` em `smzz_runtime.ini` / `--lang=en|zh` / `SMZZ_LANG` (mantendo originais ZH e saves `SAVE*`/`*.SAV`/`GAMEDATA.GCF` intactos), (b) injeção transacional em RAM das `47` strings de `Sm_win2.exe` a partir de `work/smzz/game/en/smzz_exe_strings.json` + título UTF-16, e (c) VWF real em `CFont::DrawText` (`0x016477`), `CMessageBox::TickTypewriter` (`0x034C89`) e `CMisBri::Draw` (`0x02FB23`), com blitters nativos já desenhando os `12 px` completos dos 23 glifos serifados largos e paridade `95/95` com `font_widths.json`.
  - Suítes **`smzz_runtime_tests.exe` `16/16` verdes** (verificando os 3 sítios VWF + 47 sítios `.EXE` contra `Sm_win2.exe` em disco e paridade `95/95` com `font_widths.json`) e **`test_smzz_text_pipeline.py` `10/10` verdes**.
  - **Onda 1 `ZH -> EN` concluída e aprovada (`Passo 1 -> Passo 2 -> Rust Lint -> Passo 3`) no `gametrans` (`45/178` cenas, `1.431/5.294` linhas, `0` erros):** `100%` das `47` strings de `Sm_win2.exe` (`2` cenas), `100%` dos `40` arquivos `.DAT` (`28` cenas: `Item_dat`, `Mag_dat`, `Man_base`, `STA_SCR`, `36` `SDES_*`), `5` `Misc/*.MSG` e abertura (`Stage00..01` + `Rpg00..01`, `10` cenas). Glossário da trilogia expandido para **`124` termos travados** em `traducao/serie/{series.redb,glossario_serie.md}`.
  - Pacote localizado Onda 1 empacotado em `work/smzz/game/en/` (`40 .DAT`, `10 .MSG`, `smzz_exe_strings.json`) com **`0` erros** no `cmd_validate` sob larguras VWF reais. Commit local `a84aea2`.
- **Fase 3B.2 — Onda 2 `ZH -> EN` (`100%` Texto), Repack Completo `en/` e Smoke Headless VWF ([docs/smzz_localization.md](./smzz_localization.md)):**
  - **100% das `178/178` cenas (`5.294/5.294` linhas, `0` hard errors no Rust lint, `0` vazamentos CJK)** concluídas e aprovadas no `gametrans` (`Passo 1 -> Passo 2 -> Rust Lint -> Passo 3`), incluindo todas as `133` cenas `.MSG` restantes (`Stage02..35` e `Rpg02..26`). Glossário da trilogia expandido para **`147` termos travados em `series.redb`** (`149` no projeto `smzz`, com correção de `周崇`/`朱浩` para `崆峒派`/`紫雲派` e travas de grafia `smzz` `周浩`/`朱崇` no Aho-Corasick de `Stage13`).
  - **Empacotamento `100%` em `work/smzz/game/en/`:** `80/80 .MSG`, `40/40 .DAT` e `47/47` overrides `.EXE` (`smzz_exe_strings.json`), **`0` erros no `cmd_validate`** sob larguras VWF reais e `0` divergências no `verify-roundtrip` (`80 .MSG + 40 .DAT`).
  - **Runtime & Smoke Headless EN/VWF:** `hooks.cpp` atualizado com `Hook_InvalidateRect` + timestamp `BinkBufferBlit` (evitando travamento de `WM_PAINT` em `--headless` e após pular FMV de abertura), `l10n_hook.cpp`/`exe_strings.py` endurecidos contra xrefs `.text` não-carga (removidos 4 falso-positivos `0x0044E253`/`0x00403D53`/`0x0041F411`/`0x00441324`) e 4º sítio VWF `CTitle::DrawMenuLoop` (`RVA 0x04DC7F`) centralizando os 4 itens do menu inicial no quadro visual de `62 px`; build Win32 Release 0 erros / 0 warnings `/W4`, **`16/16` C++** e **`11/11` Python** testes verdes; smoke `--headless --lang=en --qa-dump` em `work/smzz/_diag/qa_l10n_smoke/` validado visualmente (`Start`/`Load`/`Continue`/`Quit` centralizados em `<= 1.5` game-px, VWF nítido, zero overflow). Commit local `1ebd019`.
- **Fase 4A — Codec Loss-less `.SAF`, Auditoria OCR (`1.456` `.SAF` / `25` `.MOV`) e Tradução Gráfica Bucket A (`51/51`) ([docs/smzz_textures.md](./smzz_textures.md), `tools/smzz/`):**
  - Disassembly verificado de `CSaf` (`0x0043C280..0x0043D400`) e `BlitTileRleRgb555` (`0x004015CF`) em `Sm_win2.exe`; implementado codec lossless `tools/smzz/saf_codec.py` + subcomandos `cli.py` (`inspect-saf`, `unpack-saf`, `pack-saf`, `verify-saf-roundtrip`, `localize-saf`) + testes `test_smzz_saf_codec.py` provando **`264/264` round-trips 100% lossless** em `RGB555` (`Misc/Camp/Shop/Face/Stage/Rpg`).
  - Auditoria determinística de **1.456 `.SAF`** (`1.455` `SAF\x05` + `1` resíduo `SAP\x05` `Rpg/rpg24/太虛金仙版.SAF`) e **25 `.MOV`** (`21` `Movie/` + `4` `Magic/`, mapeando os `11` `.MOV` com texto/narração): **Bucket A = `51`** (`15` `Misc/` incl. `2` A+B `Title.saf`/`GAMEOVER.SAF` + `36` `Stage/*/TANM_00..35.SAF`), **Bucket B = `92`** (`50` `Face/` + `32` `Camp/Image/` + `7` `Shop/` + `1` `Misc/MAP_VIE.SAF` + `2` A+B, com call sites `CSaf::DrawFrame`/`RenderFullToBuf` mapeados para a Fase 4B), **Bucket C = `1.315`** (`0×` intocados).
  - **100% do Bucket A (`51/51` `.SAF`)** traduzido `ZH -> EN` via `tools/smzz/localize_saf.py` (alinhado aos `147` termos de `series.redb`, incluindo reconstrução limpa dos 36 fundos `TANM`, `Title.saf`, `GAMEOVER.SAF`, `Cha_tur.saf`, 7 placas de pergaminho e 18 tiras numéricas `0..9`), empacotado em `work/smzz/game/en/`, validado no `agy-vision` (`av_check_l10n` com PaddleOCR v4 ONNX) e confirmado em smoke silencioso `Sm_win2.exe --headless --lang=en --qa-dump` (`Title.saf` + menu VWF sem glitches RLE). Commit local `73b1f3b`.
- **Fase 4B — Upscale HD `4×` Exclusivo Bucket B (`92` `.SAF`) no `D3D11Presenter` + Legendas FMV `.MOV` + Turnos Decimais `Cha_tur` ([docs/smzz_textures.md](./smzz_textures.md), `runtime/smzz/src/hd_2d.{h,cpp}`, `tools/smzz/`):**
  - Pipeline determinístico `tools/smzz/upscale_bucket_b.py` (`cli.py upscale-hd`) gerando `1.717` PNGs `4×` (`1.127` únicos) EXCLUSIVAMENTE para a whitelist exata das `92` artes 2D ilustradas do Bucket B (`50` `Face/` + `32` `Camp/Image/` + `7` `Shop/` + `1` `Misc/MAP_VIE.SAF` + variantes `zh`/`en` de `Title.saf` e `GAMEOVER.SAF` com tipografia vetorial renderizada nativamente em `4×`), com **`0` arquivos do Bucket C e `0` mapas tocados** e `0` colisões de fingerprint `CRC32` contra todos os `1.315` `.SAF` do Bucket C (`work/smzz/game/hd/bucket_b_manifest.json`). Pranchas comparativas `1× vs 4×` validadas visualmente em `work/smzz/_diag/qa_hd_bucket_b/`.
  - Composição HD `4×` nativa em `1080p`/`4K` no `D3D11Presenter` (`runtime/smzz/src/hd_2d.{h,cpp}` + `d3d11_presenter.{h,cpp}` + `hooks.cpp`, controlada por `hd_2d=1` / `--hd-2d=0|1`): `6` hooks verificados em `Sm_win2.exe` (`CSaf::Init`/`Dtor`/`DrawPicture`/`RenderFullToBuf` + `Blit_401BE6`/`Blit_401C7B`), oclusão exata `1× RGB555` em ordem reversa de desenho (mantendo `CFont` VWF, menus, cursores, `MSG_BOX` e sprites Bucket C `1×` 100% visíveis por cima) + detecção automática de fade uniforme, com CRT `200` scanlines intacto.
  - Correção decimal em `CChaTur::DrawTurnNumber` (`RVA 0x0054B8` e `0x0055B1` verificados em `l10n_hook.cpp`, pareados com `p38 -> '0'` e `offset_y=0` em `en/Misc/Cha_tur.saf`) exibindo turnos `1..999` em base 10 (`T. 10`, `T. 11`, `T. 20`, `T. 99`) quando `lang=en`.
  - Transcrição completa e tradução literária `ZH -> EN` (revisada contra os `147` termos de `series.redb`) de todos os `10` vídeos `.MOV` com texto/narração (`Title`, `Movie_00`, `Movie_09` com tarja inferior mascarada, `Movie_10`, `Movie_11`, `Movie_12`, `Movie_13`, `Movie_15`, `Movie_16`, `Movie_17` — `118` cues em `tools/smzz/fmv_subtitles.py` -> `work/smzz/game/en/smzz_fmv_subtitles.json`), sincronizados por `BINK->FrameNum` (`+0x14`) em `Hook_BinkOpen`/`Hook_BinkBufferBlit`/`Hook_BinkClose` e renderizados em alta resolução no `D3D11Presenter`.
  - Build Win32 x86 Release `0` erros / `0` warnings `/W4` instalado em `work/smzz/game/`, **`18/18` C++** e **`29/29` Python** testes verdes, e smoke silencioso `--headless --lang=en --hd-2d=1 --qa-dump` em `work/smzz/_diag/qa_phase4b_smoke/` validando `Movie_00.mov` com legenda EN e `Title.saf` `4×` com menu VWF sobreposto sem oclusão indevida.

## 3. Próximas Fases de `smzz` (Passo a Passo)

### Fase 5 — QA Determinístico (`agy-vision`) e Sequência da Trilogia (PRÓXIMA AÇÃO IMEDIATA)
1. Rodar `--qa-dump` + `av_plan_l10n` + `av_check_l10n` + `insert_qa_vision` até **zero erros bloqueantes** em `smzz`.
2. Fechar release local Win11 de `smzz` e só então iniciar a **Fase 1 de `ychjl` (`天地劫序傳：幽城幻劍錄`, 2001)**, seguida por **`hsj` (`天地劫外傳：寰神結`, 2002)** reutilizando `traducao/serie/series.redb`.

## 4. Prompt Rápido Para Abrir a Nova Conversa

1. Confirme que o **Antigravity** está aberto no Windows.
2. Ative o conector **Agy Gemini Orchestrator** no chat e envie:
   > `@Agy Gemini Orchestrator continuar Tiandi Jie Project seguindo docs/ROTEIRO_EXECUCAO.md (iniciar Fase 5 QA determinístico de smzz)`