# Auditoria e Pipeline de Texturas `.SAF` e FMVs `.MOV` — `smzz` (`天地劫：神魔至尊傳`, 1999)

Estado atual: **Fase 4B concluída** — Fase 4A commitada (`73b1f3b`, `51/51` `.SAF` Bucket A em `work/smzz/game/en/`), pipeline determinístico `4×` (`tools/smzz/upscale_bucket_b.py` + `cli.py upscale-hd`) gerando texturas HD `4×` **EXCLUSIVAMENTE** para a whitelist exata das **92 artes 2D ilustradas do Bucket B** (`94` entradas em `work/smzz/game/hd/bucket_b_manifest.json` incluindo `zh` + `en` de `Title.saf`/`GAMEOVER.SAF`, `0` Bucket C / `0` mapas tocados), composição HD `4×` nativa em `1080p`/`4K` no `D3D11Presenter` (`runtime/smzz/src/hd_2d.{h,cpp}`) com oclusão exata `RGB555` `1×` em ordem reversa + detecção de fade, correção decimal `CChaTur::DrawTurnNumber` (`0x004054A0`, `p38 -> '0'`, baseline `offset_y=0`) para turnos `1..999`, e legendas literárias EN cronometradas em runtime (`tools/smzz/fmv_subtitles.py` -> `118` cues em `10` `.MOV`, `work/smzz/game/en/smzz_fmv_subtitles.json`). `18/18` C++ + `29/29` Python testes verdes.
Próximo passo: **Fase 5 (`smzz`)** — QA determinístico completo (`agy-vision` `av_plan_l10n` / `av_check_l10n` / `insert_qa_vision` + fechamento Win11 local de `smzz`) antes de iniciar `ychjl` (2001).

---

## 1. Especificação Binária `CSaf` (`SAF\x05`) — Disassembly Verificado em `Sm_win2.exe`

Endereços verificados em `Sm_win2.exe` (`ImageBase = 0x00400000`, `PE32 x86`):
- **`0x0043C280`** `CSaf::CtorFromMgr` (`2` callers) | **`0x0043C2D0`** `CSaf::CtorFromBuf` (`60` callers) | **`0x0043C2F0`** `CSaf::Dtor` (`63` callers)
- **`0x0043C310`** `CSaf::Init` (carrega ponteiros dos 4 chunks) | **`0x0043C3A0`** `CSaf::SelectFrame` (`240` callers) | **`0x0043C400`** `CSaf::SelectLayer` | **`0x0043C430`** `CSaf::SelectPicture` | **`0x0043C460` / `0x0043C4C0`** `CSaf::SelectSound/GetSound`
- **`0x0043C530`** `CSaf::RenderClippedToBuf` (`3` callers) | **`0x0043CB50`** `CSaf::RenderFullToBuf` (`112` callers) | **`0x0043CEF0`** `CSaf::DrawFrame` (`51` callers) | **`0x0043D0B0`** `CSaf::DrawPicture` (`4` callers)
- **`0x004015CF`** `BlitTileRleRgb555` (`5` callers: `0x42E133`, `0x42E396`, `0x43C9BA`, `0x43CD45`, `0x43D2D3`)

### Layout Binário (`1,455` arquivos `SAF\x05` + `1` resíduo `SAP\x05`)
- **Header (`116 B` = `0x74`):**
  - `0x00..0x03`: Magic `"SAF\x05"` (`53 41 46 05`)
  - `0x04`: `u8 version` (`2` em 100% dos 1.455 arquivos)
  - `0x05..0x06`: `u16 header_size` (`116`)
  - `0x07..0x08`: `u16 tile_w` (`30` = `0x1E`, hardcoded em `CSaf::Draw*`)
  - `0x09..0x0A`: `u16 tile_h` (`24` = `0x18`, hardcoded em `CSaf::Draw*`)
  - `0x0B`: `u8 reserved0` (`0`)
  - `0x0C..0x15`: Chunk 1 (Frames): `u16 count`, `u32 table_off`, `u32 chunk_size`
  - `0x16..0x1F`: Chunk 2 (Pictures / tile grids): `u16 count`, `u32 table_off`, `u32 chunk_size`
  - `0x20..0x29`: Chunk 3 (RLE Tiles `30×24`): `u16 count`, `u32 table_off`, `u32 chunk_size`
  - `0x2A..0x33`: Chunk 4 (Embedded PCM audio): `u16 count`, `u32 table_off`, `u32 chunk_size` (`707` arquivos contêm áudio embutido)
  - `0x34..0x73`: `64 B` tail reservado (`301` arquivos têm bytes não-zero — preservados verbatim no codec)
- **Chunk 1 (Frames):** tabela `u32[count]` de offsets absolutos; cada registro tem `8 B` header + `u16 layer_count` + `layer_count × 13 B` (`<HhhBhhh`: `pic_idx` [bit 15 `0x8000` = link externo `[this+0x38]` em `28` arquivos], `offset_x`, `offset_y`, `blend_mode` `0..7`, `p1`, `p2`, `p3`).
- **Chunk 2 (Pictures):** tabela `u32[count]` de offsets absolutos; cada registro tem `u16 cols`, `u16 rows`, `i16[cols*rows]` índices para Chunk 3 (`0` índices negativos em todo o acervo). Dimensão real = `(cols × 30, rows × 24)`.
- **Chunk 3 (Tiles RLE `0x004015CF`):** tabela `u32[count]` de offsets absolutos; cada tile codifica `24` scanlines × `30` pixels `RGB555` (`0` pixels com bit 15 ativo):
  - `ctrl = u8`, `count = (ctrl & 0x3F) + 1` (`1..64`):
    - `(ctrl & 0x40) == 0` (encoder original emite `0x80..0xBF`): cópia literal de `count` `u16 LE` pixels `RGB555` (`rep movsw`)
    - `(ctrl & 0xC0) == 0x40` (`0x40..0x7F`): salto transparente de `count` pixels (`add edi, 2*count`)
    - `(ctrl & 0xC0) == 0xC0` (`0xC0..0xFF`): repetição de `1` pixel `u16 LE` `RGB555` `count` vezes (`rep stosw`)
  - Mapeamento 100% lossless `5-bit <-> 8-bit`: `c8 = (c5 << 3) | (c5 >> 2)` e `c5 = (c8 * 31 + 127) // 255` (bijeção exata nos 32 níveis `0..31`).
  - Nota importante de arte: em `Title.saf` (`5.092` px) e `GAMEOVER.SAF` (`5.301` px), traços de tinta preta pura (`#000000`) da caligrafia original foram gravados como `alpha=0` (transparent skip) sobre o framebuffer preto.
- **Chunk 4 (Sounds):** tabela `u32[count]` de offsets absolutos; cada registro tem `u8 ch`, `u8 bits`, `u16 rate`, `u32 size`, `payload[size]` (preservado byte a byte com recálculo de offsets).
- **Anomalia única no acervo (`1/1,456`):** `Rpg/rpg24/太虛金仙版.SAF` (`41.525 B`, magic `SAP\x05`, caminho `D:\ALL FILE\MOR...`) é um arquivo-projeto de editor de animação deixado por engano no CD2 e jamais carregado por `Sm_win2.exe` (classificado em Bucket C).

### Ferramental Implementado (`tools/smzz/`)
- `tools/smzz/saf_codec.py`: parser, decoder/encoder RLE `RGB555` com deduplicação de tiles, `unpack_saf_to_dir`, `pack_saf_from_dir`, `verify_saf_roundtrip_bytes`.
- `tools/smzz/localize_saf.py`: gerador determinístico de 100% dos `51` `.SAF` do Bucket A em `work/smzz/game/en/` + exportação de pranchas `Antes × Depois` e PNGs para `agy-vision`.
- `tools/smzz/cli.py`: subcomandos `inspect-saf`, `unpack-saf`, `pack-saf`, `verify-saf-roundtrip`, `localize-saf`.
- `tools/smzz/test_smzz_saf_codec.py`: testes unitários e de integração (`22/22` Python verdes + `16/16` C++ verdes; `264/264` originais + `51/51` `en/` `.SAF` verificados em `Misc/Camp/Shop/Face/Stage/Rpg` com **`0` falhas**).

---

## 2. Classificação Auditada dos `1.456` Arquivos `.SAF` (Buckets A / B / C)

Auditoria executada via decodificação + `ch_PP-OCRv4_det_infer.onnx` + inspeção visual em pranchas de contato (`537` candidatos completos + 100% dos cabeçalhos/padrões dos `1.456` arquivos).

| Diretório | Total | Bucket A (Só Texto -> EN 4A) | Bucket A+B (Texto + Arte 2D -> EN 4A + `4×` 4B) | Bucket B (Arte 2D Ilustrada -> `4×` 4B) | Bucket C (`0×` Pixel Art / Sprites / Tiles / Chrome -> Intocado) |
| :--- | ---: | ---: | ---: | ---: | ---: |
| `Misc/` | `48` | `13` | `2` (`Title.saf`, `GAMEOVER.SAF`) | `1` (`MAP_VIE.SAF`) | `32` (`12` UI chrome + `18` sprites/cursors/`SP00x` + `FI_PRO` + `Mag_misc`) |
| `Stage/` | `364` | `36` (`TANM_00..35.SAF`) | `0` | `0` | `328` (`36` `FLOOR_*` + `286` `EANM_*` + `6` `map00-*`) |
| `Face/` | `50` | `0` | `0` | `50` (`48` `FACE*` + `FASE07` + `MAN_FACE`) | `0` |
| `Camp/` | `34` | `0` | `0` | `32` (`camp01..27`, `camp29..33`) | `2` (`Camp00.saf`, `Camp28.SAF` sombras) |
| `Shop/` | `12` | `0` | `0` | `7` (`Shop00/01/03/04/05/09/11`) | `5` (`shop02/06/07/08/10` NPC sprites) |
| `Rpg/` | `399` | `0` | `0` | `0` | `399` (`398` `SAF\x05` + `1` `SAP\x05` `太虛金仙版.SAF`) |
| `Magic/` | `48` | `0` | `0` | `0` | `48` (VFX de magia pixel/sprite; `M2/M5/M12/M16/M40/M61` contêm runas diegéticas) |
| `Sprite/` | `501` | `0` | `0` | `0` | `501` (sprites de batalha de personagens/inimigos) |
| **TOTAL** | **`1,456`** | **`49`** (`51` c/ A+B) | **`2`** | **`90`** (`92` c/ A+B) | **`1,315`** (`0×` intocados + `254` `.FB2`/`.MPL`/`.DTL` de mapa) |

### Regra de Não-Upscale e Runas Diegéticas
- **Bucket C travado em `0×` (NUNCA upscalado):** todos os `501` `Sprite/`, `48` `Magic/`, `399` `Rpg/`, `328` `Stage/` (`FLOOR_*`, `EANM_*`, `map00-*`), `32` `Misc/` chrome/VFX, `2` `Camp/` sombras, `5` `Shop/` NPCs e `254` tiles/mapas `.FB2`/`.MPL`/`.DTL`.
- **Runas/selos diegéticos preservados (não são rótulos de UI):** `Misc/FI_PRO.SAF` (`p18`, tabuleiro 3D em perspectiva `八卦盤` sob o caldeirão de alquimia — os rótulos funcionais da tela já são `CFont` traduzidos na Fase 3B.2), `Misc/Mag_misc.saf` (`元`), `Misc/Man_eff.saf`, `Misc/Sp002l/r.saf` (`封`), `Misc/Sp007l/r.saf`, `Magic/M2/M5/M12/M16/M40/M61.SAF` (selos/talismãs daoístas de efeitos de magia).

---

## 3. Catálogo Completo do Bucket A (`51/51` `.SAF` Traduzidos em `work/smzz/game/en/`)

### 3.1. `15` Arquivos de UI / Telas / Tiras Numéricas (`Misc/`)
| Arquivo | Pics Editados | Original ZH | Localização EN (`en/`) | Alinhamento `series.redb` / Notas |
| :--- | :--- | :--- | :--- | :--- |
| `Misc/Title.saf` *(A+B)* | `p0` | `天地劫` / `神魔至尊傳` | `TIANDI JIE` / `LEGEND OF THE SOVEREIGN` / `GODS & DEMONS` | `天地劫` + `神魔至尊傳`; ambos os selos vermelhos laterais preservados |
| `Misc/GAMEOVER.SAF` *(A+B)* | `p54..p139` | `敗陣` | `DEFEAT` | União de máscara `p65/70/80/139` (incl. `alpha=0`), brilho carmesim + pétalas preservadas |
| `Misc/Cha_tur.saf` | `p0..p13`, `p28..p38`, `p39..p53` | `陽之陣`, `其 一..十`, `陰之陣` | `ALLY PHASE`, `T. 0..9`, `ENEMY PHASE` | Faixas animadas azul/carmesim reconstruídas por mediana horizontal; Fase 4B substituiu `p38` por `'0'` + normalizou `offset_y=0` em `f0..10` + aplicou patch decimal base-10 em `CChaTur::DrawTurnNumber` (`0x004054B8` / `0x004055B1`) para turnos `1..999` (`T. 10`, `T. 11`, `T. 20`, `T. 99`) |
| `Misc/EE_PRO.SAF` | `p0`, `p1..p3` | `火雷冰 幻華冥` + 3 tiras `〇..九` | `FI LT IC / IL LG DK` + `0..9` (laranja/verde/marrom) | Fonte pixel `4×6` + dígitos `5×5` em células exatas `8 px` |
| `Misc/Man_bri.saf` | `p0`, `p1`, `p6` | `移 体 術`, `位 歷`, tira `〇..九` | `MV HP MP`, `LV XP`, `0..9` | Parchment `#F7E7AD` + tinta `#311000` |
| `Misc/Man_pro.saf` | `p0`, `p22`, `p24`, `p32`, `p35` | `位 歷 移 体 術`, `迅烈神魔魂`, watermarks `封/毒`, `p22 封`, `p24 毒`, `火..冥`, tira `〇..九` | `LV XP MV HP MP`, `XN LI SH MO HN`, watermarks `SL/PS` (`x=55/95,y=144`), `p22 SL`, `p24 PS`, `FI..DK`, `0..9` | Alinhado aos `Five Souls` (`Xun/Lie/Shen/Mo/Hun`) de `series.redb` |
| `Misc/Maplup.saf` | `p11`, `p12` | `位階上升`, `位 体 術 技`, tira `〇..九` | `LEVEL UP!`, `LV HP MP SK`, `0..9` | Sem corte nas bordas da caixa `技` (`y=111..124`) |
| `Misc/MIS_BRI.SAF` | `p0`, `p1` | `回合`, tira `〇..九` | `TRN`, `0..9` | Encaixe limpo antes de `/` (`x=112..131`) |
| `Misc/SP_REV.SAF` | `p18`, `p25`, `p27` | `魂力`, `迅烈神魔魂`, 2 tiras `〇..九` | `SOUL`, `XN LI SH MO HN`, `0..9` (marrom/verde) | Consistente com `Man_pro.saf` e `Five Souls` |
| `Misc/Sfman.saf` | `p2`, `p4` | `位`, tira `〇..九` | `LV`, `0..9` | Slot de save (`0x43D570` usa passo `8 px`) |
| `Misc/Fig_misc.saf` | `p2`, `p4`, `p5` | 3 tiras `〇..九` (`p4/p5` têm `+ -` nas células `0..1`) | `0..9` ouro/vermelho/ciano com contorno `#080808` | Células `+ -` preservadas intactas |
| `Misc/ITEM_PRO.SAF` | `p1` | Tira `〇..九` | `0..9` marrom/halo creme | Células `10..13` (`? + -`) preservadas |
| `Misc/Item_win.saf` | `p18` | Tira `〇..九` | `0..9` marrom/halo creme | Células `10..13` preservadas |
| `Misc/Man_int.saf` | `p44` | Tira `〇..九` | `0..9` marrom/halo creme | Células `10..11` preservadas |
| `Misc/MAN_RES.SAF` | `p65`, `p66` | 2 tiras `+ - 〇..九` (vermelho/ciano) | `+ - 0..9` vermelho/ciano com contorno `#080808` | Células `+ -` (`0..1`) preservadas intactas |

### 3.2. `36` Cartões de Capítulo (`Stage/Stage00..35/TANM_00..35.SAF`, `p0`, `330×216`)
- Fundo brocado dourado limpo reconstruído determinísticamente pelo 2º pixel mais claro entre os 36 cartões + inpainting harmônico nas duas colunas verticais de caligrafia (`0` vestígios de tinta preta).
- Todos os 36 títulos seguem os `147` termos travados de `traducao/serie/series.redb` e `SDES_00..35.DAT` (`ACT 0: Lone Path` .. `ACT 33: Frozen Peak's Peerless Blade`, `EXTRA ACT: 200-Coin Empire`).
- **Divergência original documentada:** no jogo original, `TANM_13.SAF` traz a caligrafia `第拾參幕 真相` (traduzido fielmente como `ACT 13 / The Truth`), enquanto `SDES_13.DAT` traz `第十三幕 九曜之廳` (`Act 13: Nine-Star Hall`); já `TANM_23` e `TANM_24` ambos exibem `第貳拾參幕` (`ACT 23`: `Blazing Calamity` e `Netherworld Path`).

---

## 4. Blueprint do Bucket B (`92` `.SAF` Ilustrados 2D -> Overlay HD `4×` no `D3D11Presenter`, Fase 4B)

**Regra:** NUNCA re-inserir arte `4×` reduzida de volta em `.SAF` `320×200`. Na Fase 4B, `ddraw.dll` interceptará a associação `CSaf* -> caminho relativo` na carga e enfileirará quads `4×` nativos em `1080p`/`4K` no `D3D11Presenter` usando `(relPath, frame_idx, rect_320x200)`.

| Grupo Bucket B | Qtd. | Dimensão Nativa | Loader `.SAF` em `Sm_win2.exe` | Call Sites de Blit (`CSaf::SelectFrame`/`DrawFrame`/`RenderFullToBuf`) |
| :--- | ---: | :--- | :--- | :--- |
| `Face/FACE*.SAF` (`48` + `FASE07.SAF`) | `49` | `90×96`..`120×120` | `FACE\FACE%02d.SAF` (`0x0045E798`) -> `0x00408392`/`0x0040843B`, `0x0043A1D2`/`0x0043A27B`, `0x0043A8FF`/`0x0043A9A8` (`CSaf::CtorFromBuf` `0x0043C2D0` -> `CMessageBox::SetFace` `0x00435C10`) | `CMessageBox::Draw` (`0x00434482`, `0x004344E4`, `0x00434573`, `0x00434754`, `0x00434804`, `0x004349D9` -> `CSaf::RenderFullToBuf` `0x0043CB50`; blit retrato `0x00435640` via `0x00401C7B`/`0x00401BE6`) |
| `Face/MAN_FACE.SAF` | `1` | Multi-frame bustos | `FACE\MAN_FACE.SAF` (`0x0046A2D4`) -> `0x0044938E`/`0x004493FB` (`CManFace`) | Telas de status/perfil (`0x00426663`, `0x00427322`, `0x00429981`, `0x00433AD8` -> `0x0043CB50`) |
| `Camp/Image/camp*.SAF` (excl. `Camp00/28`) | `32` | `330×216` (`320×200`) | `CAMP\IMAGE\CAMP%02d.SAF` (`0x0045E520`) -> `0x00404B66`/`0x00404BFA` (`CCamp`, `[this+0x48]`) | `CCamp::Draw` (`0x004044B3` frame 0 backdrop + `0x004044F6` camada animada -> `CSaf::DrawFrame` `0x0043CEF0`) |
| `Shop/Shop{00,01,03,04,05,09,11}.saf` | `7` | `330×216` (`320×200`) | `SHOP\SHOP%02d.SAF` (`0x00469E58`) -> `0x0043FAFA`/`0x0043FB97` (`CShop`, `[this+0x70]`) | `CShop::Draw` (`0x0043F74D` frame 0 backdrop + `0x0043F790` -> `CSaf::DrawFrame` `0x0043CEF0`) |
| `Misc/MAP_VIE.SAF` | `1` | `180×288` | `MISC\MAP_VIE.SAF` (`0x004696A8`) -> `0x0042F16A` | `CMapView::Draw` (`0x0042E7F2`, `0x0042E822` -> `0x0043CB50`) |
| `Misc/Title.saf` *(A+B)* | `1` | `330×192` | `MISC\TITLE.SAF` (`0x0046A558`) -> `0x0044E5AA`/`0x0044E64E` (`CTitle`) | `CTitle::Draw` (`0x0044E38F` -> `CSaf::DrawFrame` `0x0043CEF0`) |
| `Misc/GAMEOVER.SAF` *(A+B)* | `1` | `330×216` | `MISC\GAMEOVER.SAF` (`0x004687C8`) -> `0x0041BE46`/`0x0041BEE7` (`CGameOver`) | `CGameOver::Draw` (`0x0041BD44` -> `0x0043CEF0`; `0x0041C170` -> `0x0043CB50`) |

### Implementação Runtime da Fase 4B (`runtime/smzz/src/hd_2d.{h,cpp}` + `d3d11_presenter.{h,cpp}`)
1. **Pipeline Determinístico `4×` (`tools/smzz/upscale_bucket_b.py` + `cli.py upscale-hd`):** gera `1.717` PNGs `4×` (`1.127` únicos) em `work/smzz/game/hd/` (+ `work/smzz/game/en/hd/` para `Title.saf` e `GAMEOVER.SAF` com tipografia vetorial renderizada nativamente em `4×`) e `work/smzz/game/hd/bucket_b_manifest.json` (`94` fingerprints `CRC32 + span_size`, `0` colisões contra os `1.315` `.SAF` do Bucket C).
2. **Hooks Verificados em `Sm_win2.exe` (`6` sítios em `hd_2d.cpp`, zero overlap com widescreen/VWF):** `CSaf::Init` (`0x0043C310`), `CSaf::Dtor` (`0x0043C2F0`), `CSaf::DrawPicture` (`0x0043D0B0`), `CSaf::RenderFullToBuf` (`0x0043CB50`), `Blit_401BE6` (`0x00401BE6`) e `Blit_401C7B` (`0x00401C7B`). `CSaf::Init` identifica o `.SAF` em `O(1)` por fingerprint binário; `CSaf::RenderFullToBuf` + blitters garantem persistência sem flicker em retratos `CMessageBox`, `CManFace` e `CMapView`.
3. **Oclusão Exata `RGB555` `1×` + Fade no `D3D11Presenter`:** controlada por `hd_2d=1` (`smzz_runtime.ini` / `--hd-2d=0|1` / `SMZZ_HD_2D`). Pass 1 copia `CDib16` `1×` nítido para o alvo intermediário `4×`; Pass 2 desenha os quads Bucket B em ordem do pintor (último desenhado vence em sobreposições, equivalente à avaliação reversa) descartando qualquer texel `1×` sobrescrito por `CFont` VWF, caixas de menu, cursores, `MSG_BOX` ou sprites Bucket C; Pass 3 aplica CRT (mantendo `200` scanlines lógicas) e Pass 4 compõe legendas EN em alta resolução sobre FMVs Bink.

### Legendas Literárias EN para FMVs `.MOV` (`tools/smzz/fmv_subtitles.py` + `cli.py export-fmv-subtitles`)
- **Catálogo completo (`10` `.MOV`, `118` cues cronometrados por `BINK->FrameNum` @ `+0x14`):** `Title.mov` (`1`), `Movie_00.mov` (`10`: prólogo vertical + 5 créditos), `Movie_09.mov` (`26`, `mask_bottom_bar=true` cobrindo tarja ZH queimada), `Movie_10.mov` (`11`: poema + epílogo Yin Jianping), `Movie_11.mov` (`41`: 7 epílogos de companheiros), `Movie_12.mov` (`6`: Xiahou Yi), `Movie_13.mov` (`1`: cartão `續` -> `To Be Continued...`), `Movie_15.mov` (`13`: epílogo final verdadeiro), `Movie_16.mov` (`3`: poema 4 versos + cartão `續`), `Movie_17.mov` (`6`: poema + título + Xiangyang). Revisado editorialmente contra os `147` termos travados em `traducao/serie/series.redb` e exportado em `work/smzz/game/en/smzz_fmv_subtitles.json`.

---

## 5. Auditoria Completa dos `25` Vídeos Bink `.MOV` (`21` `Movie/` + `4` `Magic/`)

Todos os `25` vídeos são `BIKf` `320×200`, áudio estéreo `44.100 Hz` (`15 FPS`, exceto `Movie_01.mov` a `30 FPS`). Auditoria determinística via `ffprobe` + extração de `6–12` keyframes/vídeo + `ch_PP-OCRv4_det_infer.onnx` + inspeção visual completa:

| Arquivo | Duração | Tipo | Texto Queimado / Ação Recomendada (Fase 4B/5) |
| :--- | ---: | :--- | :--- |
| `Magic/magic009/M9.mov`, `M60.mov`, `M70.mov`, `M71.mov` | `21–39 s` | VFX magia (`4` arqs) | **Nenhum texto** — intocados |
| `Movie/Movie_01..08.mov`, `Movie_14.mov` | `9.8–109.9 s` | 3D CGI (`9` arqs) | **Nenhum texto** — intocados |
| `Movie/Forgeite.mov` | `7.53 s` | 3D CGI forja | Apenas runa de cenário no piso Bagua (`0` legendas) — intocado |
| `Movie/Logo.mov` | `15.93 s` | Logo estúdio | `DYNASTY 漢堂國際資訊` — logo institucional (manter original) |
| `Movie/Title.mov` | `5.33 s` | Vinheta título | Caligrafia `天地劫 神魔至尊傳` — legenda EN discreta opcional na Fase 4B |
| `Movie/Movie_00.mov` | `148.00 s` | Abertura 2D | **SIM** — Texto vertical de prólogo (`東嶽泰山...`) -> overlay de legendas EN via `BinkBufferBlit` na Fase 4B |
| `Movie/Movie_09.mov` | `275.53 s` | Cutscene 2D | **SIM** — Legendas ZH fixas no rodapé (`月兒，等等我......`, `除了你，還有誰會......`) -> faixa de legenda EN limpa sobre a tarja inferior na Fase 4B |
| `Movie/Movie_10.mov`, `Movie_11.mov`, `Movie_12.mov`, `Movie_15.mov` | `72–174 s` | `4` Finais / Epílogos 2D | **SIM** — Coluna vertical de narração ZH na borda esquerda -> legendas EN cronometradas na Fase 4B |
| `Movie/Movie_13.mov`, `Movie_16.mov` | `187.8 / 330.1 s` | Créditos finais | **Já bilíngue EN/ZH** (`Producer/總監製`, `DYNASTY`); cartão final `續` (`To Be Continued`) |
| `Movie/Movie_17.mov` | `166.93 s` | Abertura / Trailer 2D | **SIM** — Caligrafia poética (`似劍亦非劍`, `睥睨傲神魔`, `天地劫 神魔至尊傳`) -> legendas EN na Fase 4B |

*(Áudio das cutscenes é trilha musical/SFX estéreo `44.1 kHz` — sem dublagem falada em mandarim que exija transcrição ASR; todo conteúdo verbal está nas legendas/narrações visuais catalogadas acima.)*

---

## 6. Validação Determinística (`agy-vision`) e Smoke Headless (Fase 4A)

- **`agy-vision` (`av_check_l10n` com PaddleOCR v4 ONNX):**
  - `Stage/Stage00/Tanm_00.saf`, `Stage/STAGE09/TANM_09.SAF`, `Stage/Stage35/TANM_35.SAF`, `Misc/Cha_tur.saf` (`p13`, `p53`): **`passed: true` em todas as 7 regras `L10N_*`** (`0` CJK residual, `0` corte, `1.0` match).
  - `Misc/Title.saf` (`p0`) e `Misc/GAMEOVER.SAF` (`p139`): **`L10N_UNTRANSLATED_SOURCE = 0.0` (PASS)**, **`L10N_EXPECTED_TEXT_MISMATCH = 1.0` (PASS)**, **`L10N_BOX_OVERFLOW_CLIP = 0.0` (PASS)** (único alerta heurístico `L10N_MOJIBAKE_GARBLED_GLYPH` é falso-positivo nas hastes verticais largas de `'I'`/`'D'` em fonte display `40–44 px`).
- **QA Visual (`Antes × Depois` + Smoke Live):** revisado em duas rodadas completas por subagente visual sobre todas as pranchas `Misc` + `TANM` e sobre `Sm_win2.exe --headless --lang=en --qa-dump` (`Title.saf` + menu VWF `Start / Load / Continue / Quit` renderizando limpo, centralizado, sem artefatos RLE, sem vazamento CJK e com selos vermelhos intactos).
