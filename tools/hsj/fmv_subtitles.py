"""Bink FMV audit catalog and complete timed ZH -> EN literary subtitle exporter for hsj (`Multimedia/Mov/1.dat..12.dat`).

All 12 Bink videos in `work/hsj/game/Multimedia/Mov/` were audited directly from `BIKi` binary
headers, `ffprobe`, PaddleOCR v4 ONNX frame scans, and 1:1 visual contact-sheet transcription:
  - 1.dat  ( 180 frames @ 29.97 fps,   6.0s, 640x480, 44.1kHz stereo): Dynasty publisher splash (text: YES)
  - 2.dat  ( 941 frames @ 30.00 fps,  31.4s, 640x480, 44.1kHz stereo): Dark sword-pillar teaser + calligraphy (text: YES)
  - 3.dat  (1317 frames @ 30.00 fps,  43.9s, 640x480, 44.1kHz stereo): 3D CG ruin cylinder revealing divine sword (text: NO)
  - 4.dat  (1875 frames @ 30.00 fps,  62.5s, 640x480, 44.1kHz stereo): 3D CG palace hall & golden light eruption (text: NO)
  - 5.dat  (1798 frames @ 30.00 fps,  59.9s, 640x480, 44.1kHz stereo): 3D CG volcanic cavern sword & spectral demon (text: NO)
  - 6.dat  (5250 frames @ 30.00 fps, 175.0s, 640x480, 44.1kHz stereo): Wuxin Cave combat tutorial (burned-in ZH dialogue, 36 cues)
  - 7.dat  (4451 frames @ 30.00 fps, 148.4s, 640x480, 44.1kHz stereo): Huanshen Spectrum menu/system tutorial (burned-in ZH, 29 cues)
  - 8.dat  (1558 frames @ 30.00 fps,  51.9s, 640x480, 44.1kHz stereo): Inn Alchemy tutorial (burned-in ZH dialogue, 11 cues)
  - 9.dat  (4565 frames @ 30.00 fps, 152.2s, 640x480, 44.1kHz stereo): Mythological cave-mural prologue (vertical ZH narration, 8 cues)
  - 10.dat (  55 frames @ 15.00 fps,   3.7s, 640x480, 44.1kHz stereo): Game Over red brush calligraphy (`敗陣`) (text: YES)
  - 11.dat (4560 frames @ 30.00 fps, 152.0s, 640x480, 44.1kHz stereo): Ending epilogue + `終` end card (burned-in ZH subs, 26 cues)
  - 12.dat (3438 frames @ 30.00 fps, 114.6s, 640x400, 44.1kHz stereo): Staff Credits (11 credit cards, ZH + original EN headers)

Terminology aligned strictly with `traducao/hsj/docs/traducao/biblia.md` and `glossario_serie.md`:
  Yin Qianyang, Gao Huangjun, Long Ye, Huan Shen Jie, Nine-Rites Sovereign Sword, Wuxin Cave,
  Chiyou, Nuwa, Yellow Emperor, Five Souls, Qi Mend, Alchemy, Underworld, Huanshen Spectrum.
"""

from __future__ import annotations

import json
import os
import struct
from pathlib import Path
from typing import Dict, List, Optional

HSJ_FMV_AUDIT: List[Dict] = [
    {"file": "1.dat",  "width": 640, "height": 480, "frames":  180, "fps": 29.97, "duration_s":   6.0, "audio_hz": 44100, "channels": 2, "has_zh_text": True,  "mask_bottom_bar": False, "summary": "Dynasty International Information Co., Ltd. publisher splash logo"},
    {"file": "2.dat",  "width": 640, "height": 480, "frames":  941, "fps": 30.00, "duration_s":  31.4, "audio_hz": 44100, "channels": 2, "has_zh_text": True,  "mask_bottom_bar": False, "summary": "Dark sword-pillar teaser with Chiyou calligraphic vows on black"},
    {"file": "3.dat",  "width": 640, "height": 480, "frames": 1317, "fps": 30.00, "duration_s":  43.9, "audio_hz": 44100, "channels": 2, "has_zh_text": False, "mask_bottom_bar": False, "summary": "3D CG ruin cylinder unsealing the glowing rune-sword (music/SFX only)"},
    {"file": "4.dat",  "width": 640, "height": 480, "frames": 1875, "fps": 30.00, "duration_s":  62.5, "audio_hz": 44100, "channels": 2, "has_zh_text": False, "mask_bottom_bar": False, "summary": "3D CG imperial hall, jade board, stone warriors & golden light (music/SFX only)"},
    {"file": "5.dat",  "width": 640, "height": 480, "frames": 1798, "fps": 30.00, "duration_s":  59.9, "audio_hz": 44100, "channels": 2, "has_zh_text": False, "mask_bottom_bar": False, "summary": "3D CG volcanic cavern sword circle & horned spirit rising in flames (music/SFX only)"},
    {"file": "6.dat",  "width": 640, "height": 480, "frames": 5250, "fps": 30.00, "duration_s": 175.0, "audio_hz": 44100, "channels": 2, "has_zh_text": True,  "mask_bottom_bar": True,  "summary": "Wuxin Cave combat tutorial with Yin Qianyang and Gao Huangjun (burned-in ZH dialogue)"},
    {"file": "7.dat",  "width": 640, "height": 480, "frames": 4451, "fps": 30.00, "duration_s": 148.4, "audio_hz": 44100, "channels": 2, "has_zh_text": True,  "mask_bottom_bar": True,  "summary": "Huanshen Spectrum (SPACE) 8-chapter menu & system tutorial (burned-in ZH dialogue)"},
    {"file": "8.dat",  "width": 640, "height": 480, "frames": 1558, "fps": 30.00, "duration_s":  51.9, "audio_hz": 44100, "channels": 2, "has_zh_text": True,  "mask_bottom_bar": True,  "summary": "Inn Alchemy (Hunyuan Disk) crafting tutorial (burned-in ZH dialogue)"},
    {"file": "9.dat",  "width": 640, "height": 480, "frames": 4565, "fps": 30.00, "duration_s": 152.2, "audio_hz": 44100, "channels": 2, "has_zh_text": True,  "mask_bottom_bar": False, "summary": "Mythological cave-mural prologue: Nine Li, Nuwa, Yellow Emperor vs. Chiyou & twin divine swords"},
    {"file": "10.dat", "width": 640, "height": 480, "frames":   55, "fps": 15.00, "duration_s":   3.7, "audio_hz": 44100, "channels": 2, "has_zh_text": True,  "mask_bottom_bar": False, "summary": "Game Over red brush calligraphy (敗陣)"},
    {"file": "11.dat", "width": 640, "height": 480, "frames": 4560, "fps": 30.00, "duration_s": 152.0, "audio_hz": 44100, "channels": 2, "has_zh_text": True,  "mask_bottom_bar": True,  "summary": "Ending epilogue at the Abyss of Crimson Refinement (burned-in ZH subtitles + End card)"},
    {"file": "12.dat", "width": 640, "height": 400, "frames": 3438, "fps": 30.00, "duration_s": 114.6, "audio_hz": 44100, "channels": 2, "has_zh_text": True,  "mask_bottom_bar": False, "summary": "Ending Staff Credits (11 cards from Title Card through Special Thanks)"},
]

HSJ_FMV_SUBTITLES_CATALOG: Dict[str, List[Dict]] = {
    "1.dat": [
        {
            "start_frame": 60,
            "end_frame": 180,
            "zh": "漢堂國際資訊股份有限公司",
            "en": "Dynasty International Information Co., Ltd.",
            "mask_bottom_bar": False,
        },
    ],
    "2.dat": [
        {
            "start_frame": 315,
            "end_frame": 385,
            "zh": "天命者　終令吾脫縛",
            "en": "Child of Destiny...\nAt last, you shall break my chains.",
            "mask_bottom_bar": False,
        },
        {
            "start_frame": 525,
            "end_frame": 595,
            "zh": "長遠等待　終將結束",
            "en": "The long vigil...\nshall at last come to an end.",
            "mask_bottom_bar": False,
        },
    ],
    "6.dat": [
        {
            "start_frame": 45,
            "end_frame": 135,
            "zh": "來了，師妹...妳要多加小心，雖說是練功之符偶，一個不慎，還是要受傷的...",
            "en": "Here they come, Huangjun... Be careful. They're only training puppets, but one slip and they can still hurt you.",
            "mask_bottom_bar": True,
        },
        {
            "start_frame": 140,
            "end_frame": 255,
            "zh": "師兄，我曉得，只是小妹氣力不如門中師兄弟...所以較少到這悟心洞來習武，還請師兄多多教導。",
            "en": "I know, Qianyang. I'm just not as strong as the others in the sect... so I don't come to train in Wuxin Cave very often. Show me what I'm missing.",
            "mask_bottom_bar": True,
        },
        {
            "start_frame": 260,
            "end_frame": 345,
            "zh": "嗯～也好，仔細看我的動作，妳也趁這個機會，熟習生疏的武藝。",
            "en": "Good. Watch my movements closely, and use this chance to shake the rust off your technique.",
            "mask_bottom_bar": True,
        },
        {
            "start_frame": 370,
            "end_frame": 415,
            "zh": "遵命！",
            "en": "I will!",
            "mask_bottom_bar": True,
        },
        {
            "start_frame": 465,
            "end_frame": 555,
            "zh": "遇敵對戰，最重要的就是攻擊(A)，簡單的說呢，就是活用手上的兵器來攻擊敵人...",
            "en": "In battle, the most important command is Attack (A)--put simply, striking your foe with the weapon in your hand.",
            "mask_bottom_bar": True,
        },
        {
            "start_frame": 585,
            "end_frame": 645,
            "zh": "呃！臨敵對戰難免會有損傷，所以要在戰鬥中，要適時的使用身上所帶的物品(E)...",
            "en": "Wounds are unavoidable in combat, so remember to use the Items (E) you carry whenever the moment calls for it.",
            "mask_bottom_bar": True,
        },
        {
            "start_frame": 650,
            "end_frame": 795,
            "zh": "還有，過往所習得的咒術(S)，也是戰鬥時的一大助力，用來回復體力或重創敵人，必要時加以使用，在危急時足以逆轉整個戰局。",
            "en": "The Spells and Arts (S) you've learned are a huge help too--use them to mend wounds or strike hard, and they can turn the tide in a pinch.",
            "mask_bottom_bar": True,
        },
        {
            "start_frame": 800,
            "end_frame": 915,
            "zh": "防禦(D)...這並不是件可恥的事情，特別是當敵人的實力太強時，最好是先求自保，再從中找尋敵人的空隙，或是等待友伴的支援...",
            "en": "Defend (D)... There's no shame in guarding. Against a stronger foe, protect yourself first, watch for an opening, or wait for a companion to back you up.",
            "mask_bottom_bar": True,
        },
        {
            "start_frame": 920,
            "end_frame": 1035,
            "zh": "最後是逃脫(F)，俗話說得好：...三十六計，走為上策...在危亡之際，逃走可能是最好的選擇，而且...上天有好生之德，所以有時候，也不妨手下留情。",
            "en": "Lastly, Flee (F). As the old saying goes, of all thirty-six stratagems, slipping away is best--sometimes to survive mortal peril, and sometimes simply to spare a life.",
            "mask_bottom_bar": True,
        },
        {
            "start_frame": 1095,
            "end_frame": 1185,
            "zh": "在戰鬥的同時，不要忘了眼觀四面，耳聽八方，要隨時留意自己與友伴的身體狀況，妳看這裡...",
            "en": "While fighting, keep your eyes and ears sharp and always watch your own and your companions' condition. Look right here...",
            "mask_bottom_bar": True,
        },
        {
            "start_frame": 1190,
            "end_frame": 1305,
            "zh": "每個人的名字旁邊都有三個長條，紅色代表命，青色代表氣，綠色代表聚氣狀態，當聚氣集滿時，就能發動一次的攻擊...",
            "en": "Beside each name are three bars: red for Life, blue for Qi, and green for Readiness. Once Readiness fills up, you can act.",
            "mask_bottom_bar": True,
        },
        {
            "start_frame": 1335,
            "end_frame": 1455,
            "zh": "這裡，則是顯示每個人的詳細狀況，有中毒，麻痺，封咒，疲弱，遲緩，愚鈍...等十餘種。",
            "en": "Here you can view detailed status ailments--Poison, Paralysis, Sealed Spells, Weakness, Slow, Daze, and over a dozen more.",
            "mask_bottom_bar": True,
        },
        {
            "start_frame": 1460,
            "end_frame": 1545,
            "zh": "這裡是目前聚氣已滿，即將採取行動的人，你可以看到他的名字、位階、命和氣...",
            "en": "This shows the fighter whose Readiness is full and about to act, displaying their name, level, Life, and Qi.",
            "mask_bottom_bar": True,
        },
        {
            "start_frame": 1550,
            "end_frame": 1695,
            "zh": "這裡是命與氣的詳細狀況，和每個人名字旁邊的一樣，紅色是命，青色是氣，這兒還多了詳細的數字，讓我們可以更充份的掌握每一個人的狀況。",
            "en": "Here are the exact Life and Qi figures--red for Life, blue for Qi--with full numbers so we can gauge everyone's state at a glance.",
            "mask_bottom_bar": True,
        },
        {
            "start_frame": 1700,
            "end_frame": 1765,
            "zh": "想要施放咒術或施展絕技時就按這裡(S)。",
            "en": "To cast a spell or unleash a martial art, press here (S).",
            "mask_bottom_bar": True,
        },
        {
            "start_frame": 1785,
            "end_frame": 1905,
            "zh": "然後在這裡就會出現已經學會了的咒術和絕技，這些咒術和絕技會分門別類的放在左邊。",
            "en": "All the spells and arts you've mastered appear here, neatly grouped by category along the left.",
            "mask_bottom_bar": True,
        },
        {
            "start_frame": 1910,
            "end_frame": 1965,
            "zh": "依序是火系咒術，",
            "en": "In order: Fire sorcery,",
            "mask_bottom_bar": True,
        },
        {
            "start_frame": 1970,
            "end_frame": 2015,
            "zh": "冰系咒術，",
            "en": "Ice sorcery,",
            "mask_bottom_bar": True,
        },
        {
            "start_frame": 2020,
            "end_frame": 2060,
            "zh": "雷系咒術，",
            "en": "Lightning sorcery,",
            "mask_bottom_bar": True,
        },
        {
            "start_frame": 2065,
            "end_frame": 2095,
            "zh": "光系咒術，",
            "en": "Light sorcery,",
            "mask_bottom_bar": True,
        },
        {
            "start_frame": 2100,
            "end_frame": 2145,
            "zh": "闇系咒術，",
            "en": "and Shadow sorcery.",
            "mask_bottom_bar": True,
        },
        {
            "start_frame": 2505,
            "end_frame": 2595,
            "zh": "就是這樣，看清楚了沒？好～師妹，妳試試！",
            "en": "Just like that. Did you catch it? All right, Huangjun -- your turn!",
            "mask_bottom_bar": True,
        },
        {
            "start_frame": 2600,
            "end_frame": 2655,
            "zh": "是的，二師哥！",
            "en": "Right, Qianyang!",
            "mask_bottom_bar": True,
        },
        {
            "start_frame": 2660,
            "end_frame": 2725,
            "zh": "嗯～這是輔助系的咒術...",
            "en": "Hmm... these are Support spells...",
            "mask_bottom_bar": True,
        },
        {
            "start_frame": 2740,
            "end_frame": 2790,
            "zh": "那就是這是醫療系的咒術了...",
            "en": "Then these must be Healing spells!",
            "mask_bottom_bar": True,
        },
        {
            "start_frame": 3135,
            "end_frame": 3255,
            "zh": "沒錯，就是這樣，對了！還有一點要特別注意，施放咒術或施展絕技時需要先聚氣，聚氣會在方名字下方以黃色表示，就像現在這樣...聚氣已滿，嗯...是時候了！",
            "en": "Exactly! One more key point: casting spells or arts requires channeling Qi, shown in yellow beneath the name... Full charge--now's the moment!",
            "mask_bottom_bar": True,
        },
        {
            "start_frame": 3615,
            "end_frame": 3825,
            "zh": "很好，再來就是這個象徵時間流動的時輪，隨著時輪的轉動，敵我雙方所有人的行動力，就會隨著時間慢慢的積聚，當某人行動力聚滿時，就能進行一次的動作，相對的，當時輪靜止的時候，就表示時間正處於靜止狀態...",
            "en": "Well done. Next is the Time Wheel, which marks the flow of battle. As it turns, friend and foe alike build Readiness until it's time to act; when it stops, time itself stands still.",
            "mask_bottom_bar": True,
        },
        {
            "start_frame": 3885,
            "end_frame": 3945,
            "zh": "再來，是物品的使用...",
            "en": "Next, let's go over using Items...",
            "mask_bottom_bar": True,
        },
        {
            "start_frame": 3975,
            "end_frame": 4065,
            "zh": "用器、一般的回復藥品和道具，在經過整理之後，就會收納到這裡...",
            "en": "Supplies--ordinary healing medicines and tools are sorted right here once organized.",
            "mask_bottom_bar": True,
        },
        {
            "start_frame": 4070,
            "end_frame": 4215,
            "zh": "兵刃、所有的武器，經過整理後就會收納到這裡，其中有些帶有靈能神效的，只要在戰鬥中使用，能會發揮出和咒術一樣的效果。",
            "en": "Weapons--all arms are stored here once sorted. Certain spirit-imbued blades can even be invoked in battle like spells.",
            "mask_bottom_bar": True,
        },
        {
            "start_frame": 4245,
            "end_frame": 4335,
            "zh": "雜類、特殊道具在經過整理後就收在這裡，這些特殊的道具，在某些特定的情況下，可能需要在戰鬥中使用。",
            "en": "Curios--special items go here once sorted. In certain situations, you'll need to use them right in the middle of battle.",
            "mask_bottom_bar": True,
        },
        {
            "start_frame": 4725,
            "end_frame": 4815,
            "zh": "最後，再決定物品使用的對象就可以了！",
            "en": "Finally, simply choose the target for the item and you're all set!",
            "mask_bottom_bar": True,
        },
        {
            "start_frame": 4905,
            "end_frame": 4995,
            "zh": "嗯～符偶的防禦有空隙，好！趁這機會攻擊(A)...先選攻擊...然後...",
            "en": "There--an opening in the puppet's guard! Seize the chance and Attack (A)... select Attack, then...",
            "mask_bottom_bar": True,
        },
        {
            "start_frame": 5025,
            "end_frame": 5085,
            "zh": "就決定是你了！",
            "en": "You're my target!",
            "mask_bottom_bar": True,
        },
        {
            "start_frame": 5145,
            "end_frame": 5180,
            "zh": "二師哥，這樣子行嗎？",
            "en": "Qianyang, was that all right?",
            "mask_bottom_bar": True,
        },
        {
            "start_frame": 5185,
            "end_frame": 5245,
            "zh": "嗯～就是這樣，妳做的很好！只要多加熟練就沒問題了...",
            "en": "That's the way--you did wonderfully! A little more practice and it'll be second nature.",
            "mask_bottom_bar": True,
        },
    ],
    "7.dat": [
        {
            "start_frame": 45,
            "end_frame": 195,
            "zh": "嗯～要使用物品，得先打開「寰神譜」(SPACE)，只要是戰鬥和談話以外的場合，都可以自這個地方召出寰神譜。",
            "en": "To use items, first open the Huanshen Spectrum (SPACE). Anytime outside combat or dialogue, you can summon it here.",
            "mask_bottom_bar": True,
        },
        {
            "start_frame": 225,
            "end_frame": 345,
            "zh": "『寰神譜』共八篇，第一篇『狀態』，裡面鉅細靡遺的記載了我方所有人的資質...",
            "en": "The Huanshen Spectrum holds eight chapters. Chapter One, Status, records every companion's attributes in full detail.",
            "mask_bottom_bar": True,
        },
        {
            "start_frame": 350,
            "end_frame": 465,
            "zh": "寰神譜右側的肖像，則是用來觀覽各人資質使用，想看誰的資質，只要直接指向那個人的肖像即可。",
            "en": "The portraits on the right switch between party members--just point to anyone's portrait to inspect their stats.",
            "mask_bottom_bar": True,
        },
        {
            "start_frame": 495,
            "end_frame": 615,
            "zh": "寰神譜第二篇『法寶』，收錄我方身上所有的物品，第一章『暫置』，放的是剛到手還沒整理的東西。",
            "en": "Chapter Two, Inventory, holds all items we carry. Its first tab, Unsorted, holds newly acquired goods waiting to be organized.",
            "mask_bottom_bar": True,
        },
        {
            "start_frame": 620,
            "end_frame": 765,
            "zh": "第二章『雜項』，通常用來放一些具有特殊意味的東西，這類物品通常是在特定時機下使用...",
            "en": "Tab Two, Curios, stores items of special significance, usually meant to be used at particular moments.",
            "mask_bottom_bar": True,
        },
        {
            "start_frame": 770,
            "end_frame": 885,
            "zh": "然後會回到地圖上，再將手移動到，要使用這個物品的地方...",
            "en": "Then you'll return to the field map--move the hand cursor over the spot where you want to use the item...",
            "mask_bottom_bar": True,
        },
        {
            "start_frame": 890,
            "end_frame": 975,
            "zh": "手的動作改變了，這表示可以將東西用在這個地方，點一下...",
            "en": "The hand cursor changed--that means the item can be used right here. Give it a click...",
            "mask_bottom_bar": True,
        },
        {
            "start_frame": 980,
            "end_frame": 1065,
            "zh": "喔，成功的將符紙貼上去了...以上，就是比較特殊的物品的使用方法。",
            "en": "Aha, the talisman is sealed right in place! That's how you use special field items.",
            "mask_bottom_bar": True,
        },
        {
            "start_frame": 1070,
            "end_frame": 1185,
            "zh": "接下來，繼續介紹寰神譜上的章節，現在講到的是，法寶篇第三章『飾物』，收存的是身上所有的裝飾品",
            "en": "Moving on through the Spectrum: Tab Three of Inventory is Accessories, where all ornaments and charms are kept.",
            "mask_bottom_bar": True,
        },
        {
            "start_frame": 1190,
            "end_frame": 1515,
            "zh": "第四章『護甲』，以防止傷害為目的特別縫製的袍服，通通收在這裡。",
            "en": "Tab Four, Armor, holds every robe and garment tailored to ward off harm.",
            "mask_bottom_bar": True,
        },
        {
            "start_frame": 1520,
            "end_frame": 1635,
            "zh": "『暫置』內所存放未分類的物品，只要按這裡，就會自動整理歸納到法寶篇的其它章裡。",
            "en": "Click here and all unclassified items in Unsorted will be filed automatically into their proper Inventory tabs.",
            "mask_bottom_bar": True,
        },
        {
            "start_frame": 1640,
            "end_frame": 1695,
            "zh": "就像這樣，剛才放在這裡的東西，視其所屬，已經分配到雜物、飾物、兵刃、護甲、用器等章節裡了。",
            "en": "Just like that--everything here has been sorted into Curios, Accessories, Weapons, Armor, and Supplies.",
            "mask_bottom_bar": True,
        },
        {
            "start_frame": 1700,
            "end_frame": 2085,
            "zh": "寰神譜第三篇『絕學』，分為上下兩部，上半部『咒術』，分別記載著每個人所通曉的咒術。",
            "en": "Chapter Three, Arts, has two sections: the upper section, Spells, lists the sorcery mastered by each companion.",
            "mask_bottom_bar": True,
        },
        {
            "start_frame": 2090,
            "end_frame": 2145,
            "zh": "這裡記載了闇系咒術。",
            "en": "Shadow sorcery is recorded here.",
            "mask_bottom_bar": True,
        },
        {
            "start_frame": 2150,
            "end_frame": 2295,
            "zh": "這是記載的是輔助系咒術，對了～如果想要觀覽其它人這部份的記載，一樣也是點一下那個人的肖像即可。",
            "en": "Here are Support spells. And to check another companion's list, just click their portrait as before.",
            "mask_bottom_bar": True,
        },
        {
            "start_frame": 2300,
            "end_frame": 2535,
            "zh": "這裡是醫療系咒術，喔～有了，小師妹...妳最拿手的氣癒之術就放在這兒。",
            "en": "Here are Healing spells--aha, Huangjun, your signature Qi Mend is right here.",
            "mask_bottom_bar": True,
        },
        {
            "start_frame": 2540,
            "end_frame": 2595,
            "zh": "就會像這樣...",
            "en": "Just like this...",
            "mask_bottom_bar": True,
        },
        {
            "start_frame": 2600,
            "end_frame": 2745,
            "zh": "移到施放對象的肖像上點一下，像這樣...",
            "en": "Move to the recipient's portrait and click, like so...",
            "mask_bottom_bar": True,
        },
        {
            "start_frame": 2750,
            "end_frame": 2835,
            "zh": "接著是絕技，點這裡就可以看到了。",
            "en": "Next are Martial Arts--click here to view them.",
            "mask_bottom_bar": True,
        },
        {
            "start_frame": 2840,
            "end_frame": 2985,
            "zh": "寰神譜第四篇『及身』，分為三卷，第一卷『兵刃』，用來替換每人所持用的兵器。",
            "en": "Chapter Four, Equip, has three scrolls. Scroll One, Weapons, lets you swap each fighter's arms.",
            "mask_bottom_bar": True,
        },
        {
            "start_frame": 2990,
            "end_frame": 3225,
            "zh": "及身篇第二卷『護甲』，用來更換每人身上所穿戴的，用來防範創傷的衣物與冑甲。",
            "en": "Scroll Two of Equip is Armor, used to change the protective robes and mail each fighter wears.",
            "mask_bottom_bar": True,
        },
        {
            "start_frame": 3230,
            "end_frame": 3435,
            "zh": "寰神譜第五篇『五內』，當歷練增長，位階提昇時，便可凝煉魂魄，轉化為五內之力，相對影響咒術抗性。",
            "en": "Chapter Five, Five Souls: as your experience and level rise, you refine soul power into the Five Souls, shaping your arts and spell resistances.",
            "mask_bottom_bar": True,
        },
        {
            "start_frame": 3440,
            "end_frame": 3795,
            "zh": "每當位階提昇時，魂魄之力即可得到少許提昇...",
            "en": "With each level gained, your spiritual essence grows a little stronger...",
            "mask_bottom_bar": True,
        },
        {
            "start_frame": 3800,
            "end_frame": 3885,
            "zh": "寰神譜第六篇『陣形』，主要是用來佈置陣型，",
            "en": "Chapter Six, Formation, lets you arrange your battle array.",
            "mask_bottom_bar": True,
        },
        {
            "start_frame": 3890,
            "end_frame": 3975,
            "zh": "先決定要移動的人，然後開始調整位置。",
            "en": "First pick the companion to move, then adjust their position.",
            "mask_bottom_bar": True,
        },
        {
            "start_frame": 3980,
            "end_frame": 4065,
            "zh": "這樣就陣型的布置就完成了，像這樣，後列的人就可以得到前列的保護，這就是陣型的基本型式。",
            "en": "And our formation is set! The front row shields everyone in the back--that's the foundation of formation tactics.",
            "mask_bottom_bar": True,
        },
        {
            "start_frame": 4070,
            "end_frame": 4215,
            "zh": "寰神譜第七篇『紀錄』，搜羅了所有已經發現的線索，不論何時何地，都是一個不可或缺的好幫手。",
            "en": "Chapter Seven, Journal, gathers every clue you've uncovered--an indispensable companion wherever the road leads.",
            "mask_bottom_bar": True,
        },
        {
            "start_frame": 4220,
            "end_frame": 4305,
            "zh": "最後，寰神譜最終篇『天書』，首部『今日紀錄』，功用是在特定地點上，可以將所有人目前的經歷加以保存",
            "en": "Lastly, the final chapter, Heavenly Tome: its first section, Save, preserves the party's journey at designated save points.",
            "mask_bottom_bar": True,
        },
        {
            "start_frame": 4310,
            "end_frame": 4425,
            "zh": "天書篇第二部『前歷再續』，從已經保存的經歷開始，再度進入神州浩土。",
            "en": "Section Two, Load, resumes a saved journey and returns you to the vast realm of Shenzhou.",
            "mask_bottom_bar": True,
        },
    ],
    "8.dat": [
        {
            "start_frame": 15,
            "end_frame": 195,
            "zh": "殷大哥...我現在就示範一次煉化的過程給你看。首先...得找個比較安靜，而且不大會受到打擾的地方，像客棧的廂房，只要跟掌櫃的吩咐一下，就不會有人來吵，也算是適合煉化的地方...",
            "en": "Qianyang... let me show you how Alchemy works. First, find a quiet place where no one will bother you--an inn chamber works nicely once you let the innkeeper know.",
            "mask_bottom_bar": True,
        },
        {
            "start_frame": 200,
            "end_frame": 285,
            "zh": "然後將要煉化的物品準備好，就可以開始進行煉化了...",
            "en": "Once you've got the items you want to transmute ready, you can start.",
            "mask_bottom_bar": True,
        },
        {
            "start_frame": 405,
            "end_frame": 495,
            "zh": "先看看身上有些什麼東西，嗯～八卦盤，這個不能煉化...",
            "en": "First let's see what we've got on hand. Hmm--the Eight-Trigram Disk can't be transmuted...",
            "mask_bottom_bar": True,
        },
        {
            "start_frame": 510,
            "end_frame": 615,
            "zh": "飾品類的有護命神符和辟邪玉佩...",
            "en": "Among Accessories, we have a Life-Ward Talisman and an Evil-Warding Jade Pendant...",
            "mask_bottom_bar": True,
        },
        {
            "start_frame": 630,
            "end_frame": 735,
            "zh": "還有沈碧劍，黃纏明錦，青釭劍...",
            "en": "Plus a Deep-Jade Sword, Yellow-Corded Brocade, and a Qinggang Sword...",
            "mask_bottom_bar": True,
        },
        {
            "start_frame": 750,
            "end_frame": 855,
            "zh": "藥品也還有不少，應該不缺材料了，好～開始了！！！",
            "en": "Plenty of medicines left too--no shortage of materials! All right, here we go!",
            "mask_bottom_bar": True,
        },
        {
            "start_frame": 870,
            "end_frame": 975,
            "zh": "煉化要二個材料，現在先選第一個...嗯～返氣丸好了！",
            "en": "Alchemy takes two ingredients. Pick the first one... let's go with a Qi-Returning Pill!",
            "mask_bottom_bar": True,
        },
        {
            "start_frame": 990,
            "end_frame": 1095,
            "zh": "找到了，返氣丸加上這個黃纏明錦，可以煉化為厚織長衣。",
            "en": "Found a match! Combining a Qi-Returning Pill with Yellow-Corded Brocade yields a Heavy-Woven Robe.",
            "mask_bottom_bar": True,
        },
        {
            "start_frame": 1110,
            "end_frame": 1215,
            "zh": "先看看厚織長衣的說明...好像還不錯，就決定是這個了！",
            "en": "Let's check the Heavy-Woven Robe's details... Looks quite good--that's the one!",
            "mask_bottom_bar": True,
        },
        {
            "start_frame": 1230,
            "end_frame": 1350,
            "zh": "再三確定以後，把東西放進渾元盤，然後催動元味真炁...",
            "en": "Once you're sure, drop both into the Hunyuan Disk and channel your primordial true qi...",
            "mask_bottom_bar": True,
        },
        {
            "start_frame": 1500,
            "end_frame": 1555,
            "zh": "這樣就大功告成了！",
            "en": "And there--all done!",
            "mask_bottom_bar": True,
        },
    ],
    "9.dat": [
        {
            "start_frame": 115,
            "end_frame": 525,
            "zh": "遠古之時，大地被陰霾所覆蔽，不見天日，但有一脈居民生存其中，即為「九黎」。",
            "en": "In primordial ages, the earth lay shrouded beneath sunless gloom. Yet one bloodline endured within that dark: the Nine Li.",
            "mask_bottom_bar": False,
        },
        {
            "start_frame": 625,
            "end_frame": 1035,
            "zh": "原本在天界的女媧，也來到了這片大地，並創造了她的子民，但女媧之民卻沒辦法適應無日照的陰霾之地。",
            "en": "Nuwa descended from the Heavens and shaped her own people upon this earth, yet they could not endure a world devoid of sunlight.",
            "mask_bottom_bar": False,
        },
        {
            "start_frame": 1165,
            "end_frame": 1635,
            "zh": "於是女媧授以他們神法移天換岳，從地下喚起天下五柱，定出天地之限，地底也因此出現了大片的空間。自此陰霾終於散去，日照降臨大地，女媧之民終於笑顏逐開。",
            "en": "So Nuwa bestowed divine arts to shift heaven and mountain, raising the Five Pillars from below to part sky from earth and hollow vast caverns beneath. Sunlight broke through at last, and Nuwa's children rejoiced.",
            "mask_bottom_bar": False,
        },
        {
            "start_frame": 1735,
            "end_frame": 2175,
            "zh": "但是無法接受日照的九黎之民卻飽受煎熬，為了再次遮蔽天幕與爭取大地的生存權，率領群魔與九黎子民的九黎部落之主蚩尤；以及率領女媧子民的女媧之民首領姬軒轅，在涿鹿展開了殊死戰。",
            "en": "Tormented by the sun, the Nine Li fought to veil the sky once more. At Zhuolu, Chiyou--lord of the Nine Li and legions of demons--clashed to the death with Ji Xuanyuan, leader of Nuwa's people.",
            "mask_bottom_bar": False,
        },
        {
            "start_frame": 2275,
            "end_frame": 2745,
            "zh": "蚩尤手上有柄神劍，是使用緋魂鐵，及九地八荒眾生魂化鑄，此劍不斷的漫出煙霧，將姬軒轅的大軍困住。",
            "en": "Chiyou wielded a divine sword forged from Scarlet Soul Iron and the spirits of the Nine Depths and Eight Wastes, pouring forth endless miasma that trapped Ji Xuanyuan's host.",
            "mask_bottom_bar": False,
        },
        {
            "start_frame": 2875,
            "end_frame": 3345,
            "zh": "此時姬軒轅製作出了指南車，衝出了濃霧，手持天界授法，由火神祝融所鑄的神劍，以驚人的力量，斬殺了蚩尤。",
            "en": "Then Ji Xuanyuan crafted the South-Pointing Chariot, broke free of the fog, and--wielding the celestial blade forged by the Fire God Zhurong--slew Chiyou with overwhelming might.",
            "mask_bottom_bar": False,
        },
        {
            "start_frame": 3445,
            "end_frame": 3825,
            "zh": "大敗的九黎一族，狼狽的逃入了地界。姬軒轅也被尊稱為黃帝，但令人不解的是，他不但派人鑄造了九隻奇異的大鼎。",
            "en": "Broken in defeat, the Nine Li fled into the Underworld. Ji Xuanyuan was hailed as the Yellow Emperor--yet mysteriously, he ordered nine strange great cauldrons cast...",
            "mask_bottom_bar": False,
        },
        {
            "start_frame": 3985,
            "end_frame": 4425,
            "zh": "還將這經歷曠世戰爭的兩把神劍，悄悄地封印到不為人知之處，埋進了歷史塵沙之中，逐漸地被人遺忘，直到三千六百年後……",
            "en": "...and secretly sealed both blades of that earth-shattering war in forgotten places, buried beneath the dust of history--until three thousand six hundred years later...",
            "mask_bottom_bar": False,
        },
    ],
    "10.dat": [
        {
            "start_frame": 10,
            "end_frame": 48,
            "zh": "敗陣",
            "en": "DEFEATED",
            "mask_bottom_bar": False,
        },
    ],
    "11.dat": [
        {
            "start_frame": 260,
            "end_frame": 370,
            "zh": "寰神封結　荒魂湮滅",
            "en": "Huan Shen Jie sealed fast; the primordial spirit undone.",
            "mask_bottom_bar": True,
        },
        {
            "start_frame": 380,
            "end_frame": 485,
            "zh": "縛住蚩尤地魂的九儀天尊劍",
            "en": "The Nine-Rites Sovereign Sword, binding Chiyou's earthly soul,",
            "mask_bottom_bar": True,
        },
        {
            "start_frame": 500,
            "end_frame": 560,
            "zh": "緩緩地沉入熔岩．．．",
            "en": "sank slowly into the molten abyss...",
            "mask_bottom_bar": True,
        },
        {
            "start_frame": 590,
            "end_frame": 665,
            "zh": "但那令人膽寒笑聲卻仍在耳邊",
            "en": "Yet that bone-chilling laughter still echoed in her ears.",
            "mask_bottom_bar": True,
        },
        {
            "start_frame": 680,
            "end_frame": 735,
            "zh": "「愚蠢的一群啊　以為真的結束了麼？」",
            "en": "\"Foolish mortals... Do you truly believe it is over?\"",
            "mask_bottom_bar": True,
        },
        {
            "start_frame": 745,
            "end_frame": 850,
            "zh": "「即使汝等作此頑抗掙扎　仍難違宿命啊」",
            "en": "\"Struggle as stubbornly as you will, you cannot defy destiny.\"",
            "mask_bottom_bar": True,
        },
        {
            "start_frame": 865,
            "end_frame": 975,
            "zh": "「天命者　吾將繼續等著那一天的到來……」",
            "en": "\"Child of Destiny... I shall keep waiting for that day to come...\"",
            "mask_bottom_bar": True,
        },
        {
            "start_frame": 1015,
            "end_frame": 1120,
            "zh": "隨著熾烈的火光　封陣的玄燁",
            "en": "Amid the searing blaze and the arcane radiance of the sealing array,",
            "mask_bottom_bar": True,
        },
        {
            "start_frame": 1135,
            "end_frame": 1240,
            "zh": "朧夜的眼中竟漫成了一片迷濛幻象",
            "en": "Long Ye's gaze dissolved into a misty vision.",
            "mask_bottom_bar": True,
        },
        {
            "start_frame": 1285,
            "end_frame": 1365,
            "zh": "紛雜的人影",
            "en": "Tangled silhouettes,",
            "mask_bottom_bar": True,
        },
        {
            "start_frame": 1375,
            "end_frame": 1475,
            "zh": "帶血的刀光",
            "en": "bloodstained flashes of steel,",
            "mask_bottom_bar": True,
        },
        {
            "start_frame": 1495,
            "end_frame": 1575,
            "zh": "悲愴的號泣",
            "en": "anguished wails of grief,",
            "mask_bottom_bar": True,
        },
        {
            "start_frame": 1585,
            "end_frame": 1685,
            "zh": "冰冷的　死亡……",
            "en": "and cold... death...",
            "mask_bottom_bar": True,
        },
        {
            "start_frame": 1705,
            "end_frame": 1785,
            "zh": "「這是我們受詛咒的未來麼……」",
            "en": "\"Is this... our cursed future...?\"",
            "mask_bottom_bar": True,
        },
        {
            "start_frame": 1795,
            "end_frame": 1925,
            "zh": "她發現自己在這煉獄中",
            "en": "Standing within that furnace of purgatory,",
            "mask_bottom_bar": True,
        },
        {
            "start_frame": 1945,
            "end_frame": 2055,
            "zh": "竟是透體冰涼的兀自顫抖著",
            "en": "she found herself chilled to the bone, trembling without cease.",
            "mask_bottom_bar": True,
        },
        {
            "start_frame": 2095,
            "end_frame": 2205,
            "zh": "倏忽白光驟明　出現一個人影",
            "en": "Suddenly, white light flared bright, and a lone figure emerged.",
            "mask_bottom_bar": True,
        },
        {
            "start_frame": 2215,
            "end_frame": 2350,
            "zh": "那是個持劍肩匣的俊俏少年",
            "en": "A handsome youth bearing a sword and a shoulder-slung sword case--",
            "mask_bottom_bar": True,
        },
        {
            "start_frame": 2365,
            "end_frame": 2465,
            "zh": "瞳眸如星　正氣凜然",
            "en": "his eyes bright as stars, upright and unyielding.",
            "mask_bottom_bar": True,
        },
        {
            "start_frame": 2485,
            "end_frame": 2565,
            "zh": "看似陌生　細看卻熟悉的樣……",
            "en": "A stranger at first glance, yet deeply familiar upon a closer look...",
            "mask_bottom_bar": True,
        },
        {
            "start_frame": 2635,
            "end_frame": 2765,
            "zh": "「怎麼了　看什麼這麼出神？」",
            "en": "\"What is it? What has you so lost in thought?\"",
            "mask_bottom_bar": True,
        },
        {
            "start_frame": 2785,
            "end_frame": 2950,
            "zh": "一旁的殷千煬　是衷心的呵護關懷",
            "en": "Beside her stood Yin Qianyang, watching over her with heartfelt tenderness.",
            "mask_bottom_bar": True,
        },
        {
            "start_frame": 2965,
            "end_frame": 3130,
            "zh": "忽然　她漾起淡然卻堅定的微笑",
            "en": "Then a calm yet resolute smile graced her lips.",
            "mask_bottom_bar": True,
        },
        {
            "start_frame": 3145,
            "end_frame": 3315,
            "zh": "朝他伸出手　將自己放心交給他",
            "en": "Reaching out her hand, she entrusted herself wholly to him,",
            "mask_bottom_bar": True,
        },
        {
            "start_frame": 3355,
            "end_frame": 3790,
            "zh": "一如　交給了已知或未知的命運……",
            "en": "even as she surrendered to a fate both known and unknown...",
            "mask_bottom_bar": True,
        },
        {
            "start_frame": 3920,
            "end_frame": 4520,
            "zh": "終",
            "en": "THE END",
            "mask_bottom_bar": False,
        },
    ],
    "12.dat": [
        {
            "start_frame": 50,
            "end_frame": 315,
            "zh": "寰神結　天地劫外章　STAFF",
            "en": "TIANDI JIE GAIDEN: HUAN SHEN JIE\nSTAFF CREDITS",
            "mask_bottom_bar": False,
        },
        {
            "start_frame": 390,
            "end_frame": 690,
            "zh": "遊戲監製：總監製 趙浩然 / 專案監督 侯松得 / 專案監督協力 羅元聰",
            "en": "PRODUCE\nProducer: Zhao Haoran | Project Supervisor: Hou Songde | Associate: Luo Yuancong",
            "mask_bottom_bar": False,
        },
        {
            "start_frame": 740,
            "end_frame": 995,
            "zh": "企劃設定：原案腳本 葉明璋 / 劇情撰寫 陳穗伶 / 統籌編輯 王正興 / 資料規劃 夏碩甫 / 企劃協力 張宏文",
            "en": "SCENARIO\nStory: Ye Mingzhang | Main Screenplay: Chen Suiling | Editor: Wang Zhengxing | Data: Xia Shuofu | Assist: Zhang Hongwen",
            "mask_bottom_bar": False,
        },
        {
            "start_frame": 1040,
            "end_frame": 1295,
            "zh": "原畫設定：原畫監督・人物原畫 侯松得 / 場景原畫 陳志中、翔龍 / 原畫執行美術 侯松得、陳志中、郭祈亮、翔龍、莫季融、林祺",
            "en": "CREATIVE\nDirector & Characters: Hou Songde | Scenes: Chen Zhizhong, Xianglong | Art Executive: Hou Songde, Chen Zhizhong, Guo Qiliang, Xianglong, Mo Jirong, Lin Qi",
            "mask_bottom_bar": False,
        },
        {
            "start_frame": 1330,
            "end_frame": 1595,
            "zh": "程式編寫：程式監督・戰鬥程式 呂建德 / 主程式 張協益",
            "en": "PROGRAMMING\nProgramming Director & Combat: Lu Jiande | Main Programming: Zhang Xieyi",
            "mask_bottom_bar": False,
        },
        {
            "start_frame": 1640,
            "end_frame": 1895,
            "zh": "美術製作：美術監督・介面設計 蕭敏男 / 戰鬥特效 蕭敏男、吳孟原、王樑華 / 2D戰鬥動畫 蕭敏男、吳孟原、黃旗維",
            "en": "ART (1/2)\nArt Director & UI: Xiao Minnan | Combat FX: Xiao Minnan, Wu Mengyuan, Wang Lianghua | 2D Combat: Xiao Minnan, Wu Mengyuan, Huang Qiwei",
            "mask_bottom_bar": False,
        },
        {
            "start_frame": 1940,
            "end_frame": 2195,
            "zh": "美術製作：2D劇情動畫 林家揚、吳鎮丞、曾世球 / 3D場景製作 莫季融、張佑伶、陳怡津 / 3D場景編輯 蕭敏男、王正興、張宏文",
            "en": "ART (2/2)\n2D Scenario: Lin Jiayang, Wu Zhencheng, Zeng Shiqiu | 3D Scenes: Mo Jirong, Zhang Youling, Chen Yijin | 3D Editing: Xiao Minnan, Wang Zhengxing, Zhang Hongwen",
            "mask_bottom_bar": False,
        },
        {
            "start_frame": 2240,
            "end_frame": 2495,
            "zh": "3D動畫：3D模型・過場動畫 侯麗君、鍾佩玲、嚴玉芳 / 廣告動畫 王樑華 / 結尾動畫 侯松得、王樑華",
            "en": "3D ANIMATION\nModels & Cutscenes: Hou Lijun, Zhong Peiling, Yan Yufang | Promo CG: Wang Lianghua | Ending: Hou Songde, Wang Lianghua",
            "mask_bottom_bar": False,
        },
        {
            "start_frame": 2540,
            "end_frame": 2795,
            "zh": "音樂製作：遊戲配樂・3D CG配音 陳冠名 / 遊戲配音製作 陳冠名、蕭敏男",
            "en": "MUSIC & AUDIO\nOriginal Music & CG Audio: Chen Guanming | Voice Production: Chen Guanming, Xiao Minnan",
            "mask_bottom_bar": False,
        },
        {
            "start_frame": 2840,
            "end_frame": 3120,
            "zh": "企劃宣傳：宣傳規劃・美術規劃 方惠宗、湯容榕 / 官方網站 黃湘萍 / 封盒海報 侯松得 / 使用手冊 夏碩甫、張宏文",
            "en": "MARKETING\nMarketing & Manual Art: Fang Huizong, Tang Rongrong | Website: Huang Xiangping | Package Art: Hou Songde | Manual: Xia Shuofu, Zhang Hongwen",
            "mask_bottom_bar": False,
        },
        {
            "start_frame": 3150,
            "end_frame": 3420,
            "zh": "特別感謝：巴哈姆特電玩網站、遊戲基地電玩網站、次世代遊戲雜誌、遊戲世界遊戲雜誌、軟體世界遊戲雜誌、電腦玩家遊戲雜誌、新遊戲時代遊戲雜誌、電玩快打、電玩駭客",
            "en": "SPECIAL THANKS\nBahamut, Gamebase, Next-Gen Magazine, Game World, Software World, PC Gamer, New Game Age, Game Beat TV, Game Hacker TV",
            "mask_bottom_bar": False,
        },
    ],
}


def inspect_bink_header(path: Path) -> Dict:
    """Read exact Bink (`BIKi`) header metadata directly from a `.dat` / `.bik` movie file."""
    with path.open("rb") as fp:
        head = fp.read(44)
    if len(head) < 44 or head[:3] != b"BIK":
        raise ValueError(f"{path}: not a Bink video (magic={head[:4]!r})")
    fsize, frames, _, _, w, h, fps_n, fps_d, flags, atracks = struct.unpack_from("<IIIIIIIIII", head, 4)
    fps = round(fps_n / fps_d, 2) if fps_d else 0.0
    return {
        "file": path.name,
        "magic": head[:4].decode("ascii", errors="replace"),
        "width": int(w),
        "height": int(h),
        "frames": int(frames),
        "fps": fps,
        "duration_s": round(frames / (fps_n / fps_d), 1) if fps_n and fps_d else 0.0,
        "audio_tracks": int(atracks),
        "flags": int(flags),
        "declared_size": int(fsize) + 8,
    }


def validate_fmv_subtitles_catalog(catalog: Optional[Dict[str, List[Dict]]] = None) -> List[str]:
    """Validate frame ordering, non-overlap, non-empty ASCII EN text, and zero CJK leakage."""
    if catalog is None:
        catalog = HSJ_FMV_SUBTITLES_CATALOG
    audit_frames = {m["file"].lower(): m["frames"] for m in HSJ_FMV_AUDIT}
    expected_text_movies = {m["file"].lower() for m in HSJ_FMV_AUDIT if m["has_zh_text"]}
    issues: List[str] = []

    present_lower = {k.lower() for k in catalog}
    for req in sorted(expected_text_movies - present_lower):
        issues.append(f"{req}: missing from subtitle catalog despite has_zh_text=True")

    for mov, cues in catalog.items():
        max_f = audit_frames.get(mov.lower())
        if max_f is None:
            issues.append(f"{mov}: unknown movie not in HSJ_FMV_AUDIT")
            continue
        if not cues:
            issues.append(f"{mov}: empty cue list")
            continue
        prev_end = -1
        for i, cue in enumerate(cues):
            sf = int(cue["start_frame"])
            ef = int(cue["end_frame"])
            en = str(cue.get("en", "")).strip()
            if sf < 0 or ef < sf or ef > max_f:
                issues.append(f"{mov}[{i}]: invalid frame range {sf}..{ef} (max {max_f})")
            if sf <= prev_end:
                issues.append(f"{mov}[{i}]: overlaps previous cue (start {sf} <= prev_end {prev_end})")
            if not en:
                issues.append(f"{mov}[{i}]: empty English subtitle")
            if any(ord(ch) > 127 for ch in en):
                issues.append(f"{mov}[{i}]: non-ASCII char leaked into English subtitle: {en!r}")
            prev_end = ef
    return issues


def export_fmv_subtitles_json(out_path: Path, catalog: Optional[Dict[str, List[Dict]]] = None) -> Dict:
    """Validate and atomically write timed FMV subtitles JSON for tooling and runtime overlay."""
    if catalog is None:
        catalog = HSJ_FMV_SUBTITLES_CATALOG
    issues = validate_fmv_subtitles_catalog(catalog)
    if issues:
        raise ValueError("hsj FMV subtitle catalog validation failed:\n" + "\n".join(issues))

    payload = {
        "version": 1,
        "game": "hsj",
        "default_fps": 30,
        "fps_by_movie": {m["file"]: m["fps"] for m in HSJ_FMV_AUDIT},
        "audited_movie_count": len(HSJ_FMV_AUDIT),
        "movie_count": len(catalog),
        "total_cues": sum(len(v) for v in catalog.values()),
        "audit": HSJ_FMV_AUDIT,
        "movies": {
            mov: [
                {
                    "start_frame": int(c["start_frame"]),
                    "end_frame": int(c["end_frame"]),
                    "zh": c.get("zh", ""),
                    "en": c["en"],
                    "mask_bottom_bar": bool(c.get("mask_bottom_bar", False)),
                }
                for c in cues
            ]
            for mov, cues in catalog.items()
        },
    }
    out_path.parent.mkdir(parents=True, exist_ok=True)
    tmp_path = out_path.with_suffix(out_path.suffix + ".tmp")
    try:
        tmp_path.write_text(json.dumps(payload, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
        os.replace(tmp_path, out_path)
    except Exception:
        tmp_path.unlink(missing_ok=True)
        raise
    return {
        "out_path": str(out_path),
        "audited_movie_count": payload["audited_movie_count"],
        "movie_count": payload["movie_count"],
        "total_cues": payload["total_cues"],
    }


def main() -> None:
    import argparse

    ap = argparse.ArgumentParser(description="Export validated hsj Bink FMV EN subtitles JSON.")
    ap.add_argument("--out", type=Path, required=True, help="Output JSON path")
    ap.add_argument("--mirror", type=Path, default=None, help="Optional second mirror JSON path")
    args = ap.parse_args()
    res = export_fmv_subtitles_json(args.out)
    print(f"Wrote {res['out_path']} ({res['movie_count']}/{res['audited_movie_count']} movies, {res['total_cues']} cues)")
    if args.mirror is not None:
        res2 = export_fmv_subtitles_json(args.mirror)
        print(f"Mirrored {res2['out_path']} ({res2['total_cues']} cues)")


if __name__ == "__main__":
    main()
