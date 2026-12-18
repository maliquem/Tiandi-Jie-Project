# AGENTS.md — Tiandi Jie Project
Regras do repositorio para modernizacao e traducao ZH -> EN dos 3 jogos Tiandi Jie (1999-2002).
Estado atual: Fase 4B de `smzz` concluida (Fase 4A commitada em `73b1f3b`; pipeline `4x` `tools/smzz/upscale_bucket_b.py` gerando texturas HD **EXCLUSIVAMENTE** para a whitelist exata das `92` artes 2D do Bucket B em `work/smzz/game/hd/` + `en/hd/` com `0` Bucket C / `0` mapas tocados; composicao HD `4x` nativa no `D3D11Presenter` via `runtime/smzz/src/hd_2d.{h,cpp}` com oclusao exata `RGB555` `1x` + fade e `hd_2d=1`; patch decimal `CChaTur::DrawTurnNumber` `0x004054A0` para turnos `1..999`; `118` legendas literarias EN em runtime sobre os `10` `.MOV` com texto via `tools/smzz/fmv_subtitles.py` -> `work/smzz/game/en/smzz_fmv_subtitles.json`; build Win32 Release `0` erros/`0` warnings `/W4`, `18/18` C++ + `29/29` Python testes verdes + smoke headless `Movie_00` + `Title.saf 4x` validado).
Proximo passo: Fase 5 de `smzz` (1999) — QA deterministico completo (`agy-vision` `av_plan_l10n` / `av_check_l10n` / `insert_qa_vision`) e fechamento local Win11 antes de iniciar `ychjl` (2001).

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
