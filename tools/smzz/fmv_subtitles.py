"""Timed ZH -> EN literary subtitle catalog for all 10 text-bearing smzz Bink .MOV cutscenes.

Synchronized 1:1 with the 147 locked series terms in traducao/serie/series.redb (glossario_serie.md)
and frame-accurate 1-based Bink FrameNum intervals (all 10 movies are 320x200 @ 15 FPS):
  - Title.mov    (80 frames)   : Title calligraphy splash
  - Movie_00.mov (2220 frames) : Opening 2D prologue + vertical staff credits
  - Movie_09.mov (4133 frames) : 2D tragic farewell cutscene (mask_bottom_bar=True covers burned-in ZH bar)
  - Movie_10.mov (2067 frames) : Normal Ending poem + Yin Jianping epilogue
  - Movie_11.mov (2610 frames) : Companion epilogues (Shangguan Yuan, Zifeng, Zhenyin, Han Qianxiu,
                                 Yan Mingrong & Sword Saint Wu Yingzhong, Xianyu Chao, Master Bujing)
  - Movie_12.mov (1087 frames) : Xiahou Yi epilogue
  - Movie_13.mov (2817 frames) : Credits 1 end card ('續' -> 'To Be Continued...')
  - Movie_15.mov (1553 frames) : True Ending epilogue (Yin Jianping & Feng Hanyue at Pantian Ridge)
  - Movie_16.mov (4952 frames) : True Ending poem + Credits 2 end card ('續' -> 'To Be Continued...')
  - Movie_17.mov (2504 frames) : Opening trailer poetic calligraphy + Xiangyang title card
"""

from __future__ import annotations

import json
import os
from pathlib import Path
from typing import Dict, List

FMV_SUBTITLES_CATALOG: Dict[str, List[Dict]] = {
    "Title.mov": [
        {
            "start_frame": 41,
            "end_frame": 80,
            "zh": "天地劫　神魔至尊傳",
            "en": "TIANDI JIE\nLegend of the Sovereign of Gods and Demons",
            "mask_bottom_bar": False,
        },
    ],
    "Movie_00.mov": [
        {
            "start_frame": 61,
            "end_frame": 180,
            "zh": "東嶽泰山，朔望峰／此地終年煙霧瀰漫，時有妖魔出沒之說，",
            "en": "Mount Tai, the Eastern Peak — Shuowang Peak.\nPerpetually mist-shrouded, it is whispered to be haunted by demons.",
            "mask_bottom_bar": False,
        },
        {
            "start_frame": 181,
            "end_frame": 330,
            "zh": "由於日前又有居民上山採藥時遇害，",
            "en": "When local villagers gathering herbs on the mountain\nwere slain only days ago,",
            "mask_bottom_bar": False,
        },
        {
            "start_frame": 331,
            "end_frame": 555,
            "zh": "座落於忘劍峰的劍派天玄門，遂著手調查此事……",
            "en": "the Tianxuan Sect, the sword school seated atop Wangjian Peak,\nset out to investigate...",
            "mask_bottom_bar": False,
        },
        {
            "start_frame": 721,
            "end_frame": 845,
            "zh": "天玄門掌門應奉仁，帶著大弟子殷劍平和座下弟子，",
            "en": "Tianxuan Sect Leader Ying Fengren\nled senior disciple Yin Jianping and the sect's disciples,",
            "mask_bottom_bar": False,
        },
        {
            "start_frame": 846,
            "end_frame": 975,
            "zh": "在朔望峰周圍逐一搜索妖魔的蹤跡……",
            "en": "scouring the ridges around Shuowang Peak\nfor every trace of the fiends...",
            "mask_bottom_bar": False,
        },
        {
            "start_frame": 1051,
            "end_frame": 1125,
            "zh": "總監製　趙浩然",
            "en": "Executive Producer — Zhao Haoran",
            "mask_bottom_bar": False,
        },
        {
            "start_frame": 1171,
            "end_frame": 1245,
            "zh": "程式總監　羅元聰",
            "en": "Lead Programmer — Luo Yuancong",
            "mask_bottom_bar": False,
        },
        {
            "start_frame": 1291,
            "end_frame": 1365,
            "zh": "美術總監　王樑華",
            "en": "Art Director — Wang Lianghua",
            "mask_bottom_bar": False,
        },
        {
            "start_frame": 1381,
            "end_frame": 1455,
            "zh": "企劃總監　葉明璋",
            "en": "Lead Designer — Ye Mingzhang",
            "mask_bottom_bar": False,
        },
        {
            "start_frame": 1501,
            "end_frame": 1575,
            "zh": "原畫總監　侯松得",
            "en": "Character & Concept Art Director — Hou Songde",
            "mask_bottom_bar": False,
        },
    ],
    "Movie_09.mov": [
        {"start_frame": 1351, "end_frame": 1410, "zh": "月兒……", "en": "Yue'er...", "mask_bottom_bar": True},
        {"start_frame": 1426, "end_frame": 1485, "zh": "月兒……", "en": "Yue'er...", "mask_bottom_bar": True},
        {"start_frame": 1531, "end_frame": 1590, "zh": "月兒……是妳嗎？", "en": "Yue'er... is that truly you?", "mask_bottom_bar": True},
        {"start_frame": 1636, "end_frame": 1740, "zh": "月兒……", "en": "Yue'er...", "mask_bottom_bar": True},
        {"start_frame": 1756, "end_frame": 1875, "zh": "我……我以為我們不會再見面了……", "en": "I... I thought we would never meet again...", "mask_bottom_bar": True},
        {"start_frame": 1906, "end_frame": 2025, "zh": "月兒……", "en": "Yue'er...", "mask_bottom_bar": True},
        {"start_frame": 2041, "end_frame": 2130, "zh": "妳放心，我會在這兒", "en": "Rest easy — I will stay right here,", "mask_bottom_bar": True},
        {"start_frame": 2146, "end_frame": 2220, "zh": "一直陪著妳的，月兒……", "en": "always by your side, Yue'er...", "mask_bottom_bar": True},
        {"start_frame": 2236, "end_frame": 2295, "zh": "月兒……", "en": "Yue'er...", "mask_bottom_bar": True},
        {"start_frame": 2311, "end_frame": 2385, "zh": "不……殷大哥……", "en": "No... Brother Yin...", "mask_bottom_bar": True},
        {"start_frame": 2386, "end_frame": 2445, "zh": "……月兒!?", "en": "...Yue'er?!", "mask_bottom_bar": True},
        {
            "start_frame": 2446,
            "end_frame": 2520,
            "zh": "紛雪千層 天刃伴我魂",
            "en": "Beneath a thousand drifts of falling snow,\nthe Heavenly Blade keeps vigil o'er my soul;",
            "mask_bottom_bar": True,
        },
        {
            "start_frame": 2521,
            "end_frame": 2640,
            "zh": "吾心共隨 待相逢來生",
            "en": "my heart goes ever with you,\nwaiting to meet again in the life to come.",
            "mask_bottom_bar": True,
        },
        {"start_frame": 2671, "end_frame": 2775, "zh": "不……不要走！", "en": "No... don't go!", "mask_bottom_bar": True},
        {"start_frame": 2806, "end_frame": 2880, "zh": "月兒，等等我……", "en": "Yue'er, wait for me...", "mask_bottom_bar": True},
        {"start_frame": 2896, "end_frame": 2955, "zh": "還有人……", "en": "There is someone else...", "mask_bottom_bar": True},
        {"start_frame": 2956, "end_frame": 3090, "zh": "還有人，也在一直等著你……", "en": "Someone else has been waiting for you all this time...", "mask_bottom_bar": True},
        {"start_frame": 3091, "end_frame": 3165, "zh": "……怎麼會？", "en": "...How could that be?", "mask_bottom_bar": True},
        {"start_frame": 3166, "end_frame": 3270, "zh": "除了妳，還有誰會……", "en": "Who else besides you could ever...", "mask_bottom_bar": True},
        {"start_frame": 3271, "end_frame": 3405, "zh": "殷大哥，會一直記得月兒嗎？", "en": "Brother Yin... will you always remember Yue'er?", "mask_bottom_bar": True},
        {"start_frame": 3406, "end_frame": 3510, "zh": "當然，我怎麼可能會忘記，", "en": "Of course — how could I ever forget,", "mask_bottom_bar": True},
        {"start_frame": 3511, "end_frame": 3600, "zh": "忘記妳對我的一切……", "en": "forget all that you gave for me...", "mask_bottom_bar": True},
        {"start_frame": 3601, "end_frame": 3735, "zh": "那麼，就離開這兒吧……", "en": "Then leave this place behind...", "mask_bottom_bar": True},
        {"start_frame": 3766, "end_frame": 3825, "zh": "不，我……", "en": "No, I...", "mask_bottom_bar": True},
        {"start_frame": 3841, "end_frame": 3915, "zh": "……月兒!?", "en": "...Yue'er?!", "mask_bottom_bar": True},
        {"start_frame": 3931, "end_frame": 4095, "zh": "月兒……", "en": "Yue'er...", "mask_bottom_bar": True},
    ],
    "Movie_10.mov": [
        {"start_frame": 76, "end_frame": 270, "zh": "凜風捲落雪千層", "en": "Fierce winds swirl a thousand drifts of falling snow,", "mask_bottom_bar": False},
        {"start_frame": 301, "end_frame": 515, "zh": "天刃長伴孤魂枕", "en": "Where the Heavenly Blade rests beside a solitary soul.", "mask_bottom_bar": False},
        {"start_frame": 526, "end_frame": 725, "zh": "但留吾心共相隨", "en": "My heart alone remains to walk beside you still,", "mask_bottom_bar": False},
        {"start_frame": 736, "end_frame": 960, "zh": "遙待來世相逢辰", "en": "Awaiting from afar the hour we meet in a life to come.", "mask_bottom_bar": False},
        {
            "start_frame": 1066,
            "end_frame": 1190,
            "zh": "殷劍平遵照應奉仁遺言繼任天玄門掌門",
            "en": "Honoring Ying Fengren's dying wish, Yin Jianping succeeded him\nas Leader of the Tianxuan Sect.",
            "mask_bottom_bar": False,
        },
        {
            "start_frame": 1201,
            "end_frame": 1325,
            "zh": "若干年後，便迎娶師妹應靈華為妻",
            "en": "Some years later, he took his junior sister Ying Linghua as his wife.",
            "mask_bottom_bar": False,
        },
        {
            "start_frame": 1336,
            "end_frame": 1460,
            "zh": "自此他潛心鑽研御劍心法，",
            "en": "From then on, he devoted himself to mastering the inner sword arts,",
            "mask_bottom_bar": False,
        },
        {
            "start_frame": 1471,
            "end_frame": 1595,
            "zh": "去蕪存菁、革舊創新，",
            "en": "refining the finest essence of the old and forging new paths,",
            "mask_bottom_bar": False,
        },
        {
            "start_frame": 1606,
            "end_frame": 1725,
            "zh": "成為留名青史的一代宗師。",
            "en": "becoming a grandmaster whose name endured in the annals of history.",
            "mask_bottom_bar": False,
        },
        {
            "start_frame": 1741,
            "end_frame": 1850,
            "zh": "然而應該什麼都不缺了的他",
            "en": "Yet though he seemed to want for nothing,",
            "mask_bottom_bar": False,
        },
        {
            "start_frame": 1861,
            "end_frame": 2010,
            "zh": "眉宇之間卻總是有著失落了什麼般的空虛",
            "en": "a quiet emptiness lingered ever between his brows,\nas though something irreplaceable had been lost.",
            "mask_bottom_bar": False,
        },
    ],
    "Movie_11.mov": [
        {"start_frame": 31, "end_frame": 95, "zh": "因為統領韋勝的保薦之故，", "en": "Through Commander Wei Sheng's recommendation,", "mask_bottom_bar": False},
        {"start_frame": 106, "end_frame": 155, "zh": "上官遠再次回到禁軍任職。", "en": "Shangguan Yuan returned to service in the Imperial Guard.", "mask_bottom_bar": False},
        {"start_frame": 166, "end_frame": 215, "zh": "如今已高昇為一等武官的他", "en": "Now promoted to a First-Rank military officer,", "mask_bottom_bar": False},
        {"start_frame": 226, "end_frame": 290, "zh": "好酒與大嗓門的習慣依舊，", "en": "he remains as fond of strong wine and booming laughter as ever,", "mask_bottom_bar": False},
        {"start_frame": 301, "end_frame": 365, "zh": "閒暇時總盼著殷劍平能來京城一聚。", "en": "always hoping Yin Jianping might visit the Imperial Capital for a reunion.", "mask_bottom_bar": False},
        {"start_frame": 376, "end_frame": 425, "zh": "得免罪責的紫楓回到了崑崙天宮，", "en": "Pardoned of her transgression, Zifeng returned to the Celestial Palace of Kunlun.", "mask_bottom_bar": False},
        {"start_frame": 436, "end_frame": 500, "zh": "服侍西王母的職務依舊，", "en": "Her duties attending the Queen Mother of the West went on unchanged,", "mask_bottom_bar": False},
        {"start_frame": 511, "end_frame": 575, "zh": "只是她休憩之時經常倚欄凝望窗外雲海", "en": "yet in moments of rest she often leans upon the balustrade, gazing out across the sea of clouds.", "mask_bottom_bar": False},
        {"start_frame": 586, "end_frame": 620, "zh": "除了她自己之外，", "en": "Save for herself alone,", "mask_bottom_bar": False},
        {"start_frame": 631, "end_frame": 710, "zh": "沒有人知道她在思念著誰……", "en": "none know for whom her thoughts still linger...", "mask_bottom_bar": False},
        {"start_frame": 721, "end_frame": 785, "zh": "結束在中土的行程後，", "en": "His journey across the Central Plains at an end,", "mask_bottom_bar": False},
        {"start_frame": 796, "end_frame": 860, "zh": "真胤踏上了返國的歸途。", "en": "Zhenyin set out on the voyage back to his homeland.", "mask_bottom_bar": False},
        {"start_frame": 871, "end_frame": 920, "zh": "遙望高野山晨靄中的佛殿飛簷", "en": "Gazing upon the sweeping temple eaves of Mount Koya through the morning mist,", "mask_bottom_bar": False},
        {"start_frame": 931, "end_frame": 995, "zh": "迎著陽光的他心中充滿寧靜與喜悅", "en": "his heart filled with serenity and quiet joy in the rising sun.", "mask_bottom_bar": False},
        {"start_frame": 1006, "end_frame": 1070, "zh": "過去的業障至此總算有所告償……", "en": "The karmic debt of his past had at last been answered...", "mask_bottom_bar": False},
        {"start_frame": 1081, "end_frame": 1130, "zh": "在磐天嶺與兄長相會之後，", "en": "After reuniting with her elder brother atop Pantian Ridge,", "mask_bottom_bar": False},
        {"start_frame": 1141, "end_frame": 1190, "zh": "韓千秀回到了久違的嶺南老家。", "en": "Han Qianxiu returned at last to her family home in Lingnan.", "mask_bottom_bar": False},
        {"start_frame": 1201, "end_frame": 1250, "zh": "見識到刀輪威力的她決心將", "en": "Having witnessed the true might of the blade wheels, she resolved", "mask_bottom_bar": False},
        {"start_frame": 1261, "end_frame": 1310, "zh": "這門武學發揚光大，", "en": "to carry that martial art to greater heights than ever before.", "mask_bottom_bar": False},
        {"start_frame": 1321, "end_frame": 1355, "zh": "在練武場中不時可見", "en": "On the training grounds, one can often spy her figure", "mask_bottom_bar": False},
        {"start_frame": 1366, "end_frame": 1430, "zh": "她教導師弟妹的身影……", "en": "patiently instructing her younger sect siblings...", "mask_bottom_bar": False},
        {"start_frame": 1441, "end_frame": 1490, "zh": "燕明蓉婉拒了封寒月邀她", "en": "Yan Mingrong graciously declined Feng Hanyue's invitation", "mask_bottom_bar": False},
        {"start_frame": 1501, "end_frame": 1550, "zh": "在磐天嶺長住之請，", "en": "to settle permanently atop Pantian Ridge,", "mask_bottom_bar": False},
        {"start_frame": 1561, "end_frame": 1610, "zh": "自作主張的與劍聖武英仲同行", "en": "and took it upon herself to travel alongside the Sword Saint Wu Yingzhong.", "mask_bottom_bar": False},
        {"start_frame": 1621, "end_frame": 1670, "zh": "劍聖雖常為她的精靈古怪", "en": "Though her mischievous wit often left the Sword Saint", "mask_bottom_bar": False},
        {"start_frame": 1681, "end_frame": 1730, "zh": "而哭笑不得，卻也樂於", "en": "half-exasperated and half-amused, he was glad enough", "mask_bottom_bar": False},
        {"start_frame": 1741, "end_frame": 1790, "zh": "與她共遊天下奇觀勝景", "en": "to wander with her among the wonders and scenic peaks of the realm.", "mask_bottom_bar": False},
        {"start_frame": 1801, "end_frame": 1835, "zh": "脫卻血鎖鍊的束縛之後", "en": "Freed at last from the curse of the Blood-Chain,", "mask_bottom_bar": False},
        {"start_frame": 1846, "end_frame": 1880, "zh": "鮮于超回到故里墳前，", "en": "Xianyu Chao returned to his homeland and knelt before the graves,", "mask_bottom_bar": False},
        {"start_frame": 1891, "end_frame": 1925, "zh": "為死於自己劍下的家人", "en": "praying for the peace of the family", "mask_bottom_bar": False},
        {"start_frame": 1936, "end_frame": 1970, "zh": "祈求冥福。", "en": "who had fallen beneath his own blade.", "mask_bottom_bar": False},
        {"start_frame": 1981, "end_frame": 2015, "zh": "一生在殺戮中掙扎的他", "en": "After a lifetime spent struggling amidst bloodshed,", "mask_bottom_bar": False},
        {"start_frame": 2026, "end_frame": 2060, "zh": "終於可以永遠不再提起", "en": "he could lay down forevermore", "mask_bottom_bar": False},
        {"start_frame": 2071, "end_frame": 2105, "zh": "那柄染血的大劍……", "en": "that bloodstained greatsword...", "mask_bottom_bar": False},
        {"start_frame": 2116, "end_frame": 2165, "zh": "與眾人道別後的不淨散人", "en": "After bidding farewell to all, Master Bujing", "mask_bottom_bar": False},
        {"start_frame": 2176, "end_frame": 2210, "zh": "回到終南山飛霞洞，", "en": "returned to Feixia Cavern on Mount Zhongnan,", "mask_bottom_bar": False},
        {"start_frame": 2221, "end_frame": 2270, "zh": "繼續昔日散仙的逍遙日子", "en": "resuming his carefree days as a wandering Daoist recluse.", "mask_bottom_bar": False},
        {"start_frame": 2281, "end_frame": 2315, "zh": "當他偶爾酒興一發時，", "en": "Whenever the mood for wine strikes him,", "mask_bottom_bar": False},
        {"start_frame": 2326, "end_frame": 2360, "zh": "也會舉杯遙祝殷劍平等人", "en": "he raises his cup from afar to toast Yin Jianping and his companions,", "mask_bottom_bar": False},
        {"start_frame": 2371, "end_frame": 2405, "zh": "平安喜樂，", "en": "wishing them peace, joy,", "mask_bottom_bar": False},
        {"start_frame": 2416, "end_frame": 2475, "zh": "子孫滿堂云云……", "en": "and a hall full of children and grandchildren, and so forth...", "mask_bottom_bar": False},
    ],
    "Movie_12.mov": [
        {"start_frame": 31, "end_frame": 155, "zh": "雖然心中的傷痕未癒，", "en": "Though the scars within his heart remained unhealed,", "mask_bottom_bar": False},
        {"start_frame": 166, "end_frame": 320, "zh": "夏侯儀在這場歷險後", "en": "after this perilous journey, Xiahou Yi", "mask_bottom_bar": False},
        {"start_frame": 331, "end_frame": 480, "zh": "重新找到了生命的意義。", "en": "found anew a reason to live.", "mask_bottom_bar": False},
        {"start_frame": 496, "end_frame": 635, "zh": "回到西域故國的他", "en": "Returning to his homeland in the Western Regions,", "mask_bottom_bar": False},
        {"start_frame": 646, "end_frame": 765, "zh": "悄然隱居荒野山林，", "en": "he quietly withdrew into the remote mountains and wilds,", "mask_bottom_bar": False},
        {"start_frame": 781, "end_frame": 945, "zh": "之後再也沒人知道他的下落……", "en": "and from that day forth, none ever knew where he went...", "mask_bottom_bar": False},
    ],
    "Movie_13.mov": [
        {"start_frame": 2431, "end_frame": 2817, "zh": "續", "en": "To Be Continued...", "mask_bottom_bar": False},
    ],
    "Movie_15.mov": [
        {"start_frame": 121, "end_frame": 200, "zh": "冬意漸褪，早春悄至。", "en": "Winter's chill receded, and early spring arrived unannounced.", "mask_bottom_bar": False},
        {"start_frame": 211, "end_frame": 320, "zh": "磐天嶺上乍暖還寒，", "en": "Atop Pantian Ridge, the air hovered between warmth and frost,", "mask_bottom_bar": False},
        {"start_frame": 331, "end_frame": 410, "zh": "但在攬月閣前，", "en": "yet before the Moon-Embracing Pavilion,", "mask_bottom_bar": False},
        {"start_frame": 421, "end_frame": 530, "zh": "群花卻已開始爭豔。", "en": "blossoms were already vying in full bloom.", "mask_bottom_bar": False},
        {"start_frame": 541, "end_frame": 635, "zh": "是日，殷劍平來到磐天嶺上，", "en": "On that day, Yin Jianping ascended Pantian Ridge,", "mask_bottom_bar": False},
        {"start_frame": 646, "end_frame": 755, "zh": "兩人同往攬月閣中，閒論身邊瑣事。", "en": "and the two sat together in the pavilion, speaking softly of small, everyday things.", "mask_bottom_bar": False},
        {"start_frame": 766, "end_frame": 845, "zh": "談笑風生之餘，", "en": "Amidst their easy laughter and conversation,", "mask_bottom_bar": False},
        {"start_frame": 856, "end_frame": 965, "zh": "兩人提及昔日出生入死的惡戰歷險，", "en": "they recalled the desperate battles and perils they had braved side by side,", "mask_bottom_bar": False},
        {"start_frame": 976, "end_frame": 1070, "zh": "只覺如今得能在亭畔共賞花景，", "en": "feeling that to gaze upon the spring flowers together beside the pavilion now", "mask_bottom_bar": False},
        {"start_frame": 1081, "end_frame": 1190, "zh": "實是恍如夢中。", "en": "was truly like a dream.", "mask_bottom_bar": False},
        {"start_frame": 1201, "end_frame": 1275, "zh": "此刻，", "en": "In this moment,", "mask_bottom_bar": False},
        {"start_frame": 1291, "end_frame": 1395, "zh": "兩人只願今後能永遠相依相偎，", "en": "they wished only to remain side by side forevermore,", "mask_bottom_bar": False},
        {"start_frame": 1411, "end_frame": 1530, "zh": "再也不分離……", "en": "never to be parted again...", "mask_bottom_bar": False},
    ],
    "Movie_16.mov": [
        {
            "start_frame": 121,
            "end_frame": 230,
            "zh": "飛花散華舞繽紛／明眸盈笑映千春",
            "en": "Drifting petals scatter in a radiant dance,\nBright eyes brimming with laughter mirror a thousand springs;",
            "mask_bottom_bar": False,
        },
        {
            "start_frame": 231,
            "end_frame": 330,
            "zh": "諸行前塵皆為幻／但倚君側共今生",
            "en": "All mortal trials and bygone dust are but illusion —\nEnough to lean beside you through this life as one.",
            "mask_bottom_bar": False,
        },
        {"start_frame": 3961, "end_frame": 4952, "zh": "續", "en": "To Be Continued...", "mask_bottom_bar": False},
    ],
    "Movie_17.mov": [
        {"start_frame": 565, "end_frame": 615, "zh": "似劍亦非劍", "en": "A sword, and yet not a sword;", "mask_bottom_bar": False},
        {"start_frame": 625, "end_frame": 675, "zh": "至尊惟名窮", "en": "Sovereign only in an empty name.", "mask_bottom_bar": False},
        {"start_frame": 685, "end_frame": 735, "zh": "霜茫映眉間", "en": "A frosty gleam across his brow,", "mask_bottom_bar": False},
        {"start_frame": 745, "end_frame": 820, "zh": "睥睨傲神魔", "en": "Gazing down in scorn on gods and demons alike.", "mask_bottom_bar": False},
        {
            "start_frame": 841,
            "end_frame": 970,
            "zh": "天地劫　神魔至尊傳",
            "en": "TIANDI JIE\nLegend of the Sovereign of Gods and Demons",
            "mask_bottom_bar": False,
        },
        {"start_frame": 2371, "end_frame": 2475, "zh": "• 襄陽城 •", "en": "— City of Xiangyang —", "mask_bottom_bar": False},
    ],
}


def validate_fmv_subtitles_catalog(catalog: Dict[str, List[Dict]] = FMV_SUBTITLES_CATALOG) -> List[str]:
    """Validate frame ordering, non-overlap, non-empty EN text, and zero CJK leakage in EN."""
    issues: List[str] = []
    for mov, cues in catalog.items():
        if not cues:
            issues.append(f"{mov}: empty cue list")
            continue
        prev_end = 0
        for i, cue in enumerate(cues):
            sf = int(cue["start_frame"])
            ef = int(cue["end_frame"])
            en = str(cue.get("en", "")).strip()
            if sf <= 0 or ef < sf:
                issues.append(f"{mov}[{i}]: invalid frame range {sf}..{ef}")
            if sf <= prev_end:
                issues.append(f"{mov}[{i}]: overlaps previous cue (start {sf} <= prev_end {prev_end})")
            if not en:
                issues.append(f"{mov}[{i}]: empty English subtitle")
            if any(0x4E00 <= ord(ch) <= 0x9FFF for ch in en):
                issues.append(f"{mov}[{i}]: CJK leaked into English subtitle: {en!r}")
            prev_end = ef
    return issues


def export_fmv_subtitles_json(out_path: Path) -> Dict:
    """Validate and write `smzz_fmv_subtitles.json` for runtime D3D11Presenter overlay."""
    issues = validate_fmv_subtitles_catalog(FMV_SUBTITLES_CATALOG)
    if issues:
        raise ValueError("FMV subtitle catalog validation failed:\n" + "\n".join(issues))

    payload = {
        "version": 1,
        "fps": 15,
        "movie_count": len(FMV_SUBTITLES_CATALOG),
        "total_cues": sum(len(v) for v in FMV_SUBTITLES_CATALOG.values()),
        "movies": {
            mov: [
                {
                    "start_frame": int(c["start_frame"]),
                    "end_frame": int(c["end_frame"]),
                    "zh": c["zh"],
                    "en": c["en"],
                    "mask_bottom_bar": bool(c.get("mask_bottom_bar", False)),
                }
                for c in cues
            ]
            for mov, cues in FMV_SUBTITLES_CATALOG.items()
        },
    }
    out_path.parent.mkdir(parents=True, exist_ok=True)
    tmp_path = out_path.with_suffix(out_path.suffix + ".tmp")
    tmp_path.write_text(json.dumps(payload, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
    os.replace(tmp_path, out_path)
    return {
        "out_path": str(out_path),
        "movie_count": payload["movie_count"],
        "total_cues": payload["total_cues"],
    }
