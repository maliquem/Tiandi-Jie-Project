# Tiandi Jie Project (天地劫三部曲)

Projeto de **tradução para inglês (`ZH → EN`)** e **modernização para Windows 11** da trilogia clássica da Han-Tang International (漢堂國際資訊):

1. **Tiandi Jie: Shenmo Zhizun Zhuan** (`天地劫：神魔至尊傳`, 1999) — slug `smzz` — **100% concluído e certificado** (`docs/smzz_qa_report.md`)
2. **Tiandi Jie Prequel: Youcheng Huanjian Lu** (`天地劫序傳：幽城幻劍錄`, 2001) — slug `ychjl` — **100% concluído e certificado** (`docs/ychjl_qa_report.md`)
3. **Tiandi Jie Gaiden: Huan Shen Jie** (`天地劫外傳：寰神結`, 2002 `v1.06E`) — slug `hsj` — **100% texto/FMVs/texturas Bucket A/pack HD 4× Bucket B + runtime Win11 C++20/D3D11 pronto** (`docs/hsj_runtime.md`; resta apenas `Exe/Rpg_clean.exe` sem StarForce `v3.03.017` para bind de RVAs `.text` e captura ao vivo)

## Estado Consolidado da Trilogia (`master`)

| Jogo | Tradução `ZH → EN` | Texturas & FMVs | Pack HD `4×` (2D apenas) | Runtime Win11 C++20/D3D11 | QA & Testes |
| :--- | :--- | :--- | :--- | :--- | :--- |
| **`smzz` (1999)** | `178/178` cenas (`5.294` linhas) | `51/51` `.SAF` + `118` cues (`10` `.MOV`) | `92/92` artes 2D (`0` pixel art tocada) | `runtime/smzz/ddraw.dll` (widescreen `428×200`, VWF, CRT, 60 Hz) | `18/18` C++ · `34/34` Python · `20` capturas `1080p` |
| **`ychjl` (2001)** | `530/530` cenas (`13.031` linhas) | `72/72` `.SF2` + `80` cues (`7` FMVs) | `86` `.SF2` (ZH+EN) + `355` `.JPG` (`7.838` Bucket C `1×`) | `runtime/ychjl/ddraw.dll` (widescreen `856×480`, VWF, CRT, 60 Hz) | C++ + `40/40` Python · `15/15` capturas `1080p` |
| **`hsj` (2002 `v1.06E`)** | `373/373` cenas (`8.205` linhas) | `66/66` `.SF2` + `125` cues (`9/12` FMVs) | `69` `.SF2` (ZH+EN) + `231` `.JPG` (`6.059` Bucket C `1×`) | `runtime/hsj/ddraw.dll` (preflight StarForce, D3D11 60 Hz, No-CD `PLAY_DISC`, `Dynasty`, `en/`, FMV, HD `4×`) | C++ + `42/42` Python · `agy-vision` `passed=true` (aguarda `Rpg_clean.exe` p/ Fase 5 ao vivo) |

## Objetivos

- **Tradução de alta qualidade (`ZH → EN`):** localização completa de textos e texturas com texto utilizando **`gametrans`** (com Bíblia e Glossário compartilhados entre os 3 jogos) e QA determinístico via **`agy-vision`**.
- **Compatibilidade moderna (Windows 11) sem CDs:** execução direta a partir de arquivos locais (sem necessidade de montar imagens de CD ou alterar a localidade global do Windows).
- **Alta resolução e Shaders CRT:** suporte a scaling limpo para **1080p e 4K**, preservando nitidez e incluindo suporte configurável a **shaders CRT**.
- **60 FPS:** análise do frame pacing nativo de cada jogo e modernização para **60 FPS** (onde o original operar abaixo disso), sem alterar a velocidade real da jogabilidade.

## Estrutura do Projeto

```text
Tiandi Jie Project/
├── AGENTS.md           # Regras e convenções do repositório
├── README.md           # Visão geral do projeto
├── docs/
│   └── PLANO.md        # Plano técnico mestre e status das fases
├── traducao/
│   └── serie/          # Banco, Bíblia e Glossário compartilhados da trilogia (gametrans)
├── runtime/            # Wrappers Win11 C++20/D3D11 (smzz, ychjl, hsj), scaling/CRT e 60 Hz
├── tools/              # Codecs, extratores No-CD, localização gráfica, HD 4× e QA (smzz, ychjl, hsj)
├── Jogos/              # (Ignorado no git) Mídias originais fornecidas pelo usuário
└── work/               # (Ignorado no git) Extrações e builds locais de trabalho
```

## Aviso Legal

Este repositório contém apenas documentação, ferramentas, traduções e patches de modernização. As mídias originais em `Jogos/` (`.mdf`/`.mds`, manuais e executáveis comerciais) pertencem aos seus respectivos detentores de direitos autorais e são ignoradas pelo Git.
