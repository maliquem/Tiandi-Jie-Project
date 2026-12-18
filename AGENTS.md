# AGENTS.md — Tiandi Jie Project
Regras do repositorio para modernizacao e traducao ZH -> EN dos 3 jogos Tiandi Jie (1999-2002).
Estado atual: Fase 4A de `smzz` concluida (Fase 3B.2 commitada em `1ebd019`; codec lossless `SAF\x05` `tools/smzz/saf_codec.py` + `localize_saf.py` com `264/264` round-trips originais + `51/51` `en/` 100% lossless em `RGB555`; auditoria completa de `1.456` `.SAF` + `25` `.MOV` em `docs/smzz_textures.md` — Bucket A = `51` texturas com texto, Bucket B = `92` artes 2D ilustradas c/ call sites `CSaf` mapeados, Bucket C = `1.315` pixel art/sprites/tiles travados em `0x`; **100% do Bucket A (`51/51` `.SAF`: `15` `Misc/` + `36` `Stage/*/TANM_00..35.SAF`) traduzido `ZH -> EN` em `work/smzz/game/en/`**, validado no `agy-vision` e em smoke silencioso `Sm_win2.exe --headless --lang=en --qa-dump` com `Title.saf` + menu VWF centralizado; `16/16` C++ + `22/22` Python testes verdes).
Proximo passo: Fase 4B de `smzz` (1999) — upscale HD `4x` **APENAS** nas `92` artes 2D ilustradas do Bucket B composto nativamente no `D3D11Presenter` + legendas EN em runtime sobre os `11` `.MOV` com texto + Fase 5 QA deterministico (`agy-vision`).

## 1. Jogos e slugs (medido em `Jogos/`)
| Slug | Jogo | Ano | Pasta de midia (`Jogos/`) | Midia local |
| :--- | :--- | :--- | :--- | :--- |
| `smzz` | Tiandi Jie: Shenmo Zhizun Zhuan (天地劫：神魔至尊傳) | 1999 | `Jogos/Tiandi Jie Shenmo Zhizun Zhuan (天地劫：神魔至尊傳, 1999)/` | 2 CDs (`.mdf`/`.mds`) |
| `ychjl` | Tiandi Jie Prequel: Youcheng Huanjian Lu (天地劫序傳：幽城幻劍錄) | 2001 | `Jogos/Tiandi Jie Prequel Youcheng Huanjian Lu (天地劫序傳：幽城幻劍錄, 2001)/` | 5 CDs (`.mdf`/`.mds`) + manual |
| `hsj` | Tiandi Jie Gaiden: Huan Shen Jie (天地劫外傳：寰神結) | 2002 | `Jogos/Tiandi Jie Gaiden Huan Shen Jie (天地劫外傳：寰神結, 2002)/` | 4 CDs (`.mdf`/`.mds`) + patch `1.06E` + manual |

## 2. Objetivos e diretrizes (decisao dela, 2026-12-18)
- Ordem de execucao: cronologica, um jogo por vez — 1) `smzz` (1999), 2) `ychjl` (2001), 3) `hsj` (2002).
- Traducao ZH -> EN de alta qualidade de textos e texturas com texto, via `gametrans` e `agy-vision`.
- Orquestracao do projeto: Gemini com Carbon.
- Modelos de traducao: priorizar Opus e Sonnet enquanto houver cota (limite cheio); se a cota acabar no meio, Neon e Hydrogen assumem a partir dos checkpoints sem perder progresso.
- Execucao nativa em Windows 11 sem montar CDs (No-CD / leitura local de assets).
- **Widescreen real (16:9 sem esticar imagem):** expandir o viewport horizontal real da camera/mapa para preencher 16:9 (1080p e 4K) mantendo proporcao de pixel correta (nunca esticar 4:3 para 16:9; cenas/telas fixas 4:3 ou mapas menores que o viewport usam centralizacao limpa sem distorcao) + suporte a shaders CRT.
- **Politica de texturas e upscale:** traduzir texturas com texto via `gametrans` + `agy-vision`; aplicar **upscale HD (4x) APENAS em arte 2D ilustrada** (retratos/bustos pintados `Face/`, CGs, ilustracoes 2D), **NUNCA em pixel art, sprites ou tiles de mapa**.
- Rodar a 60 FPS (caso o original rode abaixo de 60 FPS), preservando velocidade logica correta.

## 3. Layout do repositorio
- `Jogos/` — midia original somente leitura; proibido modificar ou commitar.
- `work/<slug>/` — instalacao/extracao local dos jogos (ignorado no git).
- `traducao/serie/` — banco e documentos compartilhados da trilogia (`series.redb`, `biblia_serie.md`, `glossario_serie.md`).
- `traducao/<slug>/` — projeto `gametrans` individual vinculado a `traducao/serie/series.redb`.
- `runtime/` — wrappers, patches, configuracao de scaling/CRT e codigo de modernizacao.
- `docs/` — plano mestre (`docs/PLANO.md`) e fichas tecnicas por jogo (`docs/<slug>.md`).

## 4. Convencoes obrigatorias do projeto
- Toda traducao usa `gametrans` vinculado a `traducao/serie/series.redb` com trava Passo 1 -> Passo 2 -> Passo 3.
- Toda reinsercao de texto/textura passa por QA deterministico `agy-vision` (`insert_qa_vision` / `av_plan_l10n` / `av_check_l10n`).
- Nao assumir formato de arquivo, encoding ou FPS sem medir no executavel/assets extraidos de cada jogo.
- Fonte unica de status e prioridades: `docs/PLANO.md`.
