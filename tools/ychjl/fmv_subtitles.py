"""Bink FMV audit catalog and timed ZH -> EN subtitle exporter for ychjl (`multimedia/Mov/1.Dat..10.Dat`).

All 10 videos in `work/ychjl/game/multimedia/Mov/` were audited frame-by-frame via BIKi headers,
`ffmpeg` rawvideo scans, `agy-vision` PaddleOCR v4 (`onnx_full`), and visual inspection:
  - 1.Dat  (5731 frames @ 30.00 fps, 191.0s, 44.1kHz stereo) : Han-Tang / Dynasty splash + opening CG (1 cue)
  - 2.Dat  ( 361 frames @ 30.00 fps,  12.0s, 44.1kHz stereo) : Twin-serpent medallion + title calligraphy (2 cues)
  - 3.Dat  (1650 frames @ 30.00 fps,  55.0s, 22.05kHz stereo): Prologue dream monologue (5 cues)
  - 4.Dat  ( 245 frames @ 30.00 fps,   8.2s, 44.1kHz stereo) : Floating citadel dark sky vortex (no ZH text)
  - 5.Dat  (1690 frames @ 30.00 fps,  56.3s, 44.1kHz stereo) : Sandstorm / vortex swallowing desert ruins (no ZH text)
  - 6.Dat  ( 320 frames @ 30.00 fps,  10.7s, 22.05kHz stereo): Vertical light beam from storm clouds (no ZH text)
  - 7.Dat  (3600 frames @ 30.00 fps, 120.0s, 44.1kHz stereo) : Climax confrontation Xiahou Yi & Bing Li (26 cues, mask_bottom_bar=True)
  - 8.Dat  (3600 frames @ 30.00 fps, 120.0s, 44.1kHz stereo) : Alternate ending Xiahou Yi & Murong Xuanji (26 cues, mask_bottom_bar=True)
  - 9.Dat  (3024 frames @ 30.00 fps, 100.8s, 44.1kHz stereo) : Ending staff credits + desert epilogue (19 cues)
  - 10.Dat ( 102 frames @ 23.98 fps,   4.3s, 44.1kHz stereo) : Game Over red brush calligraphy `敗陣` (1 cue)
"""

from __future__ import annotations

import json
import os
from pathlib import Path
from typing import Dict, List, Optional

REPO_ROOT = Path(__file__).resolve().parents[2]
DEFAULT_SOURCE_CATALOG_PATH = REPO_ROOT / "traducao" / "ychjl" / "fmv_subtitles_en.json"

YCHJL_FMV_AUDIT: List[Dict] = [
    {"file": "1.Dat",  "width": 640, "height": 480, "frames": 5731, "fps": 30.00, "duration_s": 191.0, "audio_hz": 44100, "channels": 2, "has_zh_text": True,  "mask_bottom_bar": False, "summary": "Han-Tang / Dynasty publisher splash + desert ruins & Xiahou Yi opening CG"},
    {"file": "2.Dat",  "width": 640, "height": 480, "frames":  361, "fps": 30.00, "duration_s":  12.0, "audio_hz": 44100, "channels": 2, "has_zh_text": True,  "mask_bottom_bar": False, "summary": "Twin-serpent medallion + title calligraphy (幽城幻劍錄 / 天地劫序傳)"},
    {"file": "3.Dat",  "width": 640, "height": 480, "frames": 1650, "fps": 30.00, "duration_s":  55.0, "audio_hz": 22050, "channels": 2, "has_zh_text": True,  "mask_bottom_bar": False, "summary": "Prologue dream sequence with 5 poetic monologue cards"},
    {"file": "4.Dat",  "width": 640, "height": 480, "frames":  245, "fps": 30.00, "duration_s":   8.2, "audio_hz": 44100, "channels": 2, "has_zh_text": False, "mask_bottom_bar": False, "summary": "Dark sky vortex revealing the floating citadel (music/SFX only)"},
    {"file": "5.Dat",  "width": 640, "height": 480, "frames": 1690, "fps": 30.00, "duration_s":  56.3, "audio_hz": 44100, "channels": 2, "has_zh_text": False, "mask_bottom_bar": False, "summary": "Sandstorm, vortex swallowing ruins, sea and cliff rider (music/SFX only)"},
    {"file": "6.Dat",  "width": 640, "height": 480, "frames":  320, "fps": 30.00, "duration_s":  10.7, "audio_hz": 22050, "channels": 2, "has_zh_text": False, "mask_bottom_bar": False, "summary": "Vertical pillar of light piercing storm clouds (music/SFX only)"},
    {"file": "7.Dat",  "width": 640, "height": 480, "frames": 3600, "fps": 30.00, "duration_s": 120.0, "audio_hz": 44100, "channels": 2, "has_zh_text": True,  "mask_bottom_bar": True,  "summary": "Climax confrontation (Xiahou Yi & Bing Li) -- 26 burned-in ZH letterbox subtitles"},
    {"file": "8.Dat",  "width": 640, "height": 480, "frames": 3600, "fps": 30.00, "duration_s": 120.0, "audio_hz": 44100, "channels": 2, "has_zh_text": True,  "mask_bottom_bar": True,  "summary": "Alternate ending confrontation (Xiahou Yi & Murong Xuanji) -- 26 burned-in ZH letterbox subtitles"},
    {"file": "9.Dat",  "width": 640, "height": 480, "frames": 3024, "fps": 30.00, "duration_s": 100.8, "audio_hz": 44100, "channels": 2, "has_zh_text": True,  "mask_bottom_bar": False, "summary": "Ending staff credits (18 cards) & desert traveler epilogue"},
    {"file": "10.Dat", "width": 640, "height": 480, "frames":  102, "fps": 23.98, "duration_s":   4.3, "audio_hz": 44100, "channels": 2, "has_zh_text": True,  "mask_bottom_bar": False, "summary": "Game Over red brush calligraphy (敗陣)"},
]

# Complete frame-accurate EN literary catalog for all 7 Bink FMVs containing Chinese text (80 cues total).
YCHJL_FMV_SUBTITLES_CATALOG: Dict[str, List[Dict]] = {
    "1.Dat": [
        {
            "start_frame": 1,
            "end_frame": 155,
            "zh": "漢堂國際資訊股份有限公司",
            "en": "Han-Tang International",
            "mask_bottom_bar": False,
        },
    ],
    "2.Dat": [
        {
            "start_frame": 90,
            "end_frame": 284,
            "zh": "幽城幻劍錄",
            "en": "GHOSTLY UNDERWORLD CASTLE\nChronicle of the Phantom Sword",
            "mask_bottom_bar": False,
        },
        {
            "start_frame": 285,
            "end_frame": 361,
            "zh": "天地劫序傳　幽城幻劍錄",
            "en": "TIANDI JIE PREQUEL\nGhostly Underworld Castle: Chronicle of the Phantom Sword",
            "mask_bottom_bar": False,
        },
    ],
    "3.Dat": [
        {
            "start_frame": 20,
            "end_frame": 124,
            "zh": "「....我為何來到這裡？」",
            "en": "\"...Why have I come to this place?\"",
            "mask_bottom_bar": False,
        },
        {
            "start_frame": 363,
            "end_frame": 500,
            "zh": "「....而我，又將向何處而去？」",
            "en": "\"...And whither am I bound from here?\"",
            "mask_bottom_bar": False,
        },
        {
            "start_frame": 681,
            "end_frame": 819,
            "zh": "「....我記不得那麼多了。但是....」",
            "en": "\"...I can no longer remember so much. Yet...\"",
            "mask_bottom_bar": False,
        },
        {
            "start_frame": 999,
            "end_frame": 1132,
            "zh": "「....我知道，她還在那裡等著我。」",
            "en": "\"...I know she is still waiting for me there.\"",
            "mask_bottom_bar": False,
        },
        {
            "start_frame": 1325,
            "end_frame": 1418,
            "zh": "「我來了........」",
            "en": "\"I am coming...\"",
            "mask_bottom_bar": False,
        },
    ],
    "7.Dat": [
        {"start_frame": 14, "end_frame": 83, "zh": "幽寰證此約，七魄俱為憑", "en": "Let the Nether Void bear witness to this oath; my seven mortal souls stand pledge.", "mask_bottom_bar": True},
        {"start_frame": 95, "end_frame": 163, "zh": "魂裊還無明，諸厲化紛英...", "en": "As wisps of spirit return to the Unenlightened Dark, let all fierce powers scatter like petals...", "mask_bottom_bar": True},
        {"start_frame": 215, "end_frame": 284, "zh": "... 吾心共天契，請憑神御臨...", "en": "...My heart joins the Heavenly Pact--I beseech the divine vessel to descend...", "mask_bottom_bar": True},
        {"start_frame": 440, "end_frame": 509, "zh": "... 冰璃！快住手！！", "en": "...Bing Li! Stop at once!!", "mask_bottom_bar": True},
        {"start_frame": 664, "end_frame": 734, "zh": "嘿.. 『天契律障』...", "en": "Heh... the Heavenly Pact Barrier...", "mask_bottom_bar": True},
        {"start_frame": 754, "end_frame": 824, "zh": "... 這種東西豈能擋得了我？！", "en": "...Could a thing like this ever bar my way?!", "mask_bottom_bar": True},
        {"start_frame": 844, "end_frame": 959, "zh": "逆破陰陽九重封朔亂辰玉倚鈞天俱喪...", "en": "Shatter Yin and Yang, break the ninefold seal--let the stars fall out of order and heaven's vault crumble...", "mask_bottom_bar": True},
        {"start_frame": 1055, "end_frame": 1098, "zh": "... 啊！", "en": "...Ah!", "mask_bottom_bar": True},
        {"start_frame": 1105, "end_frame": 1172, "zh": "『天契律障』竟然...", "en": "The Heavenly Pact Barrier actually...", "mask_bottom_bar": True},
        {"start_frame": 1209, "end_frame": 1279, "zh": "... 冰璃！難道妳連我的話都不聽了麼？！", "en": "...Bing Li! Will you not even heed my words anymore?!", "mask_bottom_bar": True},
        {"start_frame": 1289, "end_frame": 1359, "zh": "你別難過.. 因為我會一直在這裡，哪裡都不會去..", "en": "Do not grieve... for I will remain right here, and go nowhere else...", "mask_bottom_bar": True},
        {"start_frame": 1362, "end_frame": 1432, "zh": "不論是千年或是萬年，在下次幽界之門開啟的時刻..", "en": "Whether a thousand years or ten thousand pass, when the Gate of the Nether Realm opens once more...", "mask_bottom_bar": True},
        {"start_frame": 1438, "end_frame": 1507, "zh": "我會等著你來...", "en": "I will be waiting for you...", "mask_bottom_bar": True},
        {"start_frame": 1525, "end_frame": 1586, "zh": "... 不！千年的等待已經夠了！", "en": "...No! A thousand years of waiting is enough!", "mask_bottom_bar": True},
        {"start_frame": 1593, "end_frame": 1656, "zh": "我不要再跟妳分開了！", "en": "I refuse to be parted from you ever again!", "mask_bottom_bar": True},
        {"start_frame": 1666, "end_frame": 1735, "zh": "讓我走吧.. 『憑神之契』的願誓上達三天、下傳八荒", "en": "Let me go... The vow of the Pact of the Vessel reaches the Three Heavens above and the Eight Wastes below.", "mask_bottom_bar": True},
        {"start_frame": 1742, "end_frame": 1811, "zh": "而『天契律障』的至上之力，即令神魔至尊都不能違逆..", "en": "And the supreme might of the Heavenly Pact Barrier cannot be defied even by the Sovereign of Gods and Demons...", "mask_bottom_bar": True},
        {"start_frame": 1838, "end_frame": 1907, "zh": "絕不！以羅喉祭使之名，我絕不讓妳走！", "en": "Never! In the name of Rahu's Ritual Envoy, I will never let you go!", "mask_bottom_bar": True},
        {"start_frame": 1914, "end_frame": 1983, "zh": "別這樣.. 我感到『天契律障』越來越強了...", "en": "Do not do this... I can feel the Heavenly Pact Barrier growing ever stronger...", "mask_bottom_bar": True},
        {"start_frame": 1990, "end_frame": 2059, "zh": "再這樣下去，即使幽垠之戒的力量也會抵受不住的..", "en": "If this goes on, even the power of the Ring of the Nether Void will not withstand it...", "mask_bottom_bar": True},
        {"start_frame": 2079, "end_frame": 2148, "zh": "... 不管怎樣，我絕不會鬆手的！...", "en": "...No matter what happens, I will never let go!...", "mask_bottom_bar": True},
        {"start_frame": 2188, "end_frame": 2256, "zh": "..... 不！！！！", "en": "...No!!", "mask_bottom_bar": True},
        {"start_frame": 2357, "end_frame": 2425, "zh": "終究還是... 別了.....", "en": "In the end... it is farewell...", "mask_bottom_bar": True},
        {"start_frame": 2533, "end_frame": 2602, "zh": "..... 冰璃！！！！！", "en": "...Bing Li!!", "mask_bottom_bar": True},
        {"start_frame": 2982, "end_frame": 3051, "zh": "..... 冰璃，妳真的要離我而去麼？！", "en": "...Bing Li, are you truly leaving me behind?!", "mask_bottom_bar": True},
        {"start_frame": 3230, "end_frame": 3298, "zh": "... 霍雍，吾等後會有期.....", "en": "...Huo Yong, we shall meet again...", "mask_bottom_bar": True},
    ],
    "8.Dat": [
        {"start_frame": 14, "end_frame": 83, "zh": "幽寰證此約，七魄俱為憑", "en": "Let the Nether Void bear witness to this oath; my seven mortal souls stand pledge.", "mask_bottom_bar": True},
        {"start_frame": 95, "end_frame": 163, "zh": "魂裊還無明，諸厲化紛英...", "en": "As wisps of spirit return to the Unenlightened Dark, let all fierce powers scatter like petals...", "mask_bottom_bar": True},
        {"start_frame": 215, "end_frame": 284, "zh": "... 吾心共天契，請憑神御臨...", "en": "...My heart joins the Heavenly Pact--I beseech the divine vessel to descend...", "mask_bottom_bar": True},
        {"start_frame": 440, "end_frame": 509, "zh": "... 璇妹，住手！我不許妳這麼做!!", "en": "...Xuanji, stop! I won't let you do this!!", "mask_bottom_bar": True},
        {"start_frame": 664, "end_frame": 734, "zh": "嘿.. 『天契律障』...", "en": "Heh... the Heavenly Pact Barrier...", "mask_bottom_bar": True},
        {"start_frame": 754, "end_frame": 824, "zh": "... 這種東西豈能擋得了我?!", "en": "...Could a thing like this ever bar my way?!", "mask_bottom_bar": True},
        {"start_frame": 844, "end_frame": 959, "zh": "逆破陰陽九重封朔亂辰玉倚鈞天俱喪...", "en": "Shatter Yin and Yang, break the ninefold seal--let the stars fall out of order and heaven's vault crumble...", "mask_bottom_bar": True},
        {"start_frame": 1054, "end_frame": 1099, "zh": "... 夏侯大哥!", "en": "...Big Brother Xiahou!", "mask_bottom_bar": True},
        {"start_frame": 1105, "end_frame": 1172, "zh": "『天契律障』竟然...", "en": "The Heavenly Pact Barrier actually...", "mask_bottom_bar": True},
        {"start_frame": 1209, "end_frame": 1279, "zh": "... 璇妹！難道妳連我的話都不聽了麼?!", "en": "...Xuanji! Won't you even listen to me anymore?!", "mask_bottom_bar": True},
        {"start_frame": 1289, "end_frame": 1373, "zh": "夏侯大哥，我也想永遠待在你身邊，聽你叫我璇妹的聲音", "en": "Big Brother Xiahou, I wanted to stay by your side forever too, listening to you call my name...", "mask_bottom_bar": True},
        {"start_frame": 1378, "end_frame": 1448, "zh": "可是如果犧牲我就能保住大家的性命跟三界...", "en": "But if sacrificing myself can save everyone's lives and the Three Realms...", "mask_bottom_bar": True},
        {"start_frame": 1455, "end_frame": 1507, "zh": "那是很值得的...", "en": "Then it's worth everything...", "mask_bottom_bar": True},
        {"start_frame": 1525, "end_frame": 1586, "zh": "... 不!!璇妹...", "en": "...No!! Xuanji...", "mask_bottom_bar": True},
        {"start_frame": 1593, "end_frame": 1656, "zh": ".. 我已經失去了冰璃，我不要再失去妳!", "en": "...I've already lost Bing Li--I won't lose you too!", "mask_bottom_bar": True},
        {"start_frame": 1666, "end_frame": 1735, "zh": "夏侯大哥，我知道，我永遠取代不了冰璃姊姊的位置..", "en": "Big Brother Xiahou, I know I could never take Sister Bing Li's place...", "mask_bottom_bar": True},
        {"start_frame": 1742, "end_frame": 1811, "zh": "但你會因此永遠記著，我這個話總是說不出口的傻姑娘..", "en": "Yet because of this, you'll always remember this foolish girl who could never say what was in her heart...", "mask_bottom_bar": True},
        {"start_frame": 1838, "end_frame": 1907, "zh": "絕不!以羅喉祭使之名，我絕不讓妳走!", "en": "Never! In the name of Rahu's Ritual Envoy, I will never let you go!", "mask_bottom_bar": True},
        {"start_frame": 1914, "end_frame": 1983, "zh": "夏侯大哥.. 我感到那『天契律障』越來越強了...", "en": "Big Brother Xiahou... I can feel the Heavenly Pact Barrier growing stronger...", "mask_bottom_bar": True},
        {"start_frame": 1990, "end_frame": 2059, "zh": "再這樣下去，即使幽垠之戒的力量也會抵受不住的..", "en": "If this goes on, even the Ring of the Nether Void won't be able to withstand it...", "mask_bottom_bar": True},
        {"start_frame": 2079, "end_frame": 2148, "zh": "... 不管怎樣，我絕不會鬆手的!...", "en": "...No matter what happens, I won't let go!...", "mask_bottom_bar": True},
        {"start_frame": 2188, "end_frame": 2256, "zh": "..... 不!!!!", "en": "...No!!", "mask_bottom_bar": True},
        {"start_frame": 2357, "end_frame": 2425, "zh": "夏侯大哥，咱們... 別了.....", "en": "Big Brother Xiahou... farewell...", "mask_bottom_bar": True},
        {"start_frame": 2533, "end_frame": 2601, "zh": "..... 璇妹!!!!!", "en": "...Xuanji!!", "mask_bottom_bar": True},
        {"start_frame": 2982, "end_frame": 3051, "zh": "..... 璇妹，妳真的要離我而去麼?!", "en": "...Xuanji, are you truly leaving me behind?!", "mask_bottom_bar": True},
        {"start_frame": 3230, "end_frame": 3298, "zh": "... 霍雍，吾等後會有期.....", "en": "...Huo Yong, we shall meet again...", "mask_bottom_bar": True},
    ],
    "9.Dat": [
        {"start_frame": 60, "end_frame": 149, "zh": "幽城幻劍錄", "en": "Ghostly Underworld Castle: Chronicle of the Phantom Sword\n-- Staff Credits --", "mask_bottom_bar": False},
        {"start_frame": 150, "end_frame": 270, "zh": "遊戲監製：總監製/趙浩然 專案監製/侯松得 專案監製協力/羅元聰", "en": "Executive Production\nProducer: Zhao Haoran | Project Director: Hou Songde", "mask_bottom_bar": False},
        {"start_frame": 300, "end_frame": 420, "zh": "文字企劃設定：劇本編撰/葉明璋 戰鬥系統規劃統籌/葉明璋 劇情企劃協力/陳穗伶 劇情編輯協力/張協益", "en": "Scenario & System Design\nLead Writer & Battle Designer: Ye Mingzhang | Staff: Chen Suiling, Zhang Xieyi", "mask_bottom_bar": False},
        {"start_frame": 450, "end_frame": 570, "zh": "圖像原畫設定：人物設定總監/侯松得 場景設定總監/陳志中", "en": "Character & Environment Concept Art (I)\nCharacter Director: Hou Songde | Scene Director: Chen Zhizhong", "mask_bottom_bar": False},
        {"start_frame": 600, "end_frame": 720, "zh": "圖像原畫設定：敵方與劇情角色/侯松得 場景與上色/陳志中 表情與道具/許乃英", "en": "Character & Environment Concept Art (II)\nEnemies, Portraits, Scenes & Items: Hou Songde, Chen Zhizhong, Xu Naiying", "mask_bottom_bar": False},
        {"start_frame": 750, "end_frame": 900, "zh": "程式設計編寫：程式設計監督/呂建德 地圖模式/張協益 介面與編輯器/呂建德.張協益.羅元聰.吳省園", "en": "Programming\nLead Programmer: Lu Jiande | Map & UI: Zhang Xieyi, Luo Yuancong, Wu Xingyuan", "mask_bottom_bar": False},
        {"start_frame": 930, "end_frame": 1050, "zh": "遊戲美術製作：戰鬥特效/蕭敏男 操作介面/葉明璋.蕭敏男.簡瑞振 2D戰鬥動畫/蕭敏男.簡瑞振.吳孟原.吳鎮丞", "en": "Game Art Production (I) -- Battle FX, UI & 2D Combat\nXiao Minnan, Jian Ruizhen, Ye Mingzhang, Wu Mengyuan, Wu Zhencheng", "mask_bottom_bar": False},
        {"start_frame": 1080, "end_frame": 1200, "zh": "遊戲美術製作：2D劇情人物與特效執行/簡瑞振.張文誌.陳羽嫻.楊靜紋.高玉露.鄧依心.吳鎮丞", "en": "Game Art Production (II) -- 2D Story Sprites & Event FX\nJian Ruizhen, Zhang Wenzhi, Chen Yuxian, Yang Jingwen, Gao Yulu, Deng Yixin", "mask_bottom_bar": False},
        {"start_frame": 1230, "end_frame": 1350, "zh": "遊戲美術製作：3D場景規劃與製作執行/蕭敏男.簡瑞振.劉孟芳.劉文豪.陳志中 等", "en": "Game Art Production (III) -- 3D Environments\nXiao Minnan, Jian Ruizhen, Liu Mengfang, Liu Wenhao, Chen Zhizhong & Team", "mask_bottom_bar": False},
        {"start_frame": 1380, "end_frame": 1500, "zh": "3D CG動畫製作：場景特效/簡瑞振 等 3D人物動作與動畫效果/李傑琦.侯麗君.鍾佩玲.嚴玉芳.陳慶鴻", "en": "3D CG Cinematics (I) -- Animation & Visual Effects\nLi Jieqi, Hou Lijun, Zhong Peiling, Yan Yufang, Chen Qinghong", "mask_bottom_bar": False},
        {"start_frame": 1530, "end_frame": 1680, "zh": "3D CG動畫製作：特效編輯/李傑琦.陳慶鴻 程式支援協力/智冠科技股份有限公司", "en": "3D CG Cinematics (II)\nFX Editing: Li Jieqi, Chen Qinghong | Technical Support: Soft-World International", "mask_bottom_bar": False},
        {"start_frame": 1710, "end_frame": 1830, "zh": "音樂創意製作：配樂製作與3DCG配樂/陳冠名 遊戲音效配音/陳冠名.蕭敏男", "en": "Music & Sound Design\nOriginal Score & CG Music: Chen Guanming | SFX: Chen Guanming, Xiao Minnan", "mask_bottom_bar": False},
        {"start_frame": 1860, "end_frame": 1980, "zh": "企劃宣傳：官網與宣傳/黃湘萍 包裝封盒/黃湘萍.湯容榕 封盒彩圖/侯麗君.嚴玉芳.侯松得 光碟設計/方惠宗", "en": "Publicity & Packaging\nWeb & Box Design: Huang Xiangping, Tang Rongrong | Cover Art: Hou Lijun, Hou Songde", "mask_bottom_bar": False},
        {"start_frame": 2010, "end_frame": 2130, "zh": "企劃宣傳：使用手冊/葉明璋.陳穗伶.許景皓 海報彩圖/嚴玉芳.侯松得 設定集/陳穗伶.湯容榕.黃湘萍", "en": "Manual, Poster & Artbook Production\nYe Mingzhang, Chen Suiling, Xu Jinghao, Yan Yufang, Hou Songde", "mask_bottom_bar": False},
        {"start_frame": 2160, "end_frame": 2280, "zh": "企劃宣傳：週邊規劃與宣傳動畫/黃湘萍.蕭敏男.陳慶鴻.王樑華.簡瑞振 配樂/陳冠名 支援/智冠科技", "en": "Promotional Media & Trailer\nXiao Minnan, Chen Qinghong, Wang Lianghua, Jian Ruizhen, Chen Guanming", "mask_bottom_bar": False},
        {"start_frame": 2310, "end_frame": 2430, "zh": "商品行銷：統籌/趙浩然.張家瑞 北中南部行銷/智冠科技股份有限公司 及行銷團隊", "en": "Sales & Distribution\nDirectors: Zhao Haoran, Zhang Jiarui | Soft-World International & Regional Teams", "mask_bottom_bar": False},
        {"start_frame": 2460, "end_frame": 2609, "zh": "特別感謝：台北之音、巴哈姆特、遊戲基地、Webs-TV、電玩快打、電玩大觀園、次世代遊戲雜誌", "en": "Special Thanks\nHit FM, Bahamut, Gamebase, Webs-TV, Game Show Media & Press", "mask_bottom_bar": False},
        {"start_frame": 2610, "end_frame": 2759, "zh": "特別感謝：以及眾多不及備載對本公司與幽城幻劍錄支持鼓勵的玩家們....", "en": "Special Thanks\nAnd to all the players who have supported Han-Tang and Ghostly Underworld Castle...", "mask_bottom_bar": False},
        {"start_frame": 2760, "end_frame": 2910, "zh": "終", "en": "THE END", "mask_bottom_bar": False},
    ],
    "10.Dat": [
        {
            "start_frame": 15,
            "end_frame": 102,
            "zh": "敗陣",
            "en": "FALLEN IN BATTLE",
            "mask_bottom_bar": False,
        },
    ],
}


def validate_fmv_subtitles_catalog(
    catalog: Dict[str, List[Dict]] = YCHJL_FMV_SUBTITLES_CATALOG,
    require_all_zh_movies: bool = False,
) -> List[str]:
    """Validate frame ordering, non-overlap, non-empty ASCII EN text, zero CJK leakage, and bottom-bar masking."""
    audit_by_name = {m["file"].lower(): m for m in YCHJL_FMV_AUDIT}
    issues: List[str] = []

    if require_all_zh_movies:
        present = {k.lower() for k in catalog}
        for m in YCHJL_FMV_AUDIT:
            if m["has_zh_text"] and m["file"].lower() not in present:
                issues.append(f"Missing required ZH-text FMV in catalog: {m['file']}")

    for mov, cues in catalog.items():
        audit = audit_by_name.get(mov.lower())
        if audit is None:
            issues.append(f"{mov}: unknown movie not in YCHJL_FMV_AUDIT")
            continue
        max_f = audit["frames"]
        if not cues:
            issues.append(f"{mov}: empty cue list")
            continue
        prev_end = 0
        for i, cue in enumerate(cues):
            sf = int(cue["start_frame"])
            ef = int(cue["end_frame"])
            en = str(cue.get("en", "")).strip()
            if sf <= 0 or ef < sf or ef > max_f:
                issues.append(f"{mov}[{i}]: invalid frame range {sf}..{ef} (max {max_f})")
            if sf <= prev_end:
                issues.append(f"{mov}[{i}]: overlaps previous cue (start {sf} <= prev_end {prev_end})")
            if not en:
                issues.append(f"{mov}[{i}]: empty English subtitle")
            if audit["mask_bottom_bar"] and not bool(cue.get("mask_bottom_bar", False)):
                issues.append(f"{mov}[{i}]: burned-in letterbox ZH movie requires mask_bottom_bar=True")
            if any(
                (0x3000 <= ord(ch) <= 0x303F)
                or (0x3400 <= ord(ch) <= 0x4DBF)
                or (0x4E00 <= ord(ch) <= 0x9FFF)
                or (0xFF00 <= ord(ch) <= 0xFFEF)
                for ch in en
            ):
                issues.append(f"{mov}[{i}]: CJK leaked into English subtitle: {en!r}")
            prev_end = ef
    return issues


def load_fmv_subtitles_catalog(source_json: Path = DEFAULT_SOURCE_CATALOG_PATH) -> Dict[str, List[Dict]]:
    """Load the tracked FMV subtitle catalog JSON (`traducao/ychjl/fmv_subtitles_en.json`)."""
    data = json.loads(source_json.read_text(encoding="utf-8"))
    return data["movies"]


def export_fmv_subtitles_json(
    out_path: Path,
    catalog: Optional[Dict[str, List[Dict]]] = None,
    require_all_zh_movies: bool = False,
) -> Dict:
    """Validate and write `ychjl_fmv_subtitles.json` for runtime D3D11Presenter overlay."""
    cat = YCHJL_FMV_SUBTITLES_CATALOG if catalog is None else catalog
    issues = validate_fmv_subtitles_catalog(cat, require_all_zh_movies=require_all_zh_movies)
    if issues:
        raise ValueError("ychjl FMV subtitle catalog validation failed:\n" + "\n".join(issues))

    payload = {
        "version": 1,
        "fps": 30,
        "audited_movie_count": len(YCHJL_FMV_AUDIT),
        "movie_count": len(cat),
        "total_cues": sum(len(v) for v in cat.values()),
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
            for mov, cues in cat.items()
        },
    }
    out_path.parent.mkdir(parents=True, exist_ok=True)
    tmp_path = out_path.with_suffix(out_path.suffix + ".tmp")
    try:
        tmp_path.write_text(json.dumps(payload, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
        os.replace(tmp_path, out_path)
    except BaseException:
        tmp_path.unlink(missing_ok=True)
        raise
    return {
        "out_path": str(out_path),
        "movie_count": payload["movie_count"],
        "total_cues": payload["total_cues"],
    }


def main() -> None:
    import argparse

    ap = argparse.ArgumentParser(description="Validate and export ychjl Bink FMV EN subtitles.")
    ap.add_argument("--source", type=Path, default=None, help="Optional tracked JSON source catalog")
    ap.add_argument("--write-source", type=Path, default=None, help="Write canonical tracked source catalog JSON")
    ap.add_argument(
        "--out",
        type=Path,
        default=REPO_ROOT / "work" / "ychjl" / "game" / "en" / "ychjl_fmv_subtitles.json",
        help="Output runtime JSON path",
    )
    args = ap.parse_args()
    cat = load_fmv_subtitles_catalog(args.source) if args.source else YCHJL_FMV_SUBTITLES_CATALOG
    if args.write_source:
        res_src = export_fmv_subtitles_json(args.write_source, catalog=cat, require_all_zh_movies=True)
        print(f"Source catalog written: {res_src['out_path']} ({res_src['movie_count']} movies, {res_src['total_cues']} cues)")
    res = export_fmv_subtitles_json(args.out, catalog=cat, require_all_zh_movies=True)
    print(f"Runtime subtitles written: {res['out_path']} ({res['movie_count']} movies, {res['total_cues']} cues)")


if __name__ == "__main__":
    main()
