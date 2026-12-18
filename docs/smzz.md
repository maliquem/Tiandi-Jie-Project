# Ficha Técnica Medida — `smzz` (`天地劫：神魔至尊傳`, 1999)

Diagnóstico técnico completo da **Fase 1** medido diretamente sobre as imagens originais `天地劫神魔至尊传CD1..2.{mdf,mds}` e os binários extraídos em `work/smzz/`.

## 1. Mídia Original e Layout de Extração (`work/smzz/`)

| Disco | Arquivo `.mdf` | Setores (`2352 B`) | Modo de Setor | Volume ID (PVD) | Data PVD | Faixas CD-DA | Arquivos Extraídos | Bytes Extraídos |
| :--- | :--- | ---: | :--- | :--- | :--- | :--- | ---: | ---: |
| **CD1** | `天地劫神魔至尊传CD1.mdf` (`554,204,112 B`) | `235,631` | Mode 2 XA Form 1 (`+24 B`) | `SWORDMAN_1` | `2003-02-12` (remaster ISO) | Nenhuma (`diff = 0`) | `679` | `480,755,747 B` |
| **CD2** | `天地劫神魔至尊传CD2.mdf` (`760,695,600 B`) | `323,425` | Mode 1 (`+16 B`) | `SWORDMAN_2` | `1999-07-21 14:05` | Nenhuma (`diff = 152` pad) | `1,624` | `659,429,152 B` |

- **Sem faixas Redbook CD-DA:** ambos os `.mds` (`486 B`, Alcohol 120% v1.2) contêm sessão única de dados; toda a trilha sonora já está em MP3 (`CD1/Music/Music_00..62.mp3`, 22 arquivos, `54.7 MB`).
- **Precedência de Merge No-CD (`work/smzz/game/`):**
  - `CD2/SWORDMAN/` contém `Camp/` (70), `Face/` (50), `Movie/` (21), `Rpg/` (617), `Shop/` (12) e `Stage/` (854).
  - `CD1/` contém os executáveis, DLLs, `Magic/` (52), `Misc/` (62), `Music/` (22), `Sprite/` (502) e **16 arquivos de hotfix** (`Rpg/Rpg17/EVENT_17.COD` + 15 arquivos em `Stage/`, dos quais **14 diferem** da prensagem de `1999-07-21` do CD2: `EVENT_02/04/08/13/15/23/28/29/31.COD`, `map08.dtl`, `MEVT_08.DAT`, `MAN_29/30/35.DAT`).
  - Na árvore unificada `work/smzz/game/` (`2,268` arquivos, `1,134,827,768 B`), `CD2/SWORDMAN/*` forma a base e `CD1/*` é sobreposto por cima, preservando todos os hotfixes oficiais de `1999-07-30`.

## 2. Executáveis e Bibliotecas (PE32 x86, MSVC 6.0)

| Binário | Tamanho | Timestamp (UTC) | Entry Point | Papel Medido no Código | SHA-256 (prefixo) |
| :--- | ---: | :--- | :--- | :--- | :--- |
| `Swordman.exe` | `446,464 B` | `1999-07-30 02:39:46` | `0x00451E90` | Build **Fullscreen** (`E:\Taiwan_work\Program\Taiwan_Program\*.cpp`) | `62256582417025dd` |
| `Sm_win1.exe` | `446,464 B` | `1999-07-30 02:54:04` | `0x00451FC0` | Build **Windowed 1× (`320×200`)** (`Taiwan_Win_ Program`, `AdjustWindowRect` `320×200` em `0x004502FB`) | `11495795ddef7407` |
| `Sm_win2.exe` | `446,464 B` | `1999-07-30 02:55:16` | `0x00451FD0` | Build **Windowed 2× (`640×400`)** (`AdjustWindowRect` `640×400` em `0x004502FB`) | *(idêntico a `Sm_win1` salvo geometria 2×)* |
| `binkw32.dll` | `167,936 B` | `1999` | PE32 DLL | RAD Game Tools Bink Video (`_BinkOpen@8`, `_BinkDoFrame@4`, `_BinkCopyToBuffer@28`) | — |
| `mss32.dll` | `331,776 B` | `1999` | PE32 DLL | Miles Sound System (`_AIL_open_stream@12`, `_AIL_waveOutOpen@16`) | — |
| `MP3DEC.ASI` | `126,976 B` | `1999` | PE32 ASI | Plugin decodificador MP3 do Miles Sound System | — |

- **Seções PE (`Swordman.exe`):** `.text` (`0x00401000`, `0x59385 B`), `.rdata` (`0x0045B000`, `0x285E B`), `.data` (`0x0045E000`, `0x13294C B` virtual / `0xE000 B` raw), `.rsrc` (`0x00591000`, `0xD08 B`).
- **Imports do Sistema:** `KERNEL32.dll` (62), `USER32.dll` (24), `GDI32.dll` (2 — apenas `StretchDIBits` e `GetStockObject`), `ADVAPI32.dll` (1 — `RegOpenKeyExA`), `WINMM.dll` (5 — `timeSetEvent`, `timeBeginPeriod`, `timeGetDevCaps`, `timeEndPeriod`, `timeKillEvent`), `DDRAW.dll` (1 — `DirectDrawCreate`), `DSOUND.dll` (1 — `DirectSoundCreate`).

## 3. Proteção de CD e Registro (Diagnóstico para No-CD / Portable)

- **Zero DRM comercial:** não há SafeDisc, SecuROM, StarForce nem setores defeituosos intencionais.
- **Rotina de checagem de CD (`0x004129A0` em `Swordman.exe`):**
  1. Varre letras `C:\` até `Z:\` (`0x004683A0`) chamando `GetDriveTypeA` (`IAT 0x0045B028`) à procura de `DRIVE_CDROM` (`5`). Se nenhum drive ótico existir na máquina (comum no Windows 11), exibe `'程式無法找到任何光碟機'` e aborta.
  2. Pede/valida o CD2 via `GetVolumeInformationA` (`IAT 0x0045B038`) comparando o rótulo do volume com `'SWORDMAN_2'` (`0x00468354`) e monta o prefixo `'X:\SWORDMAN\'` (`0x004682FC`).
  3. **Tabela de Caminhos (`0x0045F8C0..0x00465000`, 52 pares de slots de `0x100 B`):** mantém pares de prefixos relativos (`MOVIE\`, `SHOP\`, `FACE\`, `CAMP\IMAGE\`, `CAMP\SCRIPT\`, `RPG\RPG00..26\`, `STAGE\STAGE00..35\`) para resolver assets locais vs CD.
- **Registro (`0x00403169` em `Swordman.exe` / `0x0040312E` em `Sm_win1.exe`):**
  - Abre `HKLM\SOFTWARE\漢堂資訊\天地劫\1.00.000` (`0x0045E09C`) com `KEY_READ` (`0x20019`, que em x64 redireciona para `WOW6432Node` ou falha caso o jogo não tenha sido instalado via InstallShield 5).
- **Solução Fase 2:** DLL proxy (`ddraw.dll` ou `winmm.dll` / launcher hook) que neutralize `0x004129A0` redirecionando o prefixo de CD para `.\` (diretório local `work/smzz/game/`) e virtualize `RegOpenKeyExA` sem tocar no registro do Windows 11.

## 4. Vídeo, Resolução Interna Real e Frame Pacing (FPS Nativo)

- **Resolução interna verdadeira = `320×200` @ 16-bit `RGB555` (`CDib16`):**
  - Ao contrário da hipótese inicial de `640×480`, a engine renderiza em um framebuffer software `CDib16` de **`320×200` pixels** em **16-bit `RGB555`** (`0x7C00` R, `0x03E0` G, `0x001F` B; `pitch = 640` bytes/linha = `0x0280`).
  - Os vídeos Bink (`CD1/Magic/*/M*.mov` e `CD2/SWORDMAN/Movie/Movie_00..20.mov`, assinatura `BIKf`) também são nativamente **`320×200` a `15 FPS`**.
  - Em `Sm_win1.exe`/`Sm_win2.exe`, a apresentação final usa um único `GDI32!StretchDIBits` (`0x00405D3C` / `0x00405D7C`) para `320×200` (1×) ou `640×400` (2×).
  - **Implicação para 1080p, 4K e CRT:** `320×200` era exibido em monitores CRT 4:3 com pixel aspect ratio vertical `1.2×` (`320×240` efetivo). No runtime moderno (D3D11/OpenGL sobre o buffer `320×200` interceptado em `StretchDIBits`), podemos oferecer:
    - **4:3 CRT autêntico:** `1440×1080` em 1080p e `2880×2160` em 4K (`9×` horizontal exato!) com filtro sharp-bilinear/pixellate + shader CRT configurável.
    - **Pixel-perfect quadrado (`16:10`):** `1600×1000` (5×) em 1080p e `3200×2000` (10×) em 4K.
- **FPS Nativo Medido = `25.0 FPS` (`40 ms/tick` via `WINMM!timeSetEvent`):**
  - Em `0x0044F678..0x0044F6A5` (`Swordman.exe`), a engine chama `timeBeginPeriod(uRes)` e `timeSetEvent(40 / uRes, uRes, 0x0044F6B0, 0, TIME_PERIODIC)` (`mov eax, 0x28` = `40 ms`).
  - O callback `0x0044F6B0` incrementa o contador global de ticks `[0x0058F12C]` e compara o contador sub-segundo `[0x0058F128]` contra **`25` (`cmp eax, 0x19`)**, gravando a taxa anualizada `[0x0058F130]` (`'平均更新率 : %d'`).
  - **Estratégia para 60 FPS sem acelerar a lógica:** aumentar `timeSetEvent` diretamente de `25 Hz` para `60 Hz` aceleraria animações e timers de jogo em `2.4×`. Na Fase 2, o presenter moderno deve rodar a **60 Hz** (cursor de hardware/overlay, fade/interpolação temporal de quadros, CRT scanline sync e Bink pacing suave) mantendo o relógio lógico de simulação da engine ancorado em `25 Hz` (`40 ms`), além de investigar interpolação de pan de câmera (`CMapView` / `CManMover`).

## 5. Encoding, Fonte Bitmap e Formatos de Arquivos

- **Encoding confirmado:** **Big5 / CP950 (Chinês Tradicional — Taiwan)** em 100% dos textos (`.MSG`, `.DAT`, strings de `.data` em `Swordman.exe` e `Sprite/man004/Stg4.txt`).
- **Independência de Locale no Windows 11:** o jogo **não importa** `CreateFontA`, `TextOutA` nem `GetGlyphOutlineA`. Todo texto in-game é desenhado por software (`CFont`, `0x004162F8`) lendo `MISC\TFONT.DAT`; apenas o título da janela (`CreateWindowExA`) e `MessageBoxA` de erro usam ANSI do sistema (facilmente convertidos para `CreateWindowExW`/`MessageBoxW` via hook UTF-16).
- **Fonte `Misc/Tfont.dat` (`330,984 B` = `13,791` glifos × `24 B`):**
  - Cada glifo tem `24 bytes` (`12 linhas × 16 bits Big-Endian`, ocupando `12×12` pixels nos bits mais significativos).
  - Layout interno medido em `CFont::Init` (`0x004162F8`):
    1. **Slots `0..255` (`6,144 B`):** tabela **ASCII single-byte (`< 0x80`) já com avanço nativo half-width de `6×12` pixels** (`sar eax, 1` em `0x0041642F`, ex.: slot `33` = `'!'`).
    2. **Slots `256..663` (`408` glifos):** símbolos/pontuação Big5 (`0xA140..0xA3FE`).
    3. **Slots `664..6064` (`5,401` glifos):** Hanzi Big5 Nível 1 (`0xA440..0xC67E`).
    4. **Slots `6065..13790` (`7,726` glifos):** Hanzi Big5 Nível 2 (`0xC940..0xF9FE`).
  - **Vantagem para `ZH -> EN`:** a engine já renderiza ASCII `0x20..0x7E` em meia-largura (`6×12`, ~48–50 caracteres por linha em `320×200`)! Com um pequeno hook em `0x0041642F` podemos adicionar **VWF (Variable-Width Font `4..8×12`)** e word-wrap automático para prosa em inglês de alta qualidade.

### Resumo dos Formatos de Dados (`work/smzz/game/`)

| Extensão | Qtd. (CD1+CD2) | Volume | Assinatura / Estrutura Medida | Escopo de Localização / Runtime |
| :--- | ---: | ---: | :--- | :--- |
| `.MSG` | `80` | `400 KB` | Tabela de índices `uint32 LE` + strings Big5 terminadas em `0x00` com códigos de controle (`0x02` opção, etc.) em `Misc/`, `Stage/*/EMSG_*.MSG`, `Rpg/*/*.MSG`, `Camp/Script/` | **Tradução principal (`gametrans`)** |
| `.DAT` | `288` | `704 KB` | Structs binários de tamanho fixo com strings Big5 embutidas: `Item_dat.dat` (`68,068 B`), `Mag_dat.DAT` (`15,264 B`, ex. `'氣愈之術'`), `Man_base.dat` (`6,728 B`, ex. `'殷劍平'`), `SDES_*.DAT` (`128 B`, ex. `'第一幕  因緣'`, `'敵全滅'`) | **Tradução de UI/itens/magias/nomes (`gametrans`)** |
| `.EXE` (`.data`) | `3` | `446 KB` cada | Strings Big5 hardcoded em `0x0045E040..0x00469000` (menus de acampamento `'空明流轉'`, `'五魂化蘊'`, prompts `'確定要準備出發了嗎？'`, mensagens de sistema) | **Tabela de strings / hook de localização** |
| `.COD` | `148` | `313 KB` | Bytecode de eventos/gatilhos (`EVENT_*.COD`, `JUDGE_*.COD`, `XY_*.COD`); referencia índices de `.MSG` (verificar se algum `.COD` embute literais Big5) | **Auditoria de referências / ponteiros** |
| `.SAF` | `1,456` | `630.9 MB` | Magic `SAF\x05` (`53 41 46 05`) + tabela de offsets/frames de sprites e UI (`Title.saf`, `CAMP_MEN.SAF`, `ITEM_MEN.SAF`, `CHA_TUR.SAF`, `GAMEOVER.SAF`, `STAGE*/FLOOR_*.SAF` títulos de fase) | **Extração + OCR/tradução de texturas com texto (`gametrans` + `agy-vision`)** |
| `.FB2` / `.MPL` / `.DTL` | `254` | `85.0 MB` | Mapas táticos/RPG: `CEL\xD0\x07` (`.FB2` tiles), `MPL\xD0\x07` (`.MPL` layout/paleta), `.dtl` (colisão/terreno) | Somente leitura (verificar se há placas gráficas) |
| `.MOV` | `25` | `362.8 MB` | Magic `BIKf` (RAD Bink Video `320×200` @ 15 FPS: 4 magias no CD1 + 21 cutscenes em `Movie/` no CD2) | Verificar se cutscenes possuem texto/narração para legendas |
| `.MP3` | `22` | `54.7 MB` | MPEG Audio (`Music_00..62.mp3`) decodificado via `mss32.dll` + `MP3DEC.ASI` | Nenhuma alteração necessária |
| `GAMEDATA.GCF` | `1` | `8,138 B` | Ofuscado com `XOR 0xA5` (`dec[0..3] = 07 00 00 00`, flags/config global) | Suportado nativamente em `work/smzz/game/` |
