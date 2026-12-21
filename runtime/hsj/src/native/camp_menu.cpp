#include "camp_menu.h"

#include "../pixel_math.h"
#include "../runtime_util.h"

#include <windows.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace hsj {
namespace {

constexpr int kViewW = 640;
constexpr int kViewH = 480;

int visible_rows_for_tab(CampTab tab) {
    return (tab == CampTab::Souls || tab == CampTab::Alchemy) ? 7 : 8;
}

constexpr const char* kTabLabels[6] = {
    "Status", "Items", "Five Souls", "Alchemy", "Journal", "Save/Load"
};
constexpr const char* kSoulNames[5] = {
    "Xun", "Lie", "Shen", "Mo", "Hun"
};

bool hit_rect(int x, int y, int rx, int ry, int rw, int rh) {
    return x >= rx && x < rx + rw && y >= ry && y < ry + rh;
}

void fill_rect_16(uint16_t* fb, int fbW, int fbH, int x, int y, int w, int h, uint16_t col) {
    const int x0 = std::max(0, x);
    const int y0 = std::max(0, y);
    const int x1 = std::min(fbW, x + w);
    const int y1 = std::min(fbH, y + h);
    for (int py = y0; py < y1; ++py) {
        uint16_t* row = fb + static_cast<size_t>(py) * static_cast<size_t>(fbW);
        for (int px = x0; px < x1; ++px) {
            row[px] = col;
        }
    }
}

void blend_panel_16(uint16_t* fb, int fbW, int fbH, int x, int y, int w, int h, SurfacePixelFormat fmt, int r8, int g8, int b8) {
    const int x0 = std::max(0, x);
    const int y0 = std::max(0, y);
    const int x1 = std::min(fbW, x + w);
    const int y1 = std::min(fbH, y + h);
    const bool is565 = (fmt == SurfacePixelFormat::Rgb565);
    const int fr = r8 >> 3;
    const int fg = is565 ? (g8 >> 2) : (g8 >> 3);
    const int fbCol = b8 >> 3;
    for (int py = y0; py < y1; ++py) {
        uint16_t* row = fb + static_cast<size_t>(py) * static_cast<size_t>(fbW);
        for (int px = x0; px < x1; ++px) {
            const uint16_t bg = row[px];
            if (is565) {
                const int nr = (((bg >> 11) & 0x1F) + fr * 3) / 4;
                const int ng = (((bg >> 5) & 0x3F) + fg * 3) / 4;
                const int nb = ((bg & 0x1F) + fbCol * 3) / 4;
                row[px] = static_cast<uint16_t>((nr << 11) | (ng << 5) | nb);
            } else {
                const int nr = (((bg >> 10) & 0x1F) + fr * 3) / 4;
                const int ng = (((bg >> 5) & 0x1F) + fg * 3) / 4;
                const int nb = ((bg & 0x1F) + fbCol * 3) / 4;
                row[px] = static_cast<uint16_t>((nr << 10) | (ng << 5) | nb);
            }
        }
    }
}

void draw_border_16(uint16_t* fb, int fbW, int fbH, int x, int y, int w, int h, uint16_t col) {
    if (w <= 0 || h <= 0) return;
    auto put = [&](int px, int py) {
        if (px >= 0 && px < fbW && py >= 0 && py < fbH) {
            fb[static_cast<size_t>(py) * static_cast<size_t>(fbW) + static_cast<size_t>(px)] = col;
        }
    };
    for (int px = x; px < x + w; ++px) {
        put(px, y);
        put(px, y + h - 1);
    }
    for (int py = y; py < y + h; ++py) {
        put(x, py);
        put(x + w - 1, py);
    }
}

void draw_styled_box(
    uint16_t* fb, int fbW, int fbH, SurfacePixelFormat fmt,
    int x, int y, int w, int h, bool selected = false) {
    if (selected) {
        blend_panel_16(fb, fbW, fbH, x, y, w, h, fmt, 74, 42, 20);
        draw_border_16(fb, fbW, fbH, x, y, w, h, pack_rgb16(242, 200, 112, fmt));
    } else {
        blend_panel_16(fb, fbW, fbH, x, y, w, h, fmt, 38, 22, 14);
        draw_border_16(fb, fbW, fbH, x, y, w, h, pack_rgb16(156, 122, 72, fmt));
    }
}

void draw_bar_16(
    uint16_t* fb, int fbW, int fbH, SurfacePixelFormat fmt,
    int x, int y, int w, int h, int32_t cur, int32_t maxVal,
    uint8_t r8, uint8_t g8, uint8_t b8) {
    fill_rect_16(fb, fbW, fbH, x, y, w, h, pack_rgb16(24, 18, 16, fmt));
    draw_border_16(fb, fbW, fbH, x, y, w, h, pack_rgb16(130, 104, 68, fmt));
    if (maxVal > 0 && cur > 0 && w > 2 && h > 2) {
        const int innerW = w - 2;
        const int fillW = std::clamp(static_cast<int>((static_cast<int64_t>(cur) * innerW) / maxVal), 1, innerW);
        fill_rect_16(fb, fbW, fbH, x + 1, y + 1, fillW, h - 2, pack_rgb16(r8, g8, b8, fmt));
    }
}

std::string item_tag_str(const Ail2Item& it) {
    switch (it.category) {
        case 1: return "[WPN]";
        case 2: return "[ARM]";
        case 3: return "[ACC]";
        case 4: return "[KEY]";
        default:
            if (it.is_consumable_heal()) return "[USE]";
            if (it.alchemyCat == 17) return "[ORE]";
            return "[MAT]";
    }
}

std::string item_stat_summary(const Ail2Item& it) {
    std::string out;
    auto add_stat = [&](const char* lbl, int32_t v) {
        if (v == 0) return;
        if (!out.empty()) out += " ";
        char buf[32];
        std::snprintf(buf, sizeof(buf), "%s%+d", lbl, v);
        out += buf;
    };
    if (it.is_equipment()) {
        add_stat("ATK", it.atk);
        add_stat("DEF", it.def);
        add_stat("MAG", it.mag);
        add_stat("SPD", it.spd);
        add_stat("LUK", it.luk);
    } else if (it.is_consumable_heal()) {
        if (it.healHpFlag == 100) out += (it.healPct >= 100) ? "HP+100%" : ("HP+" + std::to_string(std::max(it.healFlat, it.healPct)) + (it.healFlat > 0 ? "" : "%"));
        if (it.healMpFlag == 100) {
            if (!out.empty()) out += " ";
            out += (it.healPct >= 100) ? "MP+100%" : ("MP+" + std::to_string(std::max(it.healFlat, it.healPct)) + (it.healFlat > 0 ? "" : "%"));
        }
    }
    return out;
}

std::string trim_to_width(const VwfFont& font, const std::string& text, int maxW, bool vwf) {
    if (font.measure_text_px(text, vwf, true) <= maxW) return text;
    std::string s = text;
    while (s.size() > 3u && font.measure_text_px(s + "...", vwf, true) > maxW) {
        s.pop_back();
    }
    return s + "...";
}

bool has_non_ascii_bytes(const std::string& s) {
    return std::any_of(s.begin(), s.end(), [](unsigned char c) { return c >= 0x80u; });
}

std::string friendly_save_location_label(const std::string& rawStem, uint32_t chapterId) {
    const std::string st = lower_ascii(normalize_map_stem(rawStem));
    if (st == "mp0309") return "Tianxuan Chamber";
    if (st == "mp0302") return "Tianxuan Courtyard";
    if (st == "mp0301") return "Qingyun Hall";
    if (st == "mp0303") return "Wuxin Cave";
    if (st == "mp0305") return "Wuxin Inner Array";
    if (st == "mp0101") return "Changping Town";
    if (st == "mp0102") return "Changping Woods";
    if (st == "mp0103") return "Puyang Dock";
    if (!st.empty()) {
        std::string up = st;
        for (char& c : up) {
            if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
        }
        return "Ch." + std::to_string(std::max<uint32_t>(1u, chapterId)) + " - " + up;
    }
    return "Chapter " + std::to_string(std::max<uint32_t>(1u, chapterId));
}

} // namespace

std::vector<std::string> CampMenu::wrap_text_vwf(
    const VwfFont& font,
    const std::string& text,
    int maxWidthPx,
    bool vwfEnabled) {
    std::vector<std::string> lines;
    if (text.empty()) return lines;
    std::istringstream iss(text);
    std::string word;
    std::string cur;
    while (iss >> word) {
        const std::string cand = cur.empty() ? word : (cur + " " + word);
        if (!cur.empty() && font.measure_text_px(cand, vwfEnabled, true) > maxWidthPx) {
            lines.push_back(cur);
            cur = word;
        } else {
            cur = cand;
        }
    }
    if (!cur.empty()) lines.push_back(cur);
    return lines;
}

bool CampMenu::load_sprites(const Vfs& vfs, const BucketBManifest* hdManifest, SurfacePixelFormat fmt) {
    // Bucket-B 4x HD eligible sprites (pass hdManifest)
    const bool okBg = m_men0001.load_from_vfs(vfs, "menus/men_0001.SF2", "menusdir.DAT", fmt, hdManifest);
    m_men9003.load_from_vfs(vfs, "menus/men_9003.SF2", "menusdir.DAT", fmt, hdManifest);
    m_men9304.load_from_vfs(vfs, "menus/men_9304.SF2", "menusdir.DAT", fmt, hdManifest);
    for (int i = 0; i < 6; ++i) {
        char p[32];
        std::snprintf(p, sizeof(p), "Sys.DAT::%d-2.SF2", i + 1);
        m_portraitsBust[static_cast<size_t>(i)].load_from_vfs(vfs, p, "Sys/Sys.DAT", fmt, hdManifest);
    }

    // Bucket-C 1x sharp-pixel UI sprites (NEVER upscaled: hdManifest = nullptr)
    for (int i = 0; i < 5; ++i) {
        char p[32];
        std::snprintf(p, sizeof(p), "menus/men_6b0%d.SF2", i + 1);
        m_soulOrbs[static_cast<size_t>(i)].load_from_vfs(vfs, p, "menusdir.DAT", fmt, nullptr);
    }
    m_men9305.load_from_vfs(vfs, "menus/men_9305.SF2", "menusdir.DAT", fmt, nullptr);
    m_fyesno.load_from_vfs(vfs, "Sys.DAT::F-YESNO.SF2", "Sys/Sys.DAT", fmt, nullptr);
    return okBg;
}

bool CampMenu::init(const Vfs& vfs, const BucketBManifest* hdManifest, SurfacePixelFormat fmt) {
    shutdown();
    m_fmt = fmt;
    m_gameRoot = vfs.game_root();
    m_initialized = load_sprites(vfs, hdManifest, fmt);
    return m_initialized;
}

void CampMenu::reload_localized_assets(const Vfs& vfs, const BucketBManifest* hdManifest) {
    if (!m_initialized) return;
    load_sprites(vfs, hdManifest, m_fmt);
}

void CampMenu::shutdown() {
    m_open = false;
    m_standaloneShop = false;
    m_standaloneAlchemy = false;
    m_returnToTitle = false;
    m_pendingLoadRelPath.clear();
    m_saveSlots.clear();
    m_initialized = false;
}

void CampMenu::refresh_save_slots(const Vfs& vfs, const GameTables& tables) {
    refresh_save_slots_from_disk(vfs.game_root(), tables);
}

void CampMenu::refresh_save_slots_from_disk(const std::string& gameRoot, const GameTables& tables) {
    m_saveSlots.clear();
    namespace fs = std::filesystem;
    const fs::path rootP(utf8_to_wstring(gameRoot));
    for (int i = 1; i <= 10; ++i) {
        char rel[64];
        std::snprintf(rel, sizeof(rel), "Save/Save%02d.TSF", i);
        wchar_t fnameW[32];
        std::swprintf(fnameW, std::size(fnameW), L"Save%02d.TSF", i);
        const fs::path diskPath = rootP / L"Multimedia" / L"Save" / fnameW;

        SaveSlotPreview sp{};
        sp.slot = i;
        sp.relPath = rel;

        std::ifstream ifs(diskPath, std::ios::binary | std::ios::ate);
        if (ifs) {
            const std::streamoff sz = ifs.tellg();
            if (sz >= static_cast<std::streamoff>(kTsfMinSize)) {
                std::vector<uint8_t> bytes(static_cast<size_t>(sz));
                ifs.seekg(0, std::ios::beg);
                if (ifs.read(reinterpret_cast<char*>(bytes.data()), sz)) {
                    CampaignState probe;
                    if (probe.load_from_bytes(bytes)) {
                        sp.exists = true;
                        std::string loc = probe.title_utf8();
                        if (loc.empty() || has_non_ascii_bytes(loc)) {
                            loc = friendly_save_location_label(probe.initial_map_stem(), probe.header_ints()[0]);
                        }
                        TsfPartySlot leader{};
                        std::string leaderName = "Party";
                        int lv = 1;
                        if (probe.read_party_slot(1, leader)) {
                            leaderName = tables.actor_display_name(leader.charId, leader.nameUtf8);
                            lv = leader.level;
                        }
                        char buf[128];
                        std::snprintf(buf, sizeof(buf), "Slot %02d - %s (Lv.%d, %dG)", i,
                                      loc.empty() ? leaderName.c_str() : loc.c_str(), lv, probe.money());
                        sp.label = buf;
                    }
                }
            }
        }
        if (!sp.exists) {
            char buf[64];
            std::snprintf(buf, sizeof(buf), "Slot %02d - Empty", i);
            sp.label = buf;
        }
        m_saveSlots.push_back(std::move(sp));
    }
}

void CampMenu::open(CampTab initialTab, CampaignState& campaign, const GameTables& tables) {
    m_open = true;
    m_standaloneShop = false;
    m_standaloneAlchemy = false;
    m_returnToTitle = false;
    m_pendingLoadRelPath.clear();
    m_confirmPromptOpen = false;
    m_confirmChoice = 0;
    m_confirmAction = 0;
    m_alchemySlotA = 0;
    m_alchemySlotB = 0;
    m_feedbackMsg.clear();
    m_feedbackTimer = 0;
    switch_tab(initialTab == CampTab::Shop ? CampTab::Status : initialTab, campaign, tables);
}

void CampMenu::open_alchemy(CampaignState& campaign, const GameTables& tables) {
    open(CampTab::Alchemy, campaign, tables);
    m_standaloneAlchemy = true;
}

void CampMenu::open_shop(uint32_t shopId, CampaignState& campaign, const GameTables& tables) {
    m_open = true;
    m_standaloneShop = true;
    m_standaloneAlchemy = false;
    m_returnToTitle = false;
    m_pendingLoadRelPath.clear();
    m_confirmPromptOpen = false;
    m_shopId = shopId;
    m_shopSellMode = false;
    m_feedbackMsg.clear();
    m_feedbackTimer = 0;
    switch_tab(CampTab::Shop, campaign, tables);
}

void CampMenu::close() {
    m_open = false;
    m_standaloneShop = false;
    m_standaloneAlchemy = false;
    m_confirmPromptOpen = false;
}

std::string CampMenu::consume_load_save_request() {
    std::string out = m_pendingLoadRelPath;
    m_pendingLoadRelPath.clear();
    return out;
}

void CampMenu::switch_tab(CampTab tab, CampaignState& campaign, const GameTables& tables) {
    m_tab = tab;
    m_listCursor = 0;
    m_listScroll = 0;
    m_confirmPromptOpen = false;
    if (tab == CampTab::SaveLoad) {
        refresh_save_slots_from_disk(m_gameRoot, tables);
    }
    clamp_selection_for_tab(campaign, tables);
}

void CampMenu::set_feedback(const std::string& msg) {
    m_feedbackMsg = msg;
    m_feedbackTimer = 90;
}

void CampMenu::step_tick_25hz() {
    if (!m_open) return;
    ++m_animTick;
    if (m_feedbackTimer > 0) {
        --m_feedbackTimer;
        if (m_feedbackTimer == 0) m_feedbackMsg.clear();
    }
}

int CampMenu::selected_party_slot_index(const CampaignState& campaign) const {
    const auto active = campaign.active_party_slot_indices();
    if (active.empty()) return 1;
    const int idx = std::clamp(m_partyCursor, 0, static_cast<int>(active.size()) - 1);
    return active[static_cast<size_t>(idx)];
}

std::vector<CampMenu::ListRow> CampMenu::build_item_rows(const CampaignState& campaign, const GameTables& tables) const {
    std::vector<ListRow> rows;
    for (const auto& kv : campaign.owned_items()) {
        const Ail2Item* it = tables.find_item(kv.first);
        if (!it || it->name.empty()) continue;
        ListRow row{};
        row.id = kv.first;
        row.qty = kv.second;
        row.price = static_cast<uint32_t>(std::max(0, it->price));
        row.tag = item_tag_str(*it);
        row.title = it->name;
        row.rightText = "x" + std::to_string(kv.second);
        const std::string statS = item_stat_summary(*it);
        if (!statS.empty()) {
            row.rightText = statS + " " + row.rightText;
        }
        row.desc = it->desc;
        rows.push_back(std::move(row));
    }
    return rows;
}

std::vector<CampMenu::ListRow> CampMenu::build_skill_rows(const TsfPartySlot& slot, const GameTables& tables) const {
    std::vector<ListRow> rows;
    for (uint32_t tid : slot.learnedTechs) {
        const FirttechSkill* sk = tables.find_skill(tid);
        if (!sk || sk->name.empty()) continue;
        ListRow row{};
        row.id = tid;
        row.tag = (sk->category == 2) ? "[MAG]" : "[ART]";
        row.title = sk->name;
        row.rightText = "MP " + std::to_string(sk->mpCost);
        row.desc = sk->desc;
        rows.push_back(std::move(row));
    }
    return rows;
}

std::vector<CampMenu::ListRow> CampMenu::build_shop_rows(const CampaignState& campaign, const GameTables& tables) const {
    std::vector<ListRow> rows;
    if (m_shopSellMode) {
        for (const auto& kv : campaign.owned_items()) {
            const Ail2Item* it = tables.find_item(kv.first);
            if (!it || it->name.empty() || it->price <= 0) continue;
            const uint32_t sellPrice = static_cast<uint32_t>(std::max(1, it->price / 2));
            ListRow row{};
            row.id = kv.first;
            row.qty = kv.second;
            row.price = sellPrice;
            row.tag = item_tag_str(*it);
            row.title = it->name;
            row.rightText = std::to_string(sellPrice) + "G  (x" + std::to_string(kv.second) + ")";
            row.desc = it->desc;
            rows.push_back(std::move(row));
        }
        return rows;
    }

    const ShopitemEntry* shop = tables.find_shop(m_shopId);
    if (!shop) return rows;
    for (size_t i = 0; i < shop->itemIds.size(); ++i) {
        const uint32_t iid = shop->itemIds[i];
        const Ail2Item* it = tables.find_item(iid);
        if (!it || it->name.empty()) continue;
        const uint32_t price = (i < shop->prices.size() && shop->prices[i] > 0u)
                                   ? shop->prices[i]
                                   : static_cast<uint32_t>(std::max(1, it->price));
        const int32_t owned = campaign.item_count(iid);
        ListRow row{};
        row.id = iid;
        row.qty = owned;
        row.price = price;
        row.tag = item_tag_str(*it);
        row.title = it->name;
        row.rightText = std::to_string(price) + "G  [Own:" + std::to_string(owned) + "]";
        row.desc = it->desc;
        row.enabled = (campaign.money() >= static_cast<int32_t>(price));
        rows.push_back(std::move(row));
    }
    return rows;
}

void CampMenu::clamp_selection_for_tab(const CampaignState& campaign, const GameTables& tables) {
    const auto active = campaign.active_party_slot_indices();
    if (!active.empty()) {
        m_partyCursor = std::clamp(m_partyCursor, 0, static_cast<int>(active.size()) - 1);
    } else {
        m_partyCursor = 0;
    }

    int count = 0;
    if (m_tab == CampTab::Items || m_tab == CampTab::Alchemy) {
        count = static_cast<int>(build_item_rows(campaign, tables).size());
    } else if (m_tab == CampTab::Souls) {
        TsfPartySlot slot{};
        if (campaign.read_party_slot(selected_party_slot_index(campaign), slot)) {
            count = static_cast<int>(build_skill_rows(slot, tables).size());
        }
    } else if (m_tab == CampTab::Shop) {
        count = static_cast<int>(build_shop_rows(campaign, tables).size());
    } else if (m_tab == CampTab::SaveLoad) {
        m_saveCursor = std::clamp(m_saveCursor, 0, 9);
        return;
    }

    if (count <= 0) {
        m_listCursor = 0;
        m_listScroll = 0;
        return;
    }
    const int visRows = visible_rows_for_tab(m_tab);
    m_listCursor = std::clamp(m_listCursor, 0, count - 1);
    if (m_listCursor < m_listScroll) m_listScroll = m_listCursor;
    if (m_listCursor >= m_listScroll + visRows) {
        m_listScroll = m_listCursor - visRows + 1;
    }
}

void CampMenu::execute_confirm(CampaignState& campaign, const GameTables& tables) {
    const int slotIdx = selected_party_slot_index(campaign);
    TsfPartySlot slot{};
    campaign.read_party_slot(slotIdx, slot);

    if (m_tab == CampTab::Items) {
        const auto rows = build_item_rows(campaign, tables);
        if (m_listCursor < 0 || static_cast<size_t>(m_listCursor) >= rows.size()) return;
        const uint32_t iid = rows[static_cast<size_t>(m_listCursor)].id;
        const Ail2Item* it = tables.find_item(iid);
        if (!it) return;
        if (it->is_equipment()) {
            if (campaign.equip_item(slotIdx, iid, tables)) {
                set_feedback("Equipped " + it->name + ".");
            } else {
                set_feedback("Cannot equip " + it->name + ".");
            }
        } else if (it->is_consumable_heal()) {
            if (campaign.use_consumable_on_party(iid, slotIdx, tables)) {
                set_feedback("Used " + it->name + ".");
            } else {
                set_feedback("HP and MP are already full.");
            }
        } else {
            set_feedback(it->name + " cannot be used here.");
        }
        clamp_selection_for_tab(campaign, tables);
        return;
    }

    if (m_tab == CampTab::Souls) {
        if (m_soulsFocus == 0) {
            std::vector<uint32_t> unlocked;
            if (campaign.allocate_soul_point(slotIdx, m_soulCursor, &tables, &unlocked)) {
                std::string msg = std::string(kSoulNames[m_soulCursor]) + " Soul +1";
                if (!unlocked.empty()) {
                    if (const FirttechSkill* sk = tables.find_skill(unlocked[0])) {
                        msg += " -> Learned " + sk->name + "!";
                    }
                }
                set_feedback(msg);
            } else {
                set_feedback("No Soul Points available.");
            }
            clamp_selection_for_tab(campaign, tables);
        }
        return;
    }

    if (m_tab == CampTab::Alchemy) {
        const auto rows = build_item_rows(campaign, tables);
        if (m_alchemySlotA != 0u && m_alchemySlotB != 0u) {
            const uint32_t outId = tables.resolve_alchemy(m_alchemySlotA, m_alchemySlotB);
            if (outId > 0u) {
                const bool sameItem = (m_alchemySlotA == m_alchemySlotB);
                const bool hasInputs = sameItem
                    ? (campaign.item_count(m_alchemySlotA) >= 2)
                    : (campaign.item_count(m_alchemySlotA) >= 1 && campaign.item_count(m_alchemySlotB) >= 1);
                if (hasInputs) {
                    campaign.add_item(m_alchemySlotA, -1);
                    campaign.add_item(m_alchemySlotB, -1);
                    campaign.add_item(outId, 1);
                    const Ail2Item* outItem = tables.find_item(outId);
                    set_feedback("Synthesized " + (outItem ? outItem->name : std::to_string(outId)) + "!");
                    m_alchemySlotA = 0;
                    m_alchemySlotB = 0;
                    clamp_selection_for_tab(campaign, tables);
                    return;
                }
            }
            set_feedback("Invalid alchemy combination.");
            return;
        }
        if (m_listCursor < 0 || static_cast<size_t>(m_listCursor) >= rows.size()) return;
        const uint32_t picked = rows[static_cast<size_t>(m_listCursor)].id;
        if (m_alchemySlotA == 0u) {
            m_alchemySlotA = picked;
        } else if (m_alchemySlotB == 0u) {
            if (picked == m_alchemySlotA && campaign.item_count(picked) < 2) {
                set_feedback("Need 2x of this item to combine with itself.");
                return;
            }
            m_alchemySlotB = picked;
        }
        return;
    }

    if (m_tab == CampTab::Shop) {
        const auto rows = build_shop_rows(campaign, tables);
        if (m_listCursor < 0 || static_cast<size_t>(m_listCursor) >= rows.size()) return;
        const auto& row = rows[static_cast<size_t>(m_listCursor)];
        if (m_shopSellMode) {
            if (campaign.item_count(row.id) > 0) {
                campaign.add_item(row.id, -1);
                campaign.add_money(static_cast<int32_t>(row.price));
                set_feedback("Sold " + row.title + " for " + std::to_string(row.price) + "G.");
            }
        } else {
            if (campaign.money() >= static_cast<int32_t>(row.price)) {
                campaign.add_money(-static_cast<int32_t>(row.price));
                campaign.add_item(row.id, 1);
                set_feedback("Bought " + row.title + ".");
            } else {
                set_feedback("Insufficient funds.");
            }
        }
        clamp_selection_for_tab(campaign, tables);
        return;
    }

    if (m_tab == CampTab::Journal) {
        if (m_journalCursor == 0) {
            switch_tab(CampTab::SaveLoad, campaign, tables);
        } else if (m_journalCursor == 1) {
            m_confirmPromptOpen = true;
            m_confirmChoice = 0;
            m_confirmAction = 3; // Return to title
        } else {
            close();
        }
        return;
    }

    if (m_tab == CampTab::SaveLoad) {
        if (m_saveCursor < 0 || static_cast<size_t>(m_saveCursor) >= m_saveSlots.size()) return;
        const auto& sp = m_saveSlots[static_cast<size_t>(m_saveCursor)];
        if (m_saveWriteMode) {
            if (sp.exists && !m_confirmPromptOpen) {
                m_confirmPromptOpen = true;
                m_confirmChoice = 0;
                m_confirmAction = 1;
                return;
            }
            std::string titleLabel = friendly_save_location_label(campaign.initial_map_stem(), campaign.header_ints()[0]);
            if (campaign.save_to_disk(m_gameRoot, sp.slot, titleLabel)) {
                refresh_save_slots_from_disk(m_gameRoot, tables);
                set_feedback("Saved to Slot " + std::to_string(sp.slot) + ".");
            } else {
                set_feedback("Failed to save game.");
            }
        } else {
            if (!sp.exists) {
                set_feedback("Empty save slot.");
                return;
            }
            if (!m_confirmPromptOpen) {
                m_confirmPromptOpen = true;
                m_confirmChoice = 0;
                m_confirmAction = 2;
                return;
            }
            m_pendingLoadRelPath = sp.relPath;
            close();
        }
    }
}

void CampMenu::render(
    uint16_t* fb16,
    int fbW,
    int fbH,
    SurfacePixelFormat fmt,
    const VwfFont& font,
    const CampaignState& campaign,
    const GameTables& tables,
    bool vwfEnabled,
    bool hdEnabled,
    std::vector<HdQuadDraw>* outHdQuads) {
    if (!m_open || !fb16 || fbW < kViewW || fbH < kViewH) return;

    std::fill(fb16, fb16 + static_cast<size_t>(fbW) * static_cast<size_t>(fbH), 0u);

    // 1. Bucket-B 4x backdrop matching active mode
    Sf2Sprite* bgSprite = &m_men0001;
    if (m_tab == CampTab::Shop || m_tab == CampTab::Alchemy) {
        if (m_men9003.frame_count() > 0u) bgSprite = &m_men9003;
    } else if (m_tab == CampTab::SaveLoad) {
        if (m_men9304.frame_count() > 0u) bgSprite = &m_men9304;
    }
    bgSprite->blit_to_fb(0u, 0, 0, fb16, fbW, fbH, fmt, 32, hdEnabled, outHdQuads);

    const auto colTitle = std::array<uint8_t, 3>{248, 224, 152};
    const auto colBody = std::array<uint8_t, 3>{240, 232, 212};
    const auto colMuted = std::array<uint8_t, 3>{184, 174, 152};
    const auto colAccent = std::array<uint8_t, 3>{156, 228, 172};

    // 2. Top Navigation / Header Bar (strictly 1x UI occluding backdrop)
    if (m_standaloneShop) {
        draw_styled_box(fb16, fbW, fbH, fmt, 16, 12, 608, 34, false);
        if (font.is_loaded()) {
            char hdr[96];
            std::snprintf(hdr, sizeof(hdr), "MERCHANT SHOP #%u", m_shopId);
            font.draw_text(fb16, fbW, fbH, fmt, 28, 19, hdr, vwfEnabled, true, colTitle[0], colTitle[1], colTitle[2], true);

            const bool buySel = !m_shopSellMode;
            draw_styled_box(fb16, fbW, fbH, fmt, 270, 16, 76, 26, buySel);
            draw_styled_box(fb16, fbW, fbH, fmt, 354, 16, 76, 26, !buySel);
            font.draw_text(fb16, fbW, fbH, fmt, 290, 20, "Buy", vwfEnabled, true, colBody[0], colBody[1], colBody[2], true);
            font.draw_text(fb16, fbW, fbH, fmt, 374, 20, "Sell", vwfEnabled, true, colBody[0], colBody[1], colBody[2], true);

            char goldBuf[48];
            std::snprintf(goldBuf, sizeof(goldBuf), "%d G", campaign.money());
            font.draw_text(fb16, fbW, fbH, fmt, 505, 19, goldBuf, vwfEnabled, true, colTitle[0], colTitle[1], colTitle[2], true);
        }
    } else if (m_standaloneAlchemy) {
        draw_styled_box(fb16, fbW, fbH, fmt, 16, 12, 608, 34, false);
        if (font.is_loaded()) {
            font.draw_text(fb16, fbW, fbH, fmt, 28, 19, "ALCHEMY FURNACE", vwfEnabled, true, colTitle[0], colTitle[1], colTitle[2], true);
        }
    } else {
        draw_styled_box(fb16, fbW, fbH, fmt, 14, 10, 612, 34, false);
        for (int t = 0; t < 6; ++t) {
            const int tx = 20 + t * 100;
            const bool active = (static_cast<int>(m_tab) == t);
            draw_styled_box(fb16, fbW, fbH, fmt, tx, 14, 94, 26, active);
            if (font.is_loaded()) {
                const auto& c = active ? colTitle : colBody;
                font.draw_text(fb16, fbW, fbH, fmt, tx + 8, 17, kTabLabels[t], vwfEnabled, true, c[0], c[1], c[2], true);
            }
        }
    }

    const int slotIdx = selected_party_slot_index(campaign);
    TsfPartySlot activeSlot{};
    campaign.read_party_slot(slotIdx, activeSlot);
    const std::string actorName = tables.actor_display_name(activeSlot.charId, activeSlot.nameUtf8);

    // 3. Active Tab Content (all 1x UI panels drawn after backdrop, Bucket-B portrait drawn when applicable)
    if (m_tab == CampTab::Status) {
        const auto activeIndices = campaign.active_party_slot_indices();
        draw_styled_box(fb16, fbW, fbH, fmt, 16, 50, 260, 28, false);
        if (font.is_loaded()) {
            char selBuf[96];
            std::snprintf(selBuf, sizeof(selBuf), "< %s (%d/%d) >",
                          actorName.c_str(), m_partyCursor + 1, std::max(1, static_cast<int>(activeIndices.size())));
            font.draw_text(fb16, fbW, fbH, fmt, 24, 54, trim_to_width(font, selBuf, 244, vwfEnabled),
                           vwfEnabled, true, colTitle[0], colTitle[1], colTitle[2], true);
        }
        for (size_t i = 0; i < activeIndices.size() && i < 8u; ++i) {
            const int px = 284 + static_cast<int>(i) * 42;
            const bool sel = (static_cast<int>(i) == m_partyCursor);
            draw_styled_box(fb16, fbW, fbH, fmt, px, 50, 38, 28, sel);
            if (font.is_loaded()) {
                char nb[16];
                std::snprintf(nb, sizeof(nb), "P%zu", i + 1);
                font.draw_text(fb16, fbW, fbH, fmt, px + 8, 54, nb, vwfEnabled, true,
                               sel ? colTitle[0] : colBody[0], sel ? colTitle[1] : colBody[1], sel ? colTitle[2] : colBody[2], true);
            }
        }

        // Portrait box (left) with Bucket-B 4x Sys.DAT character bust clipped cleanly above stats
        draw_styled_box(fb16, fbW, fbH, fmt, 16, 86, 194, 344, false);
        const int portraitIdx = std::clamp(activeSlot.charId, 0, 5);
        Sf2Sprite& port = m_portraitsBust[static_cast<size_t>(portraitIdx)];
        if (port.frame_count() > 0u) {
            const Sf2DecodedFrame* pf = port.get_frame(0u);
            const int pw = pf ? pf->pixelW : port.canvas_width();
            const int ph = pf ? pf->pixelH : port.canvas_height();
            const int dstX = 16 + std::max(4, (194 - pw) / 2);
            const int dstY = std::max(90, 294 - ph);
            port.blit_to_fb(0u, dstX, dstY, fb16, fbW, fbH, fmt, 32, hdEnabled, outHdQuads);
        }
        // Solid info card inside portrait panel so MEN_0001 backdrop calligraphy never bleeds behind text
        fill_rect_16(fb16, fbW, fbH, 20, 274, 186, 152, pack_rgb16(30, 18, 12, fmt));
        draw_border_16(fb16, fbW, fbH, 20, 274, 186, 152, pack_rgb16(156, 122, 72, fmt));

        // Stats box (right)
        draw_styled_box(fb16, fbW, fbH, fmt, 218, 86, 406, 344, false);
        if (font.is_loaded()) {
            const EffectiveActorStats eff = campaign.effective_stats(activeSlot, &tables);
            const uint32_t nextXp = tables.xp_for_level(activeSlot.level + 1);
            char line[128];

            font.draw_text(fb16, fbW, fbH, fmt, 28, 282, trim_to_width(font, actorName, 170, vwfEnabled),
                           vwfEnabled, true, colTitle[0], colTitle[1], colTitle[2], true);
            std::snprintf(line, sizeof(line), "Level %d", activeSlot.level);
            font.draw_text(fb16, fbW, fbH, fmt, 28, 306, line, vwfEnabled, true, colBody[0], colBody[1], colBody[2], true);
            std::snprintf(line, sizeof(line), "XP: %d / %u", activeSlot.xp, nextXp);
            font.draw_text(fb16, fbW, fbH, fmt, 28, 330, trim_to_width(font, line, 170, vwfEnabled),
                           vwfEnabled, true, colMuted[0], colMuted[1], colMuted[2], true);
            std::snprintf(line, sizeof(line), "Soul Pts: %d", activeSlot.soulPoints);
            font.draw_text(fb16, fbW, fbH, fmt, 28, 356, line, vwfEnabled, true, colAccent[0], colAccent[1], colAccent[2], true);
            std::snprintf(line, sizeof(line), "Copper: %d G", campaign.money());
            font.draw_text(fb16, fbW, fbH, fmt, 28, 384, line, vwfEnabled, true, colTitle[0], colTitle[1], colTitle[2], true);

            // HP / MP Bars
            std::snprintf(line, sizeof(line), "HP  %d / %d", activeSlot.hp, activeSlot.maxHp);
            font.draw_text(fb16, fbW, fbH, fmt, 234, 98, line, vwfEnabled, true, colBody[0], colBody[1], colBody[2], true);
            draw_bar_16(fb16, fbW, fbH, fmt, 234, 120, 170, 12, activeSlot.hp, activeSlot.maxHp, 200, 64, 58);

            std::snprintf(line, sizeof(line), "MP  %d / %d", activeSlot.mp, activeSlot.maxMp);
            font.draw_text(fb16, fbW, fbH, fmt, 430, 98, line, vwfEnabled, true, colBody[0], colBody[1], colBody[2], true);
            draw_bar_16(fb16, fbW, fbH, fmt, 430, 120, 170, 12, activeSlot.mp, activeSlot.maxMp, 58, 126, 212);

            // Combat Attributes
            std::snprintf(line, sizeof(line), "ATK: %d (%+d)", eff.atk, eff.atk - activeSlot.atk);
            font.draw_text(fb16, fbW, fbH, fmt, 234, 150, line, vwfEnabled, true, colBody[0], colBody[1], colBody[2], true);
            std::snprintf(line, sizeof(line), "DEF: %d (%+d)", eff.def, eff.def - activeSlot.def);
            font.draw_text(fb16, fbW, fbH, fmt, 234, 176, line, vwfEnabled, true, colBody[0], colBody[1], colBody[2], true);
            std::snprintf(line, sizeof(line), "MAG: %d (%+d)", eff.mag, eff.mag - activeSlot.mag);
            font.draw_text(fb16, fbW, fbH, fmt, 234, 202, line, vwfEnabled, true, colBody[0], colBody[1], colBody[2], true);
            std::snprintf(line, sizeof(line), "SPD: %d (%+d)", eff.spd, eff.spd - activeSlot.spd);
            font.draw_text(fb16, fbW, fbH, fmt, 430, 150, line, vwfEnabled, true, colBody[0], colBody[1], colBody[2], true);
            std::snprintf(line, sizeof(line), "LUK: %d (%+d)", eff.luk, eff.luk - activeSlot.luk);
            font.draw_text(fb16, fbW, fbH, fmt, 430, 176, line, vwfEnabled, true, colBody[0], colBody[1], colBody[2], true);

            // Five Souls summary
            std::snprintf(line, sizeof(line), "Souls  Xun:%d  Lie:%d  Shen:%d  Mo:%d  Hun:%d",
                          activeSlot.souls[0], activeSlot.souls[1], activeSlot.souls[2],
                          activeSlot.souls[3], activeSlot.souls[4]);
            font.draw_text(fb16, fbW, fbH, fmt, 234, 240, line, vwfEnabled, true, colAccent[0], colAccent[1], colAccent[2], true);

            // Equipment slots
            font.draw_text(fb16, fbW, fbH, fmt, 234, 276, "EQUIPMENT", vwfEnabled, true, colTitle[0], colTitle[1], colTitle[2], true);
            const char* eqLabels[3] = {"Weapon   ", "Armor    ", "Accessory"};
            for (int e = 0; e < 3; ++e) {
                const int32_t eid = activeSlot.equippedItems[static_cast<size_t>(e)];
                const Ail2Item* eqIt = (eid > 0) ? tables.find_item(static_cast<uint32_t>(eid)) : nullptr;
                std::snprintf(line, sizeof(line), "%s: %s", eqLabels[e], (eqIt && !eqIt->name.empty()) ? eqIt->name.c_str() : "(None)");
                font.draw_text(fb16, fbW, fbH, fmt, 234, 304 + e * 26, line, vwfEnabled, true, colBody[0], colBody[1], colBody[2], true);
            }
        }
    } else if (m_tab == CampTab::Items) {
        const auto rows = build_item_rows(campaign, tables);
        draw_styled_box(fb16, fbW, fbH, fmt, 16, 52, 398, 260, false);
        draw_styled_box(fb16, fbW, fbH, fmt, 422, 52, 202, 260, false);
        draw_styled_box(fb16, fbW, fbH, fmt, 16, 320, 608, 112, false);

        if (font.is_loaded()) {
            if (rows.empty()) {
                font.draw_text(fb16, fbW, fbH, fmt, 32, 72, "Inventory is empty.", vwfEnabled, true, colMuted[0], colMuted[1], colMuted[2], true);
            } else {
                for (int r = 0; r < visible_rows_for_tab(CampTab::Items); ++r) {
                    const int idx = m_listScroll + r;
                    if (idx >= static_cast<int>(rows.size())) break;
                    const auto& row = rows[static_cast<size_t>(idx)];
                    const int ry = 58 + r * 31;
                    const bool sel = (idx == m_listCursor);
                    draw_styled_box(fb16, fbW, fbH, fmt, 22, ry, 386, 28, sel);
                    const int rw = font.measure_text_px(row.rightText, vwfEnabled, true);
                    const int maxLeftW = std::max(80, 402 - rw - 34);
                    const std::string left = trim_to_width(font, row.tag + " " + row.title, maxLeftW, vwfEnabled);
                    font.draw_text(fb16, fbW, fbH, fmt, 28, ry + 4, left, vwfEnabled, true, colBody[0], colBody[1], colBody[2], true);
                    font.draw_text(fb16, fbW, fbH, fmt, 402 - rw, ry + 4, row.rightText, vwfEnabled, true, colTitle[0], colTitle[1], colTitle[2], true);
                }

                if (m_listCursor >= 0 && static_cast<size_t>(m_listCursor) < rows.size()) {
                    const auto wrapped = wrap_text_vwf(font, rows[static_cast<size_t>(m_listCursor)].desc, 584, vwfEnabled);
                    for (size_t li = 0; li < wrapped.size() && li < 4u; ++li) {
                        font.draw_text(fb16, fbW, fbH, fmt, 28, 330 + static_cast<int>(li) * 22, wrapped[li],
                                       vwfEnabled, true, colBody[0], colBody[1], colBody[2], true);
                    }
                }
            }

            // Right target / equipment panel
            font.draw_text(fb16, fbW, fbH, fmt, 432, 62,
                           trim_to_width(font, "TARGET: " + actorName, 184, vwfEnabled),
                           vwfEnabled, true, colTitle[0], colTitle[1], colTitle[2], true);
            char buf[64];
            std::snprintf(buf, sizeof(buf), "HP %d/%d  MP %d/%d", activeSlot.hp, activeSlot.maxHp, activeSlot.mp, activeSlot.maxMp);
            font.draw_text(fb16, fbW, fbH, fmt, 432, 88, buf, vwfEnabled, true, colBody[0], colBody[1], colBody[2], true);
            const EffectiveActorStats eff = campaign.effective_stats(activeSlot, &tables);
            std::snprintf(buf, sizeof(buf), "ATK %d  DEF %d  MAG %d", eff.atk, eff.def, eff.mag);
            font.draw_text(fb16, fbW, fbH, fmt, 432, 112, buf, vwfEnabled, true, colAccent[0], colAccent[1], colAccent[2], true);

            const char* eqHdr[3] = {"WPN", "ARM", "ACC"};
            for (int e = 0; e < 3; ++e) {
                const int ey = 148 + e * 44;
                draw_styled_box(fb16, fbW, fbH, fmt, 430, ey, 186, 38, false);
                const int32_t eid = activeSlot.equippedItems[static_cast<size_t>(e)];
                const Ail2Item* eqIt = (eid > 0) ? tables.find_item(static_cast<uint32_t>(eid)) : nullptr;
                const std::string en = (eqIt && !eqIt->name.empty()) ? eqIt->name : "(Empty)";
                font.draw_text(fb16, fbW, fbH, fmt, 438, ey + 9,
                               trim_to_width(font, std::string(eqHdr[e]) + ": " + en, 170, vwfEnabled),
                               vwfEnabled, true, colBody[0], colBody[1], colBody[2], true);
            }
            font.draw_text(fb16, fbW, fbH, fmt, 432, 286, "[Enter] Use/Equip", vwfEnabled, true, colMuted[0], colMuted[1], colMuted[2], true);
        }
    } else if (m_tab == CampTab::Souls) {
        draw_styled_box(fb16, fbW, fbH, fmt, 16, 52, 260, 268, false);
        draw_styled_box(fb16, fbW, fbH, fmt, 284, 52, 340, 268, false);
        draw_styled_box(fb16, fbW, fbH, fmt, 16, 326, 608, 106, false);

        if (font.is_loaded()) {
            char hdr[64];
            std::snprintf(hdr, sizeof(hdr), "%s - Pts: %d", actorName.c_str(), activeSlot.soulPoints);
            font.draw_text(fb16, fbW, fbH, fmt, 26, 60, hdr, vwfEnabled, true, colTitle[0], colTitle[1], colTitle[2], true);
        }

        // Five Souls Orbs MEN_6B01..6B05 strictly 1x (Bucket C!)
        for (int s = 0; s < 5; ++s) {
            const int sy = 88 + s * 45;
            const bool sel = (m_soulsFocus == 0 && m_soulCursor == s);
            draw_styled_box(fb16, fbW, fbH, fmt, 24, sy, 244, 42, sel);
            Sf2Sprite& orb = m_soulOrbs[static_cast<size_t>(s)];
            if (orb.frame_count() > 0u) {
                uint32_t bestFrame = 0u;
                int bestArea = -1;
                for (uint32_t fi = 0u; fi < orb.frame_count(); ++fi) {
                    if (const Sf2DecodedFrame* fr = orb.get_frame(fi)) {
                        const int area = fr->pixelW * fr->pixelH;
                        if (area > bestArea) {
                            bestArea = area;
                            bestFrame = fi;
                        }
                    }
                }
                orb.blit_to_fb(bestFrame, 28, sy - 1, fb16, fbW, fbH, fmt, 32, false, nullptr);
            }
            if (font.is_loaded()) {
                char sbuf[48];
                std::snprintf(sbuf, sizeof(sbuf), "%-4s  Lv. %d", kSoulNames[s], activeSlot.souls[static_cast<size_t>(s)]);
                font.draw_text(fb16, fbW, fbH, fmt, 82, sy + 10, sbuf, vwfEnabled, true, colBody[0], colBody[1], colBody[2], true);
            }
        }

        // Learned Techniques List (right)
        const auto skills = build_skill_rows(activeSlot, tables);
        if (font.is_loaded()) {
            font.draw_text(fb16, fbW, fbH, fmt, 294, 60, "LEARNED SKILLS", vwfEnabled, true, colTitle[0], colTitle[1], colTitle[2], true);
            if (skills.empty()) {
                font.draw_text(fb16, fbW, fbH, fmt, 294, 92, "No skills learned yet.", vwfEnabled, true, colMuted[0], colMuted[1], colMuted[2], true);
            } else {
                for (int r = 0; r < 7; ++r) {
                    const int idx = m_listScroll + r;
                    if (idx >= static_cast<int>(skills.size())) break;
                    const auto& row = skills[static_cast<size_t>(idx)];
                    const int ry = 88 + r * 32;
                    const bool sel = (m_soulsFocus == 1 && idx == m_listCursor);
                    draw_styled_box(fb16, fbW, fbH, fmt, 292, ry, 324, 29, sel);
                    font.draw_text(fb16, fbW, fbH, fmt, 298, ry + 4,
                                   trim_to_width(font, row.tag + " " + row.title, 236, vwfEnabled),
                                   vwfEnabled, true, colBody[0], colBody[1], colBody[2], true);
                    const int rw = font.measure_text_px(row.rightText, vwfEnabled, true);
                    font.draw_text(fb16, fbW, fbH, fmt, 608 - rw, ry + 4, row.rightText, vwfEnabled, true, colAccent[0], colAccent[1], colAccent[2], true);
                }

                if (m_listCursor >= 0 && static_cast<size_t>(m_listCursor) < skills.size()) {
                    const auto wrapped = wrap_text_vwf(font, skills[static_cast<size_t>(m_listCursor)].desc, 584, vwfEnabled);
                    for (size_t li = 0; li < wrapped.size() && li < 4u; ++li) {
                        font.draw_text(fb16, fbW, fbH, fmt, 28, 336 + static_cast<int>(li) * 22, wrapped[li],
                                       vwfEnabled, true, colBody[0], colBody[1], colBody[2], true);
                    }
                }
            }
        }
    } else if (m_tab == CampTab::Alchemy) {
        const uint32_t outId = tables.resolve_alchemy(m_alchemySlotA, m_alchemySlotB);
        const Ail2Item* itA = (m_alchemySlotA > 0u) ? tables.find_item(m_alchemySlotA) : nullptr;
        const Ail2Item* itB = (m_alchemySlotB > 0u) ? tables.find_item(m_alchemySlotB) : nullptr;
        const Ail2Item* itOut = (outId > 0u) ? tables.find_item(outId) : nullptr;

        draw_styled_box(fb16, fbW, fbH, fmt, 16, 52, 186, 62, m_alchemySlotA == 0u);
        draw_styled_box(fb16, fbW, fbH, fmt, 214, 52, 186, 62, m_alchemySlotA != 0u && m_alchemySlotB == 0u);
        draw_styled_box(fb16, fbW, fbH, fmt, 412, 52, 212, 62, itOut != nullptr);

        if (font.is_loaded()) {
            font.draw_text(fb16, fbW, fbH, fmt, 24, 58, "INGREDIENT A", vwfEnabled, true, colTitle[0], colTitle[1], colTitle[2], true);
            font.draw_text(fb16, fbW, fbH, fmt, 24, 82,
                           itA ? trim_to_width(font, itA->name, 170, vwfEnabled) : "(Select item)",
                           vwfEnabled, true, colBody[0], colBody[1], colBody[2], true);

            font.draw_text(fb16, fbW, fbH, fmt, 222, 58, "INGREDIENT B", vwfEnabled, true, colTitle[0], colTitle[1], colTitle[2], true);
            font.draw_text(fb16, fbW, fbH, fmt, 222, 82,
                           itB ? trim_to_width(font, itB->name, 170, vwfEnabled) : "(Select item)",
                           vwfEnabled, true, colBody[0], colBody[1], colBody[2], true);

            font.draw_text(fb16, fbW, fbH, fmt, 420, 58, "SYNTHESIS RESULT", vwfEnabled, true, colAccent[0], colAccent[1], colAccent[2], true);
            const std::string outName = itOut ? itOut->name : ((m_alchemySlotA && m_alchemySlotB) ? "No Recipe" : "---");
            font.draw_text(fb16, fbW, fbH, fmt, 420, 82,
                           trim_to_width(font, outName, 196, vwfEnabled),
                           vwfEnabled, true, colBody[0], colBody[1], colBody[2], true);
        }

        const auto rows = build_item_rows(campaign, tables);
        draw_styled_box(fb16, fbW, fbH, fmt, 16, 122, 608, 224, false);
        draw_styled_box(fb16, fbW, fbH, fmt, 16, 352, 608, 80, false);

        if (font.is_loaded()) {
            const int maxRows = 7;
            if (rows.empty()) {
                font.draw_text(fb16, fbW, fbH, fmt, 30, 140, "No items available for alchemy.", vwfEnabled, true, colMuted[0], colMuted[1], colMuted[2], true);
            } else {
                for (int r = 0; r < maxRows; ++r) {
                    const int idx = m_listScroll + r;
                    if (idx >= static_cast<int>(rows.size())) break;
                    const auto& row = rows[static_cast<size_t>(idx)];
                    const int ry = 128 + r * 30;
                    const bool sel = (idx == m_listCursor);
                    draw_styled_box(fb16, fbW, fbH, fmt, 24, ry, 592, 27, sel);
                    font.draw_text(fb16, fbW, fbH, fmt, 32, ry + 3,
                                   trim_to_width(font, row.tag + " " + row.title, 440, vwfEnabled),
                                   vwfEnabled, true, colBody[0], colBody[1], colBody[2], true);
                    const int rw = font.measure_text_px(row.rightText, vwfEnabled, true);
                    font.draw_text(fb16, fbW, fbH, fmt, 608 - rw, ry + 3, row.rightText, vwfEnabled, true, colTitle[0], colTitle[1], colTitle[2], true);
                }

                const std::string descTxt = itOut ? itOut->desc
                    : ((m_listCursor >= 0 && static_cast<size_t>(m_listCursor) < rows.size())
                           ? rows[static_cast<size_t>(m_listCursor)].desc
                           : std::string("Pick two ingredients to synthesize a new item."));
                const auto wrapped = wrap_text_vwf(font, descTxt, 584, vwfEnabled);
                for (size_t li = 0; li < wrapped.size() && li < 3u; ++li) {
                    font.draw_text(fb16, fbW, fbH, fmt, 28, 360 + static_cast<int>(li) * 22, wrapped[li],
                                   vwfEnabled, true, colBody[0], colBody[1], colBody[2], true);
                }
            }
        }
    } else if (m_tab == CampTab::Shop) {
        const auto rows = build_shop_rows(campaign, tables);
        draw_styled_box(fb16, fbW, fbH, fmt, 16, 54, 608, 266, false);
        draw_styled_box(fb16, fbW, fbH, fmt, 16, 326, 608, 106, false);

        if (font.is_loaded()) {
            if (rows.empty()) {
                font.draw_text(fb16, fbW, fbH, fmt, 32, 74,
                               m_shopSellMode ? "No sellable items in inventory." : "Shop has no stock.",
                               vwfEnabled, true, colMuted[0], colMuted[1], colMuted[2], true);
            } else {
                for (int r = 0; r < visible_rows_for_tab(CampTab::Shop); ++r) {
                    const int idx = m_listScroll + r;
                    if (idx >= static_cast<int>(rows.size())) break;
                    const auto& row = rows[static_cast<size_t>(idx)];
                    const int ry = 60 + r * 32;
                    const bool sel = (idx == m_listCursor);
                    draw_styled_box(fb16, fbW, fbH, fmt, 24, ry, 592, 29, sel);
                    const auto& tc = row.enabled ? colBody : colMuted;
                    font.draw_text(fb16, fbW, fbH, fmt, 32, ry + 4,
                                   trim_to_width(font, row.tag + " " + row.title, 360, vwfEnabled),
                                   vwfEnabled, true, tc[0], tc[1], tc[2], true);
                    const int rw = font.measure_text_px(row.rightText, vwfEnabled, true);
                    font.draw_text(fb16, fbW, fbH, fmt, 608 - rw, ry + 4, row.rightText, vwfEnabled, true, colTitle[0], colTitle[1], colTitle[2], true);
                }

                if (m_listCursor >= 0 && static_cast<size_t>(m_listCursor) < rows.size()) {
                    const auto wrapped = wrap_text_vwf(font, rows[static_cast<size_t>(m_listCursor)].desc, 584, vwfEnabled);
                    for (size_t li = 0; li < wrapped.size() && li < 4u; ++li) {
                        font.draw_text(fb16, fbW, fbH, fmt, 28, 336 + static_cast<int>(li) * 22, wrapped[li],
                                       vwfEnabled, true, colBody[0], colBody[1], colBody[2], true);
                    }
                }
            }
        }
    } else if (m_tab == CampTab::Journal) {
        draw_styled_box(fb16, fbW, fbH, fmt, 16, 56, 608, 226, false);
        draw_styled_box(fb16, fbW, fbH, fmt, 16, 292, 608, 138, false);
        if (font.is_loaded()) {
            char hdr[96];
            std::snprintf(hdr, sizeof(hdr), "STORY JOURNAL  -  Chapter %u  |  Copper: %d G",
                          campaign.chapter_id(), campaign.money());
            font.draw_text(fb16, fbW, fbH, fmt, 30, 68, hdr, vwfEnabled, true, colTitle[0], colTitle[1], colTitle[2], true);

            const std::string ptxt = campaign.prompt_text(campaign.active_prompt_id());
            const std::string objective = ptxt.empty() ? "Explore the realm and continue your journey." : ptxt;
            const auto wrapped = wrap_text_vwf(font, objective, 576, vwfEnabled);
            for (size_t li = 0; li < wrapped.size() && li < 6u; ++li) {
                font.draw_text(fb16, fbW, fbH, fmt, 30, 108 + static_cast<int>(li) * 24, wrapped[li],
                               vwfEnabled, true, colBody[0], colBody[1], colBody[2], true);
            }

            const char* btns[3] = {"Save / Load Game", "Return to Title Screen", "Resume Exploration"};
            for (int b = 0; b < 3; ++b) {
                const int by = 304 + b * 38;
                draw_styled_box(fb16, fbW, fbH, fmt, 170, by, 300, 32, m_journalCursor == b);
                const int bw = font.measure_text_px(btns[b], vwfEnabled, true);
                font.draw_text(fb16, fbW, fbH, fmt, 320 - bw / 2, by + 6, btns[b], vwfEnabled, true,
                               colBody[0], colBody[1], colBody[2], true);
            }
        }
    } else if (m_tab == CampTab::SaveLoad) {
        draw_styled_box(fb16, fbW, fbH, fmt, 184, 50, 428, 346, false);
        if (font.is_loaded()) {
            draw_styled_box(fb16, fbW, fbH, fmt, 198, 58, 120, 26, m_saveWriteMode);
            draw_styled_box(fb16, fbW, fbH, fmt, 328, 58, 120, 26, !m_saveWriteMode);
            font.draw_text(fb16, fbW, fbH, fmt, 218, 61, "Save Game", vwfEnabled, true,
                           m_saveWriteMode ? colTitle[0] : colBody[0], m_saveWriteMode ? colTitle[1] : colBody[1], m_saveWriteMode ? colTitle[2] : colBody[2], true);
            font.draw_text(fb16, fbW, fbH, fmt, 348, 61, "Load Game", vwfEnabled, true,
                           !m_saveWriteMode ? colTitle[0] : colBody[0], !m_saveWriteMode ? colTitle[1] : colBody[1], !m_saveWriteMode ? colTitle[2] : colBody[2], true);

            for (size_t i = 0; i < m_saveSlots.size() && i < 10u; ++i) {
                const int sy = 92 + static_cast<int>(i) * 29;
                const bool sel = (static_cast<int>(i) == m_saveCursor);
                draw_styled_box(fb16, fbW, fbH, fmt, 198, sy, 400, 26, sel);
                const auto& c = m_saveSlots[i].exists ? colBody : colMuted;
                font.draw_text(fb16, fbW, fbH, fmt, 208, sy + 3,
                               trim_to_width(font, m_saveSlots[i].label, 380, vwfEnabled),
                               vwfEnabled, true, c[0], c[1], c[2], true);
            }
        }
        if (m_men9305.frame_count() > 0u) {
            m_men9305.blit_to_fb(0u, 538, 432, fb16, fbW, fbH, fmt, 32, false, nullptr);
        }
    }

    // 4. Footer status / feedback bar (positioned cleanly clear of bottom-left backdrop seal & SaveLoad Back button)
    const int footX = (m_tab == CampTab::SaveLoad) ? 184 : 136;
    const int footW = (m_tab == CampTab::SaveLoad) ? 346 : 488;
    draw_styled_box(fb16, fbW, fbH, fmt, footX, 442, footW, 28, false);
    if (font.is_loaded()) {
        const std::string footer = !m_feedbackMsg.empty()
            ? m_feedbackMsg
            : (m_standaloneShop
                ? "Arrows: Item | Tab: Buy/Sell | Enter: OK | ESC: Exit"
                : (m_standaloneAlchemy
                    ? "Arrows: Ingredient | Enter: Combine | Back: Clear | ESC: Exit"
                    : (m_tab == CampTab::SaveLoad
                        ? "Left/Right: Mode | Enter: OK | ESC: Back"
                        : "Q/E/Tab: Menu | Arrows: Nav | Enter: OK | ESC: Close")));
        font.draw_text(fb16, fbW, fbH, fmt, footX + 10, 446,
                       trim_to_width(font, footer, footW - 20, vwfEnabled),
                       vwfEnabled, true, m_feedbackMsg.empty() ? colMuted[0] : colAccent[0],
                       m_feedbackMsg.empty() ? colMuted[1] : colAccent[1],
                       m_feedbackMsg.empty() ? colMuted[2] : colAccent[2], true);
    }

    // 5. Optional Yes/No confirmation modal (Sys.DAT::F-YESNO.SF2 strictly 1x Bucket C)
    if (m_confirmPromptOpen) {
        draw_styled_box(fb16, fbW, fbH, fmt, 170, 170, 300, 128, false);
        if (m_fyesno.frame_count() > 0u) {
            m_fyesno.blit_to_fb(0u, 224, 232, fb16, fbW, fbH, fmt, 32, false, nullptr);
        }
        if (font.is_loaded()) {
            const char* qText = (m_confirmAction == 1) ? "Overwrite this save slot?"
                              : (m_confirmAction == 2) ? "Load selected saved game?"
                                                       : "Return to Title Screen?";
            const int qw = font.measure_text_px(qText, vwfEnabled, true);
            font.draw_text(fb16, fbW, fbH, fmt, 320 - qw / 2, 188, qText, vwfEnabled, true,
                           colTitle[0], colTitle[1], colTitle[2], true);
            draw_styled_box(fb16, fbW, fbH, fmt, 206, 238, 96, 32, m_confirmChoice == 0);
            draw_styled_box(fb16, fbW, fbH, fmt, 338, 238, 96, 32, m_confirmChoice == 1);
            font.draw_text(fb16, fbW, fbH, fmt, 238, 244, "Yes", vwfEnabled, true, colBody[0], colBody[1], colBody[2], true);
            font.draw_text(fb16, fbW, fbH, fmt, 374, 244, "No", vwfEnabled, true, colBody[0], colBody[1], colBody[2], true);
        }
    }
}

void CampMenu::on_key_down(int vKey, CampaignState& campaign, const GameTables& tables) {
    if (!m_open) return;

    if (m_confirmPromptOpen) {
        if (vKey == VK_LEFT || vKey == VK_RIGHT || vKey == VK_TAB) {
            m_confirmChoice = 1 - m_confirmChoice;
        } else if (vKey == VK_ESCAPE) {
            m_confirmPromptOpen = false;
        } else if (vKey == VK_RETURN || vKey == VK_SPACE) {
            const int act = m_confirmAction;
            const int ch = m_confirmChoice;
            m_confirmPromptOpen = false;
            if (ch == 0) {
                if (act == 3) {
                    m_returnToTitle = true;
                    close();
                } else {
                    execute_confirm(campaign, tables);
                }
            }
        }
        return;
    }

    if (vKey == VK_ESCAPE) {
        if (m_tab == CampTab::Alchemy && (m_alchemySlotA != 0u || m_alchemySlotB != 0u)) {
            if (m_alchemySlotB != 0u) m_alchemySlotB = 0u;
            else m_alchemySlotA = 0u;
            return;
        }
        close();
        return;
    }

    if (m_standaloneShop) {
        if (vKey == VK_TAB || vKey == 'Q' || vKey == 'E' || vKey == VK_LEFT || vKey == VK_RIGHT) {
            m_shopSellMode = !m_shopSellMode;
            m_listCursor = 0;
            m_listScroll = 0;
            clamp_selection_for_tab(campaign, tables);
            return;
        }
    } else if (!m_standaloneAlchemy) {
        if (vKey == 'Q') {
            const int next = (static_cast<int>(m_tab) + 5) % 6;
            switch_tab(static_cast<CampTab>(next), campaign, tables);
            return;
        }
        if (vKey == 'E' || vKey == VK_TAB) {
            const int next = (static_cast<int>(m_tab) + 1) % 6;
            switch_tab(static_cast<CampTab>(next), campaign, tables);
            return;
        }
    }

    const auto active = campaign.active_party_slot_indices();
    if (m_tab == CampTab::Status) {
        if (vKey == VK_LEFT && !active.empty()) {
            m_partyCursor = (m_partyCursor + static_cast<int>(active.size()) - 1) % static_cast<int>(active.size());
        } else if (vKey == VK_RIGHT && !active.empty()) {
            m_partyCursor = (m_partyCursor + 1) % static_cast<int>(active.size());
        }
        return;
    }

    if (m_tab == CampTab::Souls) {
        if (vKey == VK_LEFT || vKey == VK_RIGHT) {
            m_soulsFocus = 1 - m_soulsFocus;
        } else if (vKey == VK_UP) {
            if (m_soulsFocus == 0) m_soulCursor = (m_soulCursor + 4) % 5;
            else if (m_listCursor > 0) --m_listCursor;
        } else if (vKey == VK_DOWN) {
            if (m_soulsFocus == 0) m_soulCursor = (m_soulCursor + 1) % 5;
            else ++m_listCursor;
        } else if (vKey == VK_RETURN || vKey == VK_SPACE) {
            execute_confirm(campaign, tables);
        }
        clamp_selection_for_tab(campaign, tables);
        return;
    }

    if (m_tab == CampTab::Journal) {
        if (vKey == VK_UP) m_journalCursor = (m_journalCursor + 2) % 3;
        else if (vKey == VK_DOWN) m_journalCursor = (m_journalCursor + 1) % 3;
        else if (vKey == VK_RETURN || vKey == VK_SPACE) execute_confirm(campaign, tables);
        return;
    }

    if (m_tab == CampTab::SaveLoad) {
        if (vKey == VK_LEFT || vKey == VK_RIGHT) {
            m_saveWriteMode = !m_saveWriteMode;
        } else if (vKey == VK_UP) {
            m_saveCursor = (m_saveCursor + 9) % 10;
        } else if (vKey == VK_DOWN) {
            m_saveCursor = (m_saveCursor + 1) % 10;
        } else if (vKey == VK_RETURN || vKey == VK_SPACE) {
            execute_confirm(campaign, tables);
        }
        return;
    }

    if (vKey == VK_UP) {
        if (m_listCursor > 0) --m_listCursor;
        clamp_selection_for_tab(campaign, tables);
    } else if (vKey == VK_DOWN) {
        ++m_listCursor;
        clamp_selection_for_tab(campaign, tables);
    } else if ((vKey == VK_LEFT || vKey == VK_RIGHT) && m_tab == CampTab::Items && !active.empty()) {
        const int n = static_cast<int>(active.size());
        m_partyCursor = (vKey == VK_LEFT) ? ((m_partyCursor + n - 1) % n) : ((m_partyCursor + 1) % n);
    } else if (vKey == VK_BACK && m_tab == CampTab::Alchemy) {
        if (m_alchemySlotB != 0u) m_alchemySlotB = 0u;
        else m_alchemySlotA = 0u;
    } else if (vKey == VK_RETURN || vKey == VK_SPACE) {
        execute_confirm(campaign, tables);
    }
}

void CampMenu::on_mouse_move(int engX, int engY, const CampaignState& campaign, const GameTables& tables) {
    if (!m_open) return;
    if (m_confirmPromptOpen) {
        if (hit_rect(engX, engY, 206, 238, 96, 32)) m_confirmChoice = 0;
        else if (hit_rect(engX, engY, 338, 238, 96, 32)) m_confirmChoice = 1;
        return;
    }

    if (m_tab == CampTab::Items || m_tab == CampTab::Shop) {
        const int baseY = (m_tab == CampTab::Items) ? 58 : 60;
        const int stepY = (m_tab == CampTab::Items) ? 31 : 32;
        const int rowW = (m_tab == CampTab::Items) ? 386 : 592;
        const int maxItems = static_cast<int>(
            (m_tab == CampTab::Items ? build_item_rows(campaign, tables) : build_shop_rows(campaign, tables)).size());
        for (int r = 0; r < visible_rows_for_tab(m_tab); ++r) {
            if (hit_rect(engX, engY, 22, baseY + r * stepY, rowW, 29) && m_listScroll + r < maxItems) {
                m_listCursor = m_listScroll + r;
                break;
            }
        }
    } else if (m_tab == CampTab::Alchemy) {
        const int maxItems = static_cast<int>(build_item_rows(campaign, tables).size());
        for (int r = 0; r < 7; ++r) {
            if (hit_rect(engX, engY, 24, 128 + r * 30, 592, 27) && m_listScroll + r < maxItems) {
                m_listCursor = m_listScroll + r;
                break;
            }
        }
    } else if (m_tab == CampTab::Souls) {
        for (int s = 0; s < 5; ++s) {
            if (hit_rect(engX, engY, 24, 88 + s * 45, 244, 42)) {
                m_soulsFocus = 0;
                m_soulCursor = s;
                return;
            }
        }
        TsfPartySlot activeSlot{};
        campaign.read_party_slot(selected_party_slot_index(campaign), activeSlot);
        const int maxSkills = static_cast<int>(build_skill_rows(activeSlot, tables).size());
        for (int r = 0; r < 7; ++r) {
            if (hit_rect(engX, engY, 292, 88 + r * 32, 324, 29) && m_listScroll + r < maxSkills) {
                m_soulsFocus = 1;
                m_listCursor = m_listScroll + r;
                return;
            }
        }
    } else if (m_tab == CampTab::Journal) {
        for (int b = 0; b < 3; ++b) {
            if (hit_rect(engX, engY, 170, 304 + b * 38, 300, 32)) {
                m_journalCursor = b;
                break;
            }
        }
    } else if (m_tab == CampTab::SaveLoad) {
        for (int i = 0; i < 10; ++i) {
            if (hit_rect(engX, engY, 198, 92 + i * 29, 400, 26)) {
                m_saveCursor = i;
                break;
            }
        }
    }
}

void CampMenu::on_mouse_click(int engX, int engY, bool rightClick, CampaignState& campaign, const GameTables& tables) {
    if (!m_open) return;
    if (rightClick) {
        on_key_down(VK_ESCAPE, campaign, tables);
        return;
    }

    if (m_confirmPromptOpen) {
        if (hit_rect(engX, engY, 206, 238, 96, 32)) {
            m_confirmChoice = 0;
            on_key_down(VK_RETURN, campaign, tables);
        } else if (hit_rect(engX, engY, 338, 238, 96, 32)) {
            m_confirmChoice = 1;
            on_key_down(VK_RETURN, campaign, tables);
        }
        return;
    }

    // Top tab bar or standalone Shop Buy/Sell toggle
    if (m_standaloneShop) {
        if (hit_rect(engX, engY, 270, 16, 76, 26)) {
            m_shopSellMode = false;
            clamp_selection_for_tab(campaign, tables);
            return;
        }
        if (hit_rect(engX, engY, 354, 16, 76, 26)) {
            m_shopSellMode = true;
            clamp_selection_for_tab(campaign, tables);
            return;
        }
    } else if (!m_standaloneAlchemy) {
        for (int t = 0; t < 6; ++t) {
            if (hit_rect(engX, engY, 20 + t * 100, 14, 94, 26)) {
                switch_tab(static_cast<CampTab>(t), campaign, tables);
                return;
            }
        }
    }

    if (m_tab == CampTab::Status) {
        const auto active = campaign.active_party_slot_indices();
        for (size_t i = 0; i < active.size() && i < 8u; ++i) {
            if (hit_rect(engX, engY, 284 + static_cast<int>(i) * 42, 50, 38, 28)) {
                m_partyCursor = static_cast<int>(i);
                return;
            }
        }
    } else if (m_tab == CampTab::Items) {
        const int slotIdx = selected_party_slot_index(campaign);
        for (int e = 0; e < 3; ++e) {
            if (hit_rect(engX, engY, 430, 148 + e * 44, 186, 38)) {
                if (campaign.unequip_item(slotIdx, e)) {
                    set_feedback("Unequipped item.");
                    clamp_selection_for_tab(campaign, tables);
                }
                return;
            }
        }
        const int maxItems = static_cast<int>(build_item_rows(campaign, tables).size());
        for (int r = 0; r < visible_rows_for_tab(CampTab::Items); ++r) {
            if (hit_rect(engX, engY, 22, 58 + r * 31, 386, 28) && m_listScroll + r < maxItems) {
                m_listCursor = m_listScroll + r;
                execute_confirm(campaign, tables);
                return;
            }
        }
    } else if (m_tab == CampTab::Souls) {
        for (int s = 0; s < 5; ++s) {
            if (hit_rect(engX, engY, 24, 88 + s * 45, 244, 42)) {
                m_soulsFocus = 0;
                m_soulCursor = s;
                execute_confirm(campaign, tables);
                return;
            }
        }
        TsfPartySlot activeSlot{};
        campaign.read_party_slot(selected_party_slot_index(campaign), activeSlot);
        const int maxSkills = static_cast<int>(build_skill_rows(activeSlot, tables).size());
        for (int r = 0; r < 7; ++r) {
            if (hit_rect(engX, engY, 292, 88 + r * 32, 324, 29) && m_listScroll + r < maxSkills) {
                m_soulsFocus = 1;
                m_listCursor = m_listScroll + r;
                return;
            }
        }
    } else if (m_tab == CampTab::Alchemy) {
        if (hit_rect(engX, engY, 16, 52, 186, 62)) { m_alchemySlotA = 0u; return; }
        if (hit_rect(engX, engY, 214, 52, 186, 62)) { m_alchemySlotB = 0u; return; }
        if (hit_rect(engX, engY, 412, 52, 212, 62)) { execute_confirm(campaign, tables); return; }
        const int maxItems = static_cast<int>(build_item_rows(campaign, tables).size());
        for (int r = 0; r < 7; ++r) {
            if (hit_rect(engX, engY, 24, 128 + r * 30, 592, 27) && m_listScroll + r < maxItems) {
                m_listCursor = m_listScroll + r;
                execute_confirm(campaign, tables);
                return;
            }
        }
    } else if (m_tab == CampTab::Shop) {
        const int maxItems = static_cast<int>(build_shop_rows(campaign, tables).size());
        for (int r = 0; r < visible_rows_for_tab(CampTab::Shop); ++r) {
            if (hit_rect(engX, engY, 24, 60 + r * 32, 592, 29) && m_listScroll + r < maxItems) {
                m_listCursor = m_listScroll + r;
                execute_confirm(campaign, tables);
                return;
            }
        }
    } else if (m_tab == CampTab::Journal) {
        for (int b = 0; b < 3; ++b) {
            if (hit_rect(engX, engY, 170, 304 + b * 38, 300, 32)) {
                m_journalCursor = b;
                execute_confirm(campaign, tables);
                return;
            }
        }
    } else if (m_tab == CampTab::SaveLoad) {
        if (hit_rect(engX, engY, 538, 432, 73, 27)) {
            close();
            return;
        }
        if (hit_rect(engX, engY, 198, 58, 120, 26)) { m_saveWriteMode = true; return; }
        if (hit_rect(engX, engY, 328, 58, 120, 26)) { m_saveWriteMode = false; return; }
        for (int i = 0; i < 10; ++i) {
            if (hit_rect(engX, engY, 198, 92 + i * 29, 400, 26)) {
                m_saveCursor = i;
                execute_confirm(campaign, tables);
                return;
            }
        }
    }
}

} // namespace hsj
