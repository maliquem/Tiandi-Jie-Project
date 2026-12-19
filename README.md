# Tiandi Jie Project (天地劫三部曲)

Projeto de **tradução para inglês (`ZH → EN`)** e **modernização para Windows 11** da trilogia clássica da Han-Tang International (漢堂國際資訊):

1. **Tiandi Jie: Shenmo Zhizun Zhuan** (`天地劫：神魔至尊傳`, 1999) — slug `smzz` — **100% concluído e certificado** (`docs/smzz_qa_report.md`)
2. **Tiandi Jie Prequel: Youcheng Huanjian Lu** (`天地劫序傳：幽城幻劍錄`, 2001) — slug `ychjl` — **100% concluído e certificado** (`docs/ychjl_qa_report.md`)
3. **Tiandi Jie Gaiden: Huan Shen Jie** (`天地劫外傳：寰神結`, 2002 `v1.06E`) — slug `hsj` — **100% concluído e certificado via engine nativa limpa `HsjNative.exe`** (`docs/hsj_qa_report.md`, `0%` StarForce `Rpg.exe`/`protect.dll`)

> **Trilogia Tiandi Jie 100% concluída e certificada em Windows 11 (`smzz` + `ychjl` + `hsj`).**

## Estado Consolidado da Trilogia (`master`)

| Jogo | Tradução `ZH → EN` | Texturas & FMVs | Pack HD `4×` (2D apenas) | Runtime Win11 C++20/D3D11 | QA & Testes |
| :--- | :--- | :--- | :--- | :--- | :--- |
| **`smzz` (1999)** | `178/178` cenas (`5.294` linhas) | `51/51` `.SAF` + `118` cues (`10` `.MOV`) | `92/92` artes 2D (`0` pixel art tocada) | `runtime/smzz/ddraw.dll` (widescreen `428×200`, VWF, CRT, 60 Hz) | `18/18` C++ · `34/34` Python · `20` capturas `1080p` |
| **`ychjl` (2001)** | `530/530` cenas (`13.031` linhas) | `81/81` `.SF2` + `80` cues (`7` FMVs) | `87` `.SF2` (ZH+EN) + `355` `.JPG` (`7.838` Bucket C `1×`) | `runtime/ychjl/ddraw.dll` (widescreen `856×480`, VWF, CRT, 60 Hz) | C++ + `40/40` Python · `15/15` capturas `1080p` |
| **`hsj` (2002 `v1.06E`)** | `373/373` cenas (`8.205` linhas) | `68/68` `.SF2` + `125` cues (`9/12` FMVs) | `69` `.SF2` (ZH+EN) + `231` `.JPG` (`6.057` Bucket C `1×`) | `runtime/hsj/HsjNative.exe` + `ddraw.dll` (Fases `N1..N5`: 0% StarForce, VWF, widescreen `856×480`, CRT, 60 Hz) | `hsj_runtime_tests` `ALL PASSED` · `23/23` Python stdlib (+ `42/42` Fase 4B) · `16/16` capturas `1080p` · `18/18` `av_check_dump` |

## Objetivos

- **Tradução de alta qualidade (`ZH → EN`):** localização completa de textos e texturas com texto utilizando **`gametrans`** (com Bíblia e Glossário compartilhados entre os 3 jogos) e QA determinístico via **`agy-vision`**.
- **Compatibilidade moderna (Windows 11) sem CDs:** execução direta a partir de arquivos locais (sem necessidade de montar imagens de CD ou alterar a localidade global do Windows).
- **Alta resolução e Shaders CRT:** suporte a scaling limpo para **1080p e 4K**, preservando nitidez e incluindo suporte configurável a **shaders CRT**.
- **60 FPS:** análise do frame pacing nativo de cada jogo e modernização para **60 FPS** (onde o original operar abaixo disso), sem alterar a velocidade real da jogabilidade.

## Release Standalone (Windows 11)

Para montar ou validar de forma determinística as 3 pastas independentes prontas para jogar em `Release/` (com `EN + VWF + Widescreen 16:9 + HD 2D 4× + CRT`, zero arquivos temporários e zero StarForce no `hsj`):

```powershell
py -3 tools/build_release.py --verify-smoke
py -3 tools/audit_trilogy_l10n.py
```

Relatório completo da auditoria forense da trilogia em `docs/TRILOGY_AUDIT_REPORT.md`.

Pastas geradas em `Release/` (ignoradas pelo Git, com manifesto em `Release/release_manifest.json`):

1. `Release/1 - Tiandi Jie - Shenmo Zhizun Zhuan (1999)/` — iniciar por `Play Shenmo Zhizun Zhuan.bat` (`Sm_win2.exe` + `ddraw.dll`)
2. `Release/2 - Tiandi Jie Prequel - Youcheng Huanjian Lu (2001)/` — iniciar por `Play Youcheng Huanjian Lu.bat` (`exe\RPG.exe` + `exe\ddraw.dll`)
3. `Release/3 - Tiandi Jie Gaiden - Huan Shen Jie (2002)/` — iniciar por `Play Huan Shen Jie.bat` (`Exe\HsjNative.exe`, 0% StarForce)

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
├── tools/              # Codecs, extratores No-CD, localização gráfica, HD 4×, QA e build_release.py
├── Jogos/              # (Ignorado no git) Mídias originais fornecidas pelo usuário
├── work/               # (Ignorado no git) Extrações e builds locais de trabalho
└── Release/            # (Ignorado no git) 3 pacotes standalone prontos para jogar no Windows 11
```

## Aviso Legal

Este repositório contém apenas documentação, ferramentas, traduções e patches de modernização. As mídias originais em `Jogos/` (`.mdf`/`.mds`, manuais e executáveis comerciais) pertencem aos seus respectivos detentores de direitos autorais e são ignoradas pelo Git.
