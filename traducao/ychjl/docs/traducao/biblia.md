# Bíblia de Localização — Tiandi Jie Prequel: Youcheng Huanjian Lu (天地劫序傳：幽城幻劍錄)

- **Série/Universo:** Tiandi Jie Trilogy (天地劫三部曲)
- **Tom geral:** High-stakes classical Wuxia & Xianxia tactical drama: dignified, atmospheric, emotionally resonant, with sharp banter among companions and ominous mythic weight in the Underworld and final acts.
- **Época/Ambientação:** Northern Song-inspired mythic Jianghu (Central Plains, Kaifeng Imperial Capital, Mount Song, Kongtong, Xiangyang) colliding with the Underworld (Underworld Youdu, Sanhuang Nether Plain, Abyss of Crimson Refinement) and ancient Three Realms cosmology rooted in the Yellow Emperor vs. Chiyou mythos.
- **Temas centrais:** Fate vs. free will amid the Three Realms apocalyptic cycle, Righteousness, sect hypocrisy, and true chivalry in the Jianghu, Sacrifice, memory, and the thin boundary between deity and demon (神與魔)
- **Âncoras estilísticas:** Jin Yong & Gu Long classic Wuxia translated with crisp literary discipline (Anna Holmwood / Gigi Chang); Final Fantasy Tactics / Tactics Ogre (Alexander O. Smith) for tactical gravitas, brisk combat barks, and clean UI economy; Classical Xianxia mythological resonance for Three Realms decrees, Underworld lore, and divine relics
- **Leitmotifs:** Heaven and Earth Calamity (天地劫) — cyclical tribulation fracturing the boundary between divine and demonic realms; The Sword and the Not-Sword (劍與非劍) — true mastery transcends steel and bloodline; a blade reflects the wielder's heart; Lineage vs. Redemption — heirs of cursed bloodlines (Yin Jianping / Sword Evil; Feng Hanyue / Four Symbols Sect; Xiahou Yi's bitter past) forging their own fate; The Five Souls (五魂: Xun, Lie, Shen, Mo, Hun) — spiritual resonance binding martial skill, sorcery, and mortal destiny
- **Contrações (EN):** Allow natural contractions in casual speech (Shangguan Yuan, Xianyu Chao, Han Qianxiu, Yan Mingrong, innkeepers/townsfolk); avoid contractions for formal elders (Ying Fengren, Zhenyin, Zifeng, Sword Evil, imperial officials, ancient incantations, and elevated Xianxia narration).
- **Registro / Tratamento (PT-BR):** N/A (target language locked to EN only for Tiandi Jie Project).
- **Honoríficos CJK:** Translate CJK wuxia honorifics idiomatically into natural English martial-world equivalents rather than raw pinyin suffixes: 師父 -> Master, 少俠 -> Young Master / Young Hero, 姑娘 -> Miss / Lady, 大姐 -> Elder Sister / Sister Zifeng, 掌門 -> Sect Leader / Grandmaster, 前輩 -> Senior / Elder, 貧僧 -> this humble monk, 在下 -> I / your humble servant, 俺 -> I (rough northern cadence), 國師 -> Imperial Preceptor. Preserve full Chinese names in Surname + Given Name order (Yin Jianping, Feng Hanyue, Xiahou Yi) using standard Pinyin without tone marks.

## Guia de Prosa

1. Elevated yet crisp Wuxia/Xianxia English: balance classical martial-arts gravitas with vivid, readable 1999 SRPG dialogue. Never slip into modern slang, anachronisms, or stiff machine-literal calques.
2. Distinct speaker register:
   - Yin Jianping (殷劍平): courteous, earnest Jianghu youth; polite to elders and companions, resolute under pressure.
   - Feng Hanyue (封寒月): composed, incisive, initially guarded toward sect hypocrites, steadfast and warm once trust is earned.
   - Shangguan Yuan (上官遠): boisterous, blunt, hearty veteran constable; uses natural contractions and tactical bravado.
   - Xianyu Chao (鮮于超): gruff, laconic, world-weary immortal bound by the Blood-Chain (血鎖鍊); plain candor with dry humor.
   - Zifeng (紫楓): poised, luminous celestial elegance; speaks with calm authority on the Three Realms and heavenly law (no contractions).
   - Zhenyin (真胤): serene esoteric Buddhist warrior-monk; humble ('this humble monk' / 貧僧), compassionate yet unyielding (no contractions).
   - Han Qianxiu (韓千秀): spirited, decisive, warm-hearted twin-ring fighter; brisk natural cadence.
   - Yan Mingrong (燕明蓉): bright, playful, courageous Kunlun disciple; lively contractions.
   - Xiahou Yi (夏侯儀): trilogy-spanning dark sorcerer (protagonist of prequel ychjl, scarred veteran in smzz); bitter, sardonic, haunted by past loss, sharp intelligence with concealed empathy.
   - Han Wusha (韓無砂): silky, venomous, mocking serpent-witch antagonist.
   - Sword Evil (劍邪): icy, lofty, tragic fatalism; speaks above mortal morality (never uses contractions).
3. Martial arts & spell names: evocative, concise English honoring Yin-Yang, Five Elements, and Five Souls cosmology; keep full literary form in dialogue and disciplined <= 10 B form in .DAT tables.
4. Punctuation & pacing: normalize ellipses to exact 3 dots (`...`), keep dramatic cadence and crisp tactical imperatives in stage briefings.
5. Physical UI discipline: portrait dialogue <= 184 px (30 ASCII cols @ 6 px, 4 lines/page); full system boxes <= 297 px (49 ASCII cols); fixed .DAT names <= 10 B; .DAT descs <= 60 B (space-padded wrap at col 42); SDES titles <= 24 B (144 px); SDES win/lose <= 52 B (space-padded wrap at col 26); STA_SCR <= 23 B.

## Regras Técnicas

- Encoding: CP950/Big5 single-byte ASCII (0x20..0x7E) rendered by CFont (0x00416430) at 6x12 half-width (12x12 for Big5). ASCII-only in English (straight quotes, --, ...; no Unicode curly punctuation).
- Tags: preserve <COLOR:#RRGGBB,#RRGGBB> (12 B) and <VAR:n> (8 B) verbatim; never reorder multi-var placeholders (%X-%X-%X-%X-%X).
- Wrapping: pre-wrap .MSG dialogue at word boundaries using \n (0x00 0x01) to <= 184 px (portrait) or <= 297 px (no portrait) because CMessageBox wraps char-by-char.
- Fixed .DAT byte caps (enforced by tools/smzz/dat_codec.py): Item_dat/Mag_dat/Man_base names <= 10 B; Item_dat/Mag_dat descs <= 60 B (space-pad line 1 to col 42); STA_SCR titles <= 23 B; SDES titles <= 24 B; SDES win/lose <= 52 B (space-pad line 1 to col 26).
- Sm_win2.exe .data strings (47 user-facing entries) are injected in RAM at startup via ddraw.dll; never modify Sm_win2.exe on disk.
- Tfont.dat note: all 94 printable ASCII glyphs (0x21..0x7E) exist; 23 serif uppercase/wide glyphs extend past 6 px and require VWF hook or bitmap tightening in Fase 3B.

## Variações de Tom por Arco

- `act1_jianghu`: Grounded classical Wuxia adventure across Mount Song, Xiangyang, and Kaifeng — earnest chivalry, sect rivalry, and gathering companions.
- `act2_conspiracy`: Rising intrigue and betrayal as Four Symbols Sect schemes, Imperial Preceptor Qi Si's plot, and Sword Evil's identity unravel.
- `act3_underworld`: Somber, mythic Xianxia dread across Underworld Youdu, Sanhuang Nether Plain, and the Gate of the Three Realms — cosmic stakes and tragic destiny.
