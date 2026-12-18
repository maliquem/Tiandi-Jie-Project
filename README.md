# Tiandi Jie Project (天地劫三部曲)

Projeto de **tradução para inglês (`ZH → EN`)** e **modernização para Windows 11** da trilogia clássica da Han-Tang International (漢堂國際資訊):

1. **Tiandi Jie: Shenmo Zhizun Zhuan** (`天地劫：神魔至尊傳`, 1999) — slug `smzz`
2. **Tiandi Jie Prequel: Youcheng Huanjian Lu** (`天地劫序傳：幽城幻劍錄`, 2001) — slug `ychjl`
3. **Tiandi Jie Gaiden: Huan Shen Jie** (`天地劫外傳：寰神結`, 2002) — slug `hsj`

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
├── runtime/            # (Futuro) Wrappers, hooks Win11, scaling/CRT e patches 60 FPS
├── Jogos/              # (Ignorado no git) Mídias originais fornecidas pelo usuário
└── work/               # (Ignorado no git) Extrações e builds locais de trabalho
```

## Aviso Legal

Este repositório contém apenas documentação, ferramentas, traduções e patches de modernização. As mídias originais em `Jogos/` (`.mdf`/`.mds`, manuais e executáveis comerciais) pertencem aos seus respectivos detentores de direitos autorais e são ignoradas pelo Git.
