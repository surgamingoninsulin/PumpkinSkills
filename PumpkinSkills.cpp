// PumpkinSkills - skill tree / XP for Pumpkin Days (PumpkinLoader C++ mod).
//
// Items that belong to a skill are LOCKED until that skill is unlocked:
//   - a locked item can't be bought in a shop          (hook: BP_Main_Character_PC_C:BuyItem)
//   - locked seeds can't be planted                     (hook: Main_Character_BP_C:HandlePlaceSeeds)
//   - furniture from a locked item can't be crafted     (hook: Carpentry_C:PlayerHasIngredientsForRecipe)
//   - selling is always allowed
// A gift from an NPC unlocks that item for free        (hook: Npc_BP_C:ExchangeGiftFromNpcToPlayer)
// Items in "Free" (the tutorial items) are never locked.
//
// XP: selling (per coins earned), harvesting, planting. A full XP bar = 1 skill point.
// 1 point unlocks 1 skill, once the skill before it in its row is unlocked.
//
// Screen (drawn on the game's HUD canvas, AHUD::ReceiveDrawHUD):
//   - XP bar at the bottom, always visible (our own pixel art: art/xp_bar_*.png), level above it
//   - short messages above the bar (locked item, gift, new skill point)
//   - F2 (skills.ini) opens the skill menu: tabs, a tree per tab, click a skill to unlock it.
//     The menu uses the game's own window / button textures, loaded at runtime.
// PumpkinLoader console (for testing): skills, unlock <skill>, skillxp <n>, skilldump
// Progress is saved per save game: Mods\PumpkinSkills\Saves\<save slot>.json
#include <PumpkinLoader/PLHelpers.hpp>
#include <PumpkinLoader/PumpkinLoader.h>

#include <algorithm>
#include <cmath>
#include <deque>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "nlohmann/json.hpp"

#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_PNG
#pragma warning(push)
#pragma warning(disable : 4505 4244 4100 4456 4457 4245 4701 4996)
#include "stb/stb_image.h"
#pragma warning(pop)

namespace {
namespace fs = std::filesystem;
using json = nlohmann::ordered_json;

const PL_API* api = nullptr;
constexpr const char* kName = "PumpkinSkills";

constexpr const char* kBuyItem = "/Game/Blueprints/Main_Character/BP_Main_Character_PC.BP_Main_Character_PC_C:BuyItem";
constexpr const char* kPlaceSeeds = "/Game/Blueprints/Main_Character/Main_Character_BP.Main_Character_BP_C:HandlePlaceSeeds";
constexpr const char* kHarvest = "/Game/Blueprints/Main_Character/Main_Character_BP.Main_Character_BP_C:HarvestCropOnServer";
constexpr const char* kCarpentryHas = "/Game/Blueprints/Widgets/Cooking/Carpentry.Carpentry_C:PlayerHasIngredientsForRecipe";
constexpr const char* kNpcGift = "/Game/Blueprints/NPCs/Npc_BP.Npc_BP_C:ExchangeGiftFromNpcToPlayer";
constexpr const char* kSellItem = "/Script/PumpkinOnline.Main_Character_PC:SellItem";
constexpr const char* kShippingBin = "/Game/Blueprints/Furniture/Shipping_Bin.Shipping_Bin_C:SellShippingBinItems_Func";
constexpr const char* kSellAnimal = "/Game/Blueprints/Main_Character/BP_Main_Character_PC.BP_Main_Character_PC_C:SellAnimalOnServer";

// ---------------- config ----------------
enum Tab { TabVeg, TabTrees, TabFlowers, TabHerbs, TabHybrids, TabOther, TabCount };
const char* const kTabNames[TabCount] = {"Vegetables", "Fruit Trees", "Flowers", "Herbs", "Hybrids", "Other"};

struct Node {
    std::string key, name;
    std::vector<std::string> items;      // row-name patterns, lower case, '*' wildcard
    std::vector<std::string> requires_;  // skill keys
    int cost = 1;
    bool autoNode = false;
    int tab = TabOther, col = 0, row = 0, price = 0;
    std::string iconItem;                // row name whose thumbnail is drawn
};
struct Config {
    float xpPerPoint = 100.0f, xpGrowth = 1.1f;
    float xpPerCoins = 10.0f;  // 1 XP per this many coins earned by selling
    float xpHarvest = 2.0f, xpPlant = 1.0f;
    int startPoints = 1;
    bool autoSeeds = true;  // every seed item without a skill gets its own skill (with its crop)
    int rowsPerTab = 5;     // automatic skills: rows of a tab's tree (each row is a chain)
    std::vector<std::string> free;  // patterns
    std::vector<Node> nodes;
    // skills.ini
    int menuKey = VK_F2;
    float barScale = 2.0f, barBottom = 6.0f;  // at 1080p: pixel size, gap below the bar
    float textScale = 1.8f;                   // the game font draws at ~9 pt at scale 1: too small to read
    std::string bgTex = "/Game/Textures/Popup_Window/window_popup.window_popup";
    std::string font = "/Game/Fonts/LondrinaSolid-Regular.LondrinaSolid-Regular";
} cfg;
std::string g_modDir;
fs::path ModDir() { return fs::path(std::u8string(g_modDir.begin(), g_modDir.end())); }

std::string Lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(tolower(c)); });
    return s;
}

bool Glob(const char* p, const char* s) {  // '*' only, both lower case
    if (!*p) return !*s;
    if (*p == '*') return Glob(p + 1, s) || (*s && Glob(p, s + 1));
    return *s && *p == *s && Glob(p + 1, s + 1);
}
bool MatchAny(const std::vector<std::string>& pats, const std::string& lowName) {
    for (const auto& p : pats)
        if (Glob(p.c_str(), lowName.c_str())) return true;
    return false;
}

std::vector<std::string> StrList(const json& j, const char* key) {
    std::vector<std::string> out;
    if (j.contains(key) && j[key].is_array())
        for (const auto& v : j[key])
            if (v.is_string()) out.push_back(Lower(v.get<std::string>()));
    if (j.contains(key) && j[key].is_string()) out.push_back(Lower(j[key].get<std::string>()));
    return out;
}

void LoadConfig() {
    std::ifstream f(ModDir() / "skills.json");
    json j = json::parse(f, nullptr, false, true);
    if (j.is_discarded() || !j.is_object()) {
        pl::Logf(kName, "ERROR: skills.json is missing or not valid JSON - using defaults");
        return;
    }
    try {
        cfg.xpPerPoint = std::max(1.0f, j.value("XpPerPoint", cfg.xpPerPoint));
        cfg.xpGrowth = std::clamp(j.value("XpGrowth", cfg.xpGrowth), 1.0f, 3.0f);
        cfg.startPoints = j.value("StartPoints", cfg.startPoints);
        cfg.autoSeeds = j.value("AutoSeedNodes", cfg.autoSeeds);
        cfg.rowsPerTab = std::clamp(j.value("RowsPerTab", cfg.rowsPerTab), 1, 12);
        if (j.contains("Xp") && j["Xp"].is_object()) {
            const json& x = j["Xp"];
            cfg.xpPerCoins = std::max(0.0f, x.value("CoinsPerXp", cfg.xpPerCoins));
            cfg.xpHarvest = x.value("Harvest", cfg.xpHarvest);
            cfg.xpPlant = x.value("Plant", cfg.xpPlant);
        }
        cfg.free = StrList(j, "Free");
        if (j.contains("Nodes") && j["Nodes"].is_object()) {
            for (const auto& [key, n] : j["Nodes"].items()) {
                if (!n.is_object()) continue;
                Node nd;
                nd.key = Lower(key);
                nd.name = n.value("Name", key);
                nd.items = StrList(n, "Items");
                nd.requires_ = StrList(n, "Requires");
                nd.cost = std::max(0, n.value("Cost", 1));
                const std::string tab = Lower(n.value("Tab", std::string("other")));
                for (int t = 0; t < TabCount; ++t)
                    if (Lower(kTabNames[t]) == tab) nd.tab = t;
                cfg.nodes.push_back(nd);
            }
        }
    } catch (const std::exception& e) {
        pl::Logf(kName, "ERROR in skills.json: %s", e.what());
    }
    pl::Logf(kName, "skills.json: %zu skills, %zu free items", cfg.nodes.size(), cfg.free.size());
}

// ---------------- progress (per save) ----------------
struct Progress {
    std::string slot;
    double xp = 0;      // into the current bar
    int earned = 0;     // points earned from XP so far (= bars filled)
    int points = 0;     // unspent
    std::set<std::string> unlocked;  // skill keys
    std::set<std::string> gifted;    // item row names (lower case)
    bool loaded = false;
} prog;

fs::path SaveFile(const std::string& slot) {
    std::string safe;
    for (char c : slot) safe += (isalnum(static_cast<unsigned char>(c)) || c == '-' || c == '_') ? c : '_';
    if (safe.empty()) safe = "default";
    return ModDir() / "Saves" / (safe + ".json");
}

void Save() {
    if (!prog.loaded) return;
    json j;
    j["Slot"] = prog.slot;
    j["Xp"] = prog.xp;
    j["PointsEarned"] = prog.earned;
    j["Points"] = prog.points;
    j["Unlocked"] = std::vector<std::string>(prog.unlocked.begin(), prog.unlocked.end());
    j["Gifted"] = std::vector<std::string>(prog.gifted.begin(), prog.gifted.end());
    std::error_code ec;
    fs::create_directories(SaveFile(prog.slot).parent_path(), ec);
    const fs::path tmp = SaveFile(prog.slot).wstring() + L".tmp";
    {
        std::ofstream o(tmp, std::ios::binary | std::ios::trunc);
        o << j.dump(2);
    }
    fs::rename(tmp, SaveFile(prog.slot), ec);
}

void LoadProgress(const std::string& slot) {
    prog = Progress{};
    prog.slot = slot;
    prog.loaded = true;
    std::ifstream f(SaveFile(slot));
    json j = json::parse(f, nullptr, false, true);
    if (j.is_discarded() || !j.is_object()) {
        prog.points = cfg.startPoints;
        pl::Logf(kName, "new progress for save \"%s\" (%d starting points)", slot.c_str(), prog.points);
        Save();
        return;
    }
    try {
        prog.xp = j.value("Xp", 0.0);
        prog.earned = j.value("PointsEarned", 0);
        prog.points = j.value("Points", 0);
        for (const auto& s : StrList(j, "Unlocked")) prog.unlocked.insert(s);
        for (const auto& s : StrList(j, "Gifted")) prog.gifted.insert(s);
    } catch (const std::exception& e) {
        pl::Logf(kName, "ERROR in %s: %s", SaveFile(slot).string().c_str(), e.what());
    }
    pl::Logf(kName, "progress for save \"%s\": %d skills unlocked, %d points", slot.c_str(),
             static_cast<int>(prog.unlocked.size()), prog.points);
}

double BarSize() { return cfg.xpPerPoint * std::pow(cfg.xpGrowth, prog.earned); }

// ---------------- on-screen messages ----------------
struct ToastMsg { std::string text; ULONGLONG until; };
std::deque<ToastMsg> g_toasts;
void Toast(const std::string& text, int ms = 4000) {
    pl::Logf(kName, "%s", text.c_str());
    for (auto& t : g_toasts)
        if (t.text == text) { t.until = GetTickCount64() + ms; return; }
    g_toasts.push_back({text, GetTickCount64() + ms});
    while (g_toasts.size() > 3) g_toasts.pop_front();
}

std::string Status() {
    char b[160];
    snprintf(b, sizeof b, "Level %d - XP %.0f / %.0f - %d skill point%s", prog.earned + 1, prog.xp, BarSize(),
             prog.points, prog.points == 1 ? "" : "s");
    return b;
}

void AddXp(double amount, const char* why) {
    if (!prog.loaded || amount <= 0) return;
    prog.xp += amount;
    pl::Logf(kName, "+%.1f XP (%s)", amount, why);
    while (prog.xp >= BarSize()) {
        prog.xp -= BarSize();
        ++prog.earned;
        ++prog.points;
        char b[96];
        snprintf(b, sizeof b, "Level %d! +1 skill point (F%d opens the skill tree)", prog.earned + 1,
                 cfg.menuKey >= VK_F1 && cfg.menuKey <= VK_F12 ? cfg.menuKey - VK_F1 + 1 : 2);
        Toast(b, 6000);
    }
    Save();
}

// ---------------- items ----------------
// Reads every row of the game's item table (Inventory_Items_Data, a UDataTable).
// UE 4.10 layout: UDataTable { UObject 0x28; UScriptStruct* RowStruct 0x28; TMap<FName, uint8*> RowMap 0x30 }
// TMap = TSparseArray { TArray<elem> Data (+0); TBitArray AllocationFlags (+16: inline uint32[4],
// secondary ptr +32, NumBits +40) }; elem = { FName key (8), uint8* row (8), hash ids (8) } = 24 bytes.
struct ItemInfo { std::string row, name; int category = -1, buy = -1, sell = -1; PL_Object* thumb = nullptr; };
std::vector<ItemInfo> g_items;
std::map<std::string, size_t> g_itemByLow;  // lower row name -> index in g_items

const ItemInfo* Item(const std::string& row) {
    auto it = g_itemByLow.find(Lower(row));
    return it == g_itemByLow.end() ? nullptr : &g_items[it->second];
}

bool ReadItemRows(PL_Object* pc) {
    PL_Object* table = pl::ObjField(pc, "InventoryItemsTable");
    if (!table) table = api->FindObject("/Game/Blueprints/Data_Tables/Inventory_Items_Data.Inventory_Items_Data");
    if (!table) return false;
    const uint8_t* t = reinterpret_cast<const uint8_t*>(table);
    PL_Object* rowStruct = *reinterpret_cast<PL_Object* const*>(t + 0x28);
    const uint8_t* map = t + 0x30;
    const uint8_t* data = *reinterpret_cast<const uint8_t* const*>(map);
    const int32_t num = *reinterpret_cast<const int32_t*>(map + 8);
    const uint32_t* secondary = *reinterpret_cast<const uint32_t* const*>(map + 32);
    const uint32_t* bits = secondary ? secondary : reinterpret_cast<const uint32_t*>(map + 16);
    const int32_t numBits = *reinterpret_cast<const int32_t*>(map + 40);
    if (!data || num <= 0 || num > 50000 || numBits < num) {
        pl::Logf(kName, "item table: unexpected layout (num %d, bits %d)", num, numBits);
        return false;
    }
    PL_PropertyInfo nameP{}, catP{}, buyP{}, sellP{}, thumbP{};
    const bool hasName = rowStruct && api->GetPropertyInfo(rowStruct, "Name", &nameP) == 0;
    const bool hasCat = rowStruct && api->GetPropertyInfo(rowStruct, "Category", &catP) == 0;
    const bool hasBuy = rowStruct && api->GetPropertyInfo(rowStruct, "BuyPrice", &buyP) == 0;
    const bool hasSell = rowStruct && api->GetPropertyInfo(rowStruct, "SellPrice", &sellP) == 0;
    const bool hasThumb = rowStruct && api->GetPropertyInfo(rowStruct, "Thumbnail", &thumbP) == 0;
    g_items.clear();
    g_itemByLow.clear();
    for (int32_t i = 0; i < num; ++i) {
        if (!(bits[i / 32] & (1u << (i % 32)))) continue;  // free slot
        const uint8_t* e = data + static_cast<size_t>(i) * 24;
        char key[128];
        if (api->ReadFName(e, key, sizeof key) <= 0 || !strcmp(key, "None")) continue;
        ItemInfo it;
        it.row = key;
        if (const uint8_t* row = *reinterpret_cast<const uint8_t* const*>(e + 8)) {
            char nm[128] = "";
            if (hasName && api->ReadFString(row + nameP.offset, nm, sizeof nm) > 0) {
                it.name = nm;
                if (it.name.size() > 2 && it.name[0] == '[') {  // "[B8H26N]Potato": drop the text key
                    const size_t close = it.name.find(']');
                    if (close != std::string::npos) it.name.erase(0, close + 1);
                }
            }
            if (hasCat) it.category = row[catP.offset];
            if (hasBuy) it.buy = *reinterpret_cast<const int32_t*>(row + buyP.offset);
            if (hasSell) it.sell = *reinterpret_cast<const int32_t*>(row + sellP.offset);
            if (hasThumb) it.thumb = *reinterpret_cast<PL_Object* const*>(row + thumbP.offset);
        }
        if (it.name.empty()) it.name = it.row;
        g_itemByLow[Lower(it.row)] = g_items.size();
        g_items.push_back(it);
    }
    return !g_items.empty();
}

// ---------------- skills ----------------
const Node* NodeOfItem(const std::string& lowItem) {
    for (const auto& n : cfg.nodes)
        if (MatchAny(n.items, lowItem)) return &n;
    return nullptr;
}
const Node* FindNode(const std::string& key) {
    const std::string k = Lower(key);
    for (const auto& n : cfg.nodes)
        if (n.key == k) return &n;
    for (const auto& n : cfg.nodes)
        if (Lower(n.name) == k) return &n;
    return nullptr;
}

bool ItemLocked(const std::string& item, const Node** nodeOut = nullptr) {
    const std::string low = Lower(item);
    if (low.empty() || low == "none") return false;
    if (MatchAny(cfg.free, low) || prog.gifted.count(low)) return false;
    const Node* n = NodeOfItem(low);
    if (nodeOut) *nodeOut = n;
    return n && !prog.unlocked.count(n->key);
}

std::string DisplayName(const std::string& row) {
    if (const ItemInfo* it = Item(row)) return it->name;
    std::string s = row;
    std::replace(s.begin(), s.end(), '_', ' ');
    return s;
}

// One skill per seed item that no skill covers yet: "Potato_Seeds" -> skill "potato" with the seeds
// and the crop "Potato". Tab from the crop: category 4 crops (seed price 30-60 = trees, 100 = hybrids),
// 5 herbs, 6 flowers. In a tab the skills are sorted by seed price and laid out in rows; each skill
// needs the one before it in its row.
void MakeSeedNodes() {
    std::vector<Node> made;
    for (const auto& it : g_items) {
        const std::string low = Lower(it.row);
        const size_t at = low.find("_seeds");
        if (it.category != 13 || at == std::string::npos || NodeOfItem(low) || MatchAny(cfg.free, low)) continue;
        const std::string base = low.substr(0, at) + low.substr(at + 6);
        if (base.empty() || FindNode(base)) continue;
        Node n;
        n.key = base;
        n.autoNode = true;
        n.items = {low};
        n.price = it.buy;
        const ItemInfo* crop = Item(base);
        if (crop) n.items.push_back(base);
        n.name = crop ? crop->name : DisplayName(it.row.substr(0, at));
        n.iconItem = crop && crop->thumb ? crop->row : it.row;
        const int cat = crop ? crop->category : -1;
        if (it.buy >= 100) n.tab = TabHybrids;
        else if (cat == 5) n.tab = TabHerbs;
        else if (cat == 6 && base != "fodder") n.tab = TabFlowers;
        else if (it.buy >= 30) n.tab = TabTrees;
        else n.tab = TabVeg;
        made.push_back(n);
    }
    std::stable_sort(made.begin(), made.end(), [](const Node& a, const Node& b) {
        return a.tab != b.tab ? a.tab < b.tab : a.price != b.price ? a.price < b.price : a.name < b.name;
    });
    int idx[TabCount] = {};
    std::map<std::pair<int, int>, std::string> at;  // (tab, col*100+row) -> key
    for (auto& n : made) {
        const int i = idx[n.tab]++;
        n.col = i / cfg.rowsPerTab;
        n.row = i % cfg.rowsPerTab;
        if (n.col > 0) n.requires_ = {at[{n.tab, (n.col - 1) * 100 + n.row}]};
        at[{n.tab, n.col * 100 + n.row}] = n.key;
        cfg.nodes.push_back(n);
    }
    pl::Logf(kName, "made %zu seed skills from the game's item list", made.size());
}

// Skills from skills.json: column = how many skills come before it ("Requires" depth).
void LayoutOwnNodes() {
    std::map<int, int> rowsUsed;  // tab*1000+col -> next row
    for (auto& n : cfg.nodes) {
        if (n.autoNode) continue;
        int depth = 0;
        const Node* cur = &n;
        for (int guard = 0; guard < 20 && !cur->requires_.empty(); ++guard) {
            const Node* r = FindNode(cur->requires_[0]);
            if (!r) break;
            ++depth;
            cur = r;
        }
        n.col = depth;
        n.row = rowsUsed[n.tab * 1000 + depth]++;
        if (n.iconItem.empty() && !n.items.empty() && n.items[0].find('*') == std::string::npos) n.iconItem = n.items[0];
    }
}

void DumpItems() {
    std::ofstream o(ModDir() / "items.txt", std::ios::trunc);
    o << "# Every inventory item in Pumpkin Days (" << g_items.size() << "), with its skill.\n";
    o << "# Use the row names in skills.json \"Items\" / \"Free\" ('*' = wildcard).\n";
    o << "# row name <tab> name in the game <tab> category number <tab> buy price <tab> sell price <tab> skill\n";
    for (const auto& it : g_items) {
        const Node* n = NodeOfItem(Lower(it.row));
        o << it.row << "\t" << it.name << "\t" << it.category << "\t" << it.buy << "\t" << it.sell;
        if (MatchAny(cfg.free, Lower(it.row))) o << "\tfree";
        else if (n) o << "\t" << n->key;
        o << "\n";
    }
    o.close();
    std::ofstream t(ModDir() / "tree.txt", std::ios::trunc);
    t << "# The skill tree as loaded (skills.json + automatic seed skills)\n";
    for (const auto& n : cfg.nodes) {
        t << kTabNames[n.tab] << "  col " << n.col << " row " << n.row << "  " << n.key << "  \"" << n.name
          << "\"  cost " << n.cost;
        if (!n.requires_.empty()) t << "  requires " << n.requires_[0];
        t << "\n   items:";
        for (const auto& i : n.items) t << " " << i;
        t << "\n";
    }
    pl::Logf(kName, "wrote items.txt (%zu items) and tree.txt (%zu skills)", g_items.size(), cfg.nodes.size());
}

bool RequirementsMet(const Node& n) {
    for (const auto& r : n.requires_)
        if (!prog.unlocked.count(r)) return false;
    return true;
}

std::string Unlock(const std::string& key) {
    if (!prog.loaded) return "load a save first";
    const Node* n = FindNode(key);
    if (!n) return "no skill called \"" + key + "\"";
    if (prog.unlocked.count(n->key)) return n->name + " is already unlocked";
    for (const auto& r : n->requires_)
        if (!prog.unlocked.count(r)) {
            const Node* rn = FindNode(r);
            return "Unlock " + (rn ? rn->name : r) + " first";
        }
    if (prog.points < n->cost) return "Not enough skill points for " + n->name;
    prog.points -= n->cost;
    prog.unlocked.insert(n->key);
    Save();
    return "Unlocked " + n->name + "!";
}

// ================= drawing on the HUD canvas =================
struct Color { float r, g, b, a; };
struct FStr { const wchar_t* data; int32_t num, max; };

PL_Object* g_drawHudFn = nullptr;  // /Script/Engine.HUD:ReceiveDrawHUD
PL_Object* g_hud = nullptr;        // HUD being drawn (valid only inside ReceiveDrawHUD)
float g_sw = 1920, g_sh = 1080, g_ui = 1;  // canvas size, UI scale (1 at 1080p)
PL_Object* g_font = nullptr;

PL_Object* HudFn(const char* name) {
    static std::map<std::string, PL_Object*> cache;
    PL_Object*& f = cache[name];
    if (!f) f = api->FindObject((std::string("/Script/Engine.HUD:") + name).c_str());
    return f;
}

void Rect(float x, float y, float w, float h, Color c) {
    pl::Call k(HudFn("DrawRect"));
    k.Set<Color>("RectColor", c).Set<float>("ScreenX", x).Set<float>("ScreenY", y).Set<float>("ScreenW", w).Set<float>("ScreenH", h);
    k.Run(g_hud);
}

void Tex(PL_Object* tex, float x, float y, float w, float h, Color tint = {1, 1, 1, 1}) {
    if (!tex) return;
    pl::Call k(HudFn("DrawTexture"));
    k.Set<PL_Object*>("Texture", tex).Set<float>("ScreenX", x).Set<float>("ScreenY", y).Set<float>("ScreenW", w)
        .Set<float>("ScreenH", h).Set<float>("TextureU", 0).Set<float>("TextureV", 0).Set<float>("TextureUWidth", 1)
        .Set<float>("TextureVHeight", 1).Set<Color>("TintColor", tint).Set<uint8_t>("BlendMode", 2 /*Translucent*/)
        .Set<float>("Scale", 1).Set<bool>("bScalePosition", false).Set<float>("Rotation", 0);
    k.Run(g_hud);
}

// Part of a texture: source rectangle in 0..1 texture coordinates.
void TexPart(PL_Object* tex, float x, float y, float w, float h, float u, float v, float uw, float vh) {
    if (!tex || w <= 0 || h <= 0) return;
    pl::Call k(HudFn("DrawTexture"));
    k.Set<PL_Object*>("Texture", tex).Set<float>("ScreenX", x).Set<float>("ScreenY", y).Set<float>("ScreenW", w)
        .Set<float>("ScreenH", h).Set<float>("TextureU", u).Set<float>("TextureV", v).Set<float>("TextureUWidth", uw)
        .Set<float>("TextureVHeight", vh).Set<Color>("TintColor", Color{1, 1, 1, 1}).Set<uint8_t>("BlendMode", 2)
        .Set<float>("Scale", 1).Set<bool>("bScalePosition", false).Set<float>("Rotation", 0);
    k.Run(g_hud);
}

// The window texture is small (512 x 256): stretched over the whole menu it was blurry. Drawn in
// nine pieces instead: the corners (flowers and vines) at about their own size, only the plain
// edges and the plain middle stretched. Insets in texture pixels: left, top, right, bottom.
void NineSlice(PL_Object* tex, float x, float y, float w, float h, float scale) {
    const float tw = 512, th = 256, l = 96, t = 144, r = 96, b = 48;
    const float L = l * scale, T = t * scale, R = r * scale, B = b * scale;
    const float xs[4] = {x, x + L, x + w - R, x + w}, ys[4] = {y, y + T, y + h - B, y + h};
    const float us[4] = {0, l / tw, 1 - r / tw, 1}, vs[4] = {0, t / th, 1 - b / th, 1};
    for (int j = 0; j < 3; ++j)
        for (int i = 0; i < 3; ++i)
            TexPart(tex, xs[i], ys[j], xs[i + 1] - xs[i], ys[j + 1] - ys[j], us[i], vs[j], us[i + 1] - us[i], vs[j + 1] - vs[j]);
}

void Line(float x1, float y1, float x2, float y2, Color c) {
    pl::Call k(HudFn("DrawLine"));
    k.Set<float>("StartScreenX", x1).Set<float>("StartScreenY", y1).Set<float>("EndScreenX", x2)
        .Set<float>("EndScreenY", y2).Set<Color>("LineColor", c);
    k.Run(g_hud);
}

std::wstring Wide(const std::string& s) {
    std::wstring w(s.size() + 1, L'\0');
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), w.data(), static_cast<int>(w.size()));
    w.resize(static_cast<size_t>(std::max(0, n)));
    return w;
}

void TextSize(const std::string& s, float scale, float& w, float& h) {
    scale *= cfg.textScale;
    std::wstring ws = Wide(s);
    FStr f{ws.c_str(), static_cast<int32_t>(ws.size() + 1), static_cast<int32_t>(ws.size() + 1)};
    pl::Call k(HudFn("GetTextSize"));
    k.Set<FStr>("Text", f).Set<PL_Object*>("Font", g_font).Set<float>("Scale", scale).Run(g_hud);
    w = k.Get<float>("OutWidth");
    h = k.Get<float>("OutHeight");
}

// align: 0 left, 1 centre, 2 right. outline = dark edge for text over the game world.
void Text(const std::string& s, float x, float y, float scale, Color c, int align = 0, bool outline = false) {
    if (s.empty()) return;
    std::wstring ws = Wide(s);
    FStr f{ws.c_str(), static_cast<int32_t>(ws.size() + 1), static_cast<int32_t>(ws.size() + 1)};
    if (align) {
        float w = 0, h = 0;
        TextSize(s, scale, w, h);
        x -= align == 1 ? w / 2 : w;
    }
    scale *= cfg.textScale;
    auto draw = [&](float dx, float dy, Color col) {
        pl::Call k(HudFn("DrawText"));
        k.Set<FStr>("Text", f).Set<Color>("TextColor", col).Set<float>("ScreenX", x + dx).Set<float>("ScreenY", y + dy)
            .Set<PL_Object*>("Font", g_font).Set<float>("Scale", scale).Set<bool>("bScalePosition", false);
        k.Run(g_hud);
    };
    if (outline) {
        const float o = std::max(1.0f, std::round(1.5f * g_ui));
        const Color dark{0.12f, 0.06f, 0.02f, c.a};
        draw(-o, 0, dark); draw(o, 0, dark); draw(0, -o, dark); draw(0, o, dark);
    }
    draw(0, 0, c);
}

// Like Text(), but shrinks the text (never grows it) so it is at most maxW wide.
void TextFit(const std::string& s, float x, float y, float scale, float maxW, Color c, int align = 0, bool outline = false) {
    float w = 0, h = 0;
    TextSize(s, scale, w, h);
    if (w > maxW && w > 0) scale *= maxW / w;
    Text(s, x, y, scale, c, align, outline);
}

// ---- our pixel-art images (PNG -> runs of same-coloured pixels, drawn as rectangles) ----
struct Run { int x, y, len; Color c; };
struct Pixmap { int w = 0, h = 0; std::vector<Run> runs; };
Pixmap g_barEmpty, g_barFull;

Pixmap LoadPixmap(const fs::path& file) {
    Pixmap p;
    std::ifstream in(file, std::ios::binary);
    std::vector<unsigned char> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    int w = 0, h = 0, n = 0;
    unsigned char* px = bytes.empty() ? nullptr : stbi_load_from_memory(bytes.data(), static_cast<int>(bytes.size()), &w, &h, &n, 4);
    if (!px) {
        pl::Logf(kName, "could not load %s", file.string().c_str());
        return p;
    }
    p.w = w;
    p.h = h;
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w;) {
            const unsigned char* c = px + (y * w + x) * 4;
            int len = 1;
            while (x + len < w && !memcmp(c, px + (y * w + x + len) * 4, 4)) ++len;
            if (c[3]) p.runs.push_back({x, y, len, {c[0] / 255.f, c[1] / 255.f, c[2] / 255.f, c[3] / 255.f}});
            x += len;
        }
    }
    stbi_image_free(px);
    return p;
}

// Draws pixel columns [0, clipW) of the image with pixel size `s` at (x, y).
void DrawPixmap(const Pixmap& p, float x, float y, float s, int clipW) {
    for (const auto& r : p.runs) {
        if (r.x >= clipW) continue;
        const int len = std::min(r.len, clipW - r.x);
        Rect(x + r.x * s, y + r.y * s, len * s, s, r.c);
    }
}

// ---- the game's textures for the menu ----
struct MenuTex {
    PL_Object *bg = nullptr, *btnLocked = nullptr, *btnAvail = nullptr, *btnDone = nullptr, *tabOn = nullptr,
              *tabOff = nullptr, *close = nullptr;
    bool tried = false;
} g_tex;

void LoadMenuTextures() {
    if (g_tex.tried || api->version < 4) return;
    g_tex.tried = true;
    auto L = [](const char* p) { return api->LoadObject(p); };
    g_tex.bg = L(cfg.bgTex.c_str());
    g_tex.btnLocked = L("/Game/Textures/General/Button_Blank_Grey.Button_Blank_Grey");
    g_tex.btnAvail = L("/Game/Textures/General/Button_Blank_Blue.Button_Blank_Blue");
    g_tex.btnDone = L("/Game/Textures/General/Button_Blank_Green.Button_Blank_Green");
    g_tex.tabOn = L("/Game/Textures/General/Tab_Active.Tab_Active");
    g_tex.tabOff = L("/Game/Textures/General/Tab_Inactive.Tab_Inactive");
    g_tex.close = L("/Game/Textures/Inventory/close.close");
    if (!g_font && !cfg.font.empty()) g_font = L(cfg.font.c_str());
}

// ---------------- input (mouse) ----------------
bool g_menuOpen = false;
int g_tab = TabVeg, g_scroll = 0, g_vscroll = 0;
int g_wheel = 0;  // mouse wheel clicks since the last frame (+ = up), from the game window
bool g_mouseWasDown = false, g_click = false;
float g_mx = -1, g_my = -1;
bool g_savedCursor = true;

bool Inside(float x, float y, float w, float h) { return g_mx >= x && g_mx < x + w && g_my >= y && g_my < y + h; }

void ReadMouse() {
    g_click = false;
    PL_Object* pc = pl::LocalController();
    if (!pc) return;
    if (PL_Object* fn = api->FindFunction(pc, "GetMousePosition")) {
        pl::Call c(fn);
        c.Run(pc);
        g_mx = c.Get<float>("LocationX");
        g_my = c.Get<float>("LocationY");
    }
    const bool down = pl::GameFocused() && (GetAsyncKeyState(VK_LBUTTON) & 0x8000);
    g_click = down && !g_mouseWasDown;
    g_mouseWasDown = down;
}

void SetMenuInput(bool open) {
    PL_Object* pc = pl::LocalController();
    if (!pc) return;
    PL_Object* lib = api->FindObject("/Script/UMG.Default__WidgetBlueprintLibrary");
    if (open) {
        g_savedCursor = pl::GetBool(pc, "bShowMouseCursor", true);
        pl::SetBool(pc, "bShowMouseCursor", true);
        pl::Call c(api->FindObject("/Script/UMG.WidgetBlueprintLibrary:SetInputMode_UIOnly"));
        c.Set<PL_Object*>("Target", pc).Set<PL_Object*>("PlayerController", pc).Run(lib);
    } else {
        pl::SetBool(pc, "bShowMouseCursor", g_savedCursor);
        pl::Call c(api->FindObject("/Script/UMG.WidgetBlueprintLibrary:SetInputMode_GameAndUI"));
        c.Set<PL_Object*>("Target", pc).Set<PL_Object*>("PlayerController", pc).Run(lib);
    }
}

// The loader has no mouse wheel: listen on the game window itself (its messages arrive on the
// game thread). While the skill menu is open the wheel scrolls the tree and the game does not see it.
WNDPROC g_oldProc = nullptr;
LRESULT CALLBACK WheelProc(HWND h, UINT msg, WPARAM w, LPARAM l) {
    if (msg == WM_MOUSEWHEEL && g_menuOpen) {
        static int rest = 0;
        rest += GET_WHEEL_DELTA_WPARAM(w);
        g_wheel += rest / WHEEL_DELTA;
        rest %= WHEEL_DELTA;
        return 0;
    }
    return CallWindowProcW(g_oldProc, h, msg, w, l);
}
BOOL CALLBACK FindGameWindow(HWND h, LPARAM out) {
    DWORD pid = 0;
    GetWindowThreadProcessId(h, &pid);
    wchar_t cls[64] = {};
    GetClassNameW(h, cls, 64);
    if (pid == GetCurrentProcessId() && IsWindowVisible(h) && !wcscmp(cls, L"UnrealWindow")) {
        *reinterpret_cast<HWND*>(out) = h;
        return FALSE;
    }
    return TRUE;
}
void HookWheel() {
    if (g_oldProc) return;
    HWND h = nullptr;
    EnumWindows(FindGameWindow, reinterpret_cast<LPARAM>(&h));
    if (h) g_oldProc = reinterpret_cast<WNDPROC>(SetWindowLongPtrW(h, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(&WheelProc)));
    if (g_oldProc) pl::Logf(kName, "mouse wheel scrolls the skill tree");
}

void OpenMenu(bool open) {
    if (open == g_menuOpen) return;
    if (open && !prog.loaded) return;
    if (open) LoadMenuTextures();
    if (open) HookWheel();
    g_menuOpen = open;
    g_wheel = 0;
    SetMenuInput(open);
    g_mouseWasDown = true;  // the click that opened something doesn't count
}

// ---------------- XP bar ----------------
void DrawXpBar() {
    if (!g_barEmpty.w) return;
    const float s = std::max(1.0f, std::round(cfg.barScale * g_ui));
    const float w = g_barEmpty.w * s, h = g_barEmpty.h * s;
    const float x = std::round((g_sw - w) / 2), y = std::round(g_sh - cfg.barBottom * g_ui - h);
    DrawPixmap(g_barEmpty, x, y, s, g_barEmpty.w);
    const double frac = std::clamp(prog.xp / BarSize(), 0.0, 1.0);
    DrawPixmap(g_barFull, x, y, s, static_cast<int>(std::round(frac * g_barFull.w)));
    const Color orange{0.95f, 0.55f, 0.16f, 1};
    Text(std::to_string(prog.earned + 1), g_sw / 2, y - 26 * g_ui, 1.1f * g_ui, orange, 1, true);
    if (prog.points > 0) {
        char b[48];
        snprintf(b, sizeof b, "%d skill point%s", prog.points, prog.points == 1 ? "" : "s");
        Text(b, x + w, y - 20 * g_ui, 0.7f * g_ui, {1, 0.85f, 0.6f, 1}, 2, true);
    }
    // messages above the bar
    float ty = y - 56 * g_ui;
    const ULONGLONG now = GetTickCount64();
    while (!g_toasts.empty() && g_toasts.front().until < now) g_toasts.pop_front();
    for (auto it = g_toasts.rbegin(); it != g_toasts.rend(); ++it) {
        const float a = std::min(1.0f, (it->until - now) / 600.0f);
        Text(it->text, g_sw / 2, ty, 0.8f * g_ui, {1, 0.93f, 0.8f, a}, 1, true);
        ty -= 26 * g_ui;
    }
}

// ---------------- skill menu ----------------
void DrawMenu() {
    const float u = g_ui;
    const float pw = std::min(g_sw * 0.86f, 1500 * u), ph = std::min(g_sh * 0.78f, 820 * u);
    const float px = (g_sw - pw) / 2, py = (g_sh - ph) / 2 - 30 * u;
    const Color ink{0.22f, 0.12f, 0.04f, 1}, cream{1, 0.95f, 0.85f, 1}, orange{0.95f, 0.55f, 0.16f, 1};
    // window
    if (g_tex.bg && cfg.bgTex.find("window_popup") != std::string::npos) NineSlice(g_tex.bg, px, py, pw, ph, 1.35f * u);
    else if (g_tex.bg) Tex(g_tex.bg, px, py, pw, ph);
    else {
        Rect(px - 6 * u, py - 6 * u, pw + 12 * u, ph + 12 * u, {0.23f, 0.13f, 0.06f, 0.97f});
        Rect(px, py, pw, ph, {0.55f, 0.36f, 0.19f, 0.97f});
        Rect(px + 14 * u, py + 14 * u, pw - 28 * u, ph - 28 * u, {0.93f, 0.85f, 0.68f, 0.97f});
    }
    const float ix = px + 40 * u, iw = pw - 80 * u;  // inner area
    // the header sits over the game world, not the panel: light text with a dark edge
    Text("Skill Tree", px + pw / 2, py + 14 * u, 1.9f * u, cream, 1, true);
    char b[96];
    snprintf(b, sizeof b, "Skill points: %d", prog.points);
    Text(b, ix + iw - 60 * u, py + 30 * u, 1.15f * u, cream, 2, true);
    snprintf(b, sizeof b, "Level %d   XP %.0f / %.0f", prog.earned + 1, prog.xp, BarSize());
    Text(b, ix, py + 30 * u, 1.15f * u, cream, 0, true);
    // close button
    const float cs = 44 * u, cx = px + pw - cs - 10 * u, cy = py + 10 * u;
    if (g_tex.close) Tex(g_tex.close, cx, cy, cs, cs);
    else Text("X", cx + cs / 2, cy + 6 * u, 1.2f * u, ink, 1);
    if (g_click && Inside(cx, cy, cs, cs)) {
        OpenMenu(false);
        return;
    }
    // tabs
    int count[TabCount] = {}, maxCol[TabCount] = {};
    for (const auto& n : cfg.nodes) {
        ++count[n.tab];
        maxCol[n.tab] = std::max(maxCol[n.tab], n.col);
    }
    float tx = ix;
    const float tabH = 46 * u, tabY = py + 80 * u;
    for (int t = 0; t < TabCount; ++t) {
        if (!count[t]) continue;
        float tw = 0, th = 0;
        TextSize(kTabNames[t], 1.1f * u, tw, th);
        tw += 44 * u;
        PL_Object* tt = t == g_tab ? g_tex.tabOn : g_tex.tabOff;
        if (tt) Tex(tt, tx, tabY, tw, tabH);
        else Rect(tx, tabY, tw, tabH, t == g_tab ? Color{0.98f, 0.9f, 0.72f, 1} : Color{0.75f, 0.6f, 0.4f, 1});
        // the open tab is light: dark text; the other tabs are dark: light text with a dark edge
        if (t == g_tab) Text(kTabNames[t], tx + tw / 2, tabY + (tabH - th) / 2, 1.1f * u, ink, 1);
        else Text(kTabNames[t], tx + tw / 2, tabY + (tabH - th) / 2, 1.1f * u, Color{1, 0.93f, 0.8f, 1}, 1, true);
        if (g_click && Inside(tx, tabY, tw, tabH)) {
            g_tab = t;
            g_scroll = 0;
            g_vscroll = 0;
        }
        tx += tw + 8 * u;
    }
    if (!count[g_tab])
        for (int t = 0; t < TabCount; ++t)
            if (count[t]) { g_tab = t; break; }
    // tree area
    // (bottom margin: the window's frame and the info line below the tree)
    const float gy = tabY + tabH + 18 * u, gh = py + ph - 96 * u - gy;
    const float arrowW = 40 * u, barW = 14 * u;
    const float gx = ix + arrowW, gw = iw - 2 * arrowW - barW - 8 * u;
    int rows = 1;
    for (const auto& n : cfg.nodes)
        if (n.tab == g_tab) rows = std::max(rows, n.row + 1);
    const float cellH = 120 * u, cellW = 150 * u;
    const int visRows = std::max(1, static_cast<int>(gh / cellH));
    const int visCols = std::max(1, static_cast<int>(gw / cellW));
    const int cols = maxCol[g_tab] + 1;
    // mouse wheel: up / down (with Shift: left / right)
    if (g_wheel) {
        if (GetAsyncKeyState(VK_SHIFT) & 0x8000) g_scroll -= g_wheel;
        else g_vscroll -= g_wheel;
        g_wheel = 0;
    }
    g_scroll = std::clamp(g_scroll, 0, std::max(0, cols - visCols));
    g_vscroll = std::clamp(g_vscroll, 0, std::max(0, rows - visRows));
    // scroll bar (right of the tree) when not every row fits
    if (rows > visRows) {
        const float bx = gx + gw + arrowW + 4 * u, by = gy, bh = visRows * cellH;
        Rect(bx, by, barW, bh, {0.45f, 0.32f, 0.18f, 0.35f});
        const float th = std::max(30 * u, bh * visRows / rows), ty = by + (bh - th) * g_vscroll / std::max(1, rows - visRows);
        Rect(bx, ty, barW, th, Inside(bx, by, barW, bh) ? Color{0.95f, 0.55f, 0.16f, 1} : Color{0.55f, 0.36f, 0.19f, 0.95f});
        if (g_click && Inside(bx, by, barW, bh)) g_vscroll += g_my < ty ? -visRows : g_my > ty + th ? visRows : 0;
        g_vscroll = std::clamp(g_vscroll, 0, std::max(0, rows - visRows));
    }
    // scroll arrows (and the arrow keys / Q E)
    auto arrow = [&](float ax, const char* label, int dir) {
        const bool can = dir < 0 ? g_scroll > 0 : g_scroll < cols - visCols;
        Text(label, ax + arrowW / 2, gy + gh / 2 - 20 * u, 1.6f * u, can ? ink : Color{0.6f, 0.5f, 0.4f, 0.6f}, 1);
        if (can && g_click && Inside(ax, gy, arrowW, gh)) g_scroll += dir;
    };
    arrow(ix, "<", -1);
    arrow(gx + gw, ">", 1);  // the scroll bar is right of it
    const float btn = std::min(cellH - 44 * u, 76 * u);
    auto center = [&](const Node& n, float& x, float& y) {
        x = gx + (n.col - g_scroll) * cellW + cellW / 2;
        y = gy + (n.row - g_vscroll) * cellH + btn / 2 + 4 * u;
    };
    auto rowShown = [&](const Node& n) { return n.row >= g_vscroll && n.row < g_vscroll + visRows; };
    auto visible = [&](const Node& n) { return rowShown(n) && n.col >= g_scroll && n.col < g_scroll + visCols; };
    // lines first
    for (const auto& n : cfg.nodes) {
        if (n.tab != g_tab || n.requires_.empty()) continue;
        const Node* r = FindNode(n.requires_[0]);
        if (!r || r->tab != g_tab || (!visible(n) && !visible(*r)) || !rowShown(n) || !rowShown(*r)) continue;
        float x1, y1, x2, y2;
        center(*r, x1, y1);
        center(n, x2, y2);
        x1 = std::clamp(x1, gx, gx + gw);
        x2 = std::clamp(x2, gx, gx + gw);
        const bool lit = prog.unlocked.count(r->key) > 0;
        const Color lc = lit ? orange : Color{0.45f, 0.36f, 0.27f, 0.8f};
        if (std::fabs(y1 - y2) < 0.5f) Rect(std::min(x1, x2), y1 - 2 * u, std::fabs(x2 - x1), 4 * u, lc);  // same row
        else Line(x1, y1, x2, y2, lc);
    }
    // skills
    const Node* hover = nullptr;
    for (const auto& n : cfg.nodes) {
        if (n.tab != g_tab || !visible(n)) continue;
        float cxn, cyn;
        center(n, cxn, cyn);
        const float bx = cxn - btn / 2, by = cyn - btn / 2;
        const bool done = prog.unlocked.count(n.key) > 0, can = !done && RequirementsMet(n);
        PL_Object* bt = done ? g_tex.btnDone : can ? g_tex.btnAvail : g_tex.btnLocked;
        if (bt) Tex(bt, bx, by, btn, btn);
        else Rect(bx, by, btn, btn, done ? Color{0.4f, 0.7f, 0.3f, 1} : can ? Color{0.35f, 0.55f, 0.85f, 1} : Color{0.55f, 0.52f, 0.5f, 1});
        const ItemInfo* icon = n.iconItem.empty() ? nullptr : Item(n.iconItem);
        if (icon && icon->thumb) {
            const float is = btn * 0.72f;
            Tex(icon->thumb, cxn - is / 2, cyn - is / 2, is, is, done || can ? Color{1, 1, 1, 1} : Color{0.45f, 0.45f, 0.45f, 0.85f});
        }
        TextFit(n.name, cxn, by + btn + 3 * u, 0.95f * u, cellW - 10 * u, done ? Color{0.15f, 0.4f, 0.08f, 1} : ink, 1);
        if (Inside(bx, by, btn, btn)) {
            hover = &n;
            Rect(bx, by, btn, 3 * u, orange);
            if (g_click) {
                if (done) Toast(n.name + " is already unlocked", 2000);
                else Toast(Unlock(n.key), 3000);
            }
        }
    }
    // info line for the skill under the mouse
    std::string info = "Click a blue skill to unlock it with a skill point.  Mouse wheel scrolls.  F2 / Esc closes.";
    if (hover) {
        const bool done = prog.unlocked.count(hover->key) > 0;
        info = hover->name + ": ";
        std::string items;
        for (const auto& i : hover->items) items += (items.empty() ? "" : ", ") + DisplayName(i);
        info += items;
        if (done) info += "  (unlocked)";
        else if (!RequirementsMet(*hover)) {
            const Node* r = FindNode(hover->requires_[0]);
            info += "  - needs " + (r ? r->name : hover->requires_[0]) + " first";
        } else {
            info += "  - costs " + std::to_string(hover->cost) + " point" + (hover->cost == 1 ? "" : "s");
        }
    }
    TextFit(info, px + pw / 2, py + ph - 52 * u, 1.0f * u, pw - 80 * u, cream, 1, true);
    (void)cream;
}

// Every frame: AHUD::ReceiveDrawHUD (ProcessEvent). The canvas is valid only during this call.
int OnProcessEvent(void*, PL_Object* self, PL_Object* fn, void* params) {
    if (fn != g_drawHudFn || !params || g_hud) return 0;
    if (!prog.loaded || !pl::LocalCharacter()) return 0;
    static const int ox = api->GetParamOffset(fn, "SizeX"), oy = api->GetParamOffset(fn, "SizeY");
    if (ox < 0 || oy < 0) return 0;
    g_sw = static_cast<float>(*reinterpret_cast<int32_t*>(static_cast<char*>(params) + ox));
    g_sh = static_cast<float>(*reinterpret_cast<int32_t*>(static_cast<char*>(params) + oy));
    if (g_sw < 100 || g_sh < 100) return 0;
    g_ui = g_sh / 1080.0f;
    g_hud = self;
    static bool said = false;
    if (!said) {
        said = true;
        pl::Logf(kName, "drawing on the HUD (%.0f x %.0f)", g_sw, g_sh);
    }
    if (g_menuOpen) {
        ReadMouse();
        DrawMenu();
    }
    DrawXpBar();
    g_hud = nullptr;
    return 0;
}

// ================= gameplay hooks =================
std::string FNameParam(PL_Object* fn, void* params, const char* name) {
    const int off = params ? api->GetParamOffset(fn, name) : -1;
    if (off < 0) return "";
    char b[128];
    return api->ReadFName(static_cast<char*>(params) + off, b, sizeof b) > 0 ? std::string(b) : std::string();
}

void SayLocked(const std::string& item, const Node* n, const char* what) {
    Toast(DisplayName(item) + " is locked - can't " + what + " it yet. Unlock " + (n ? n->name : "it") +
          " in the skill tree.", 3500);
}

int OnBuyItem(void*, PL_Object*, PL_Object* fn, void* params) {
    const std::string item = FNameParam(fn, params, "Item");
    const Node* n = nullptr;
    if (ItemLocked(item, &n)) {
        SayLocked(item, n, "buy");
        return 1;  // skip: nothing bought, no coins taken
    }
    return 0;
}

// Name of the item in the player's hand (Main_Character_PC:GetEquippedItem -> InventoryItem.RowName).
std::string EquippedItem() {
    PL_Object* pc = pl::LocalController();
    if (!pc) return "";
    PL_Object* fn = api->FindFunction(pc, "GetEquippedItem");
    PL_Object* st = api->FindObject("/Script/PumpkinOnline.InventoryItem");
    PL_PropertyInfo rowInfo;
    if (!fn || !st || api->GetParamsSize(fn) > 512 || api->GetPropertyInfo(st, "RowName", &rowInfo) != 0) return "";
    const int ret = api->GetParamOffset(fn, "ReturnValue");
    if (ret < 0) return "";
    pl::Call c(fn);
    c.Run(pc);  // the returned struct's strings stay allocated (a few bytes per call)
    char b[128];
    return api->ReadFName(c.buf + ret + rowInfo.offset, b, sizeof b) > 0 ? std::string(b) : std::string();
}

bool g_plantSkipped = false;
int OnPlaceSeedsPre(void*, PL_Object*, PL_Object*, void*) {
    g_plantSkipped = false;
    const std::string item = EquippedItem();
    const Node* n = nullptr;
    if (ItemLocked(item, &n)) {
        SayLocked(item, n, "plant");
        g_plantSkipped = true;
        return 1;
    }
    return 0;
}
int OnPlaceSeedsPost(void*, PL_Object*, PL_Object*, void*) {
    if (!g_plantSkipped) AddXp(cfg.xpPlant, "planting");
    return 0;
}

int OnHarvest(void*, PL_Object*, PL_Object*, void*) {
    AddXp(cfg.xpHarvest, "harvest");
    return 0;
}

// Carpentry: a recipe whose furniture item is locked shows as "missing ingredients".
int OnCarpentryHasPost(void*, PL_Object*, PL_Object* fn, void* params) {
    if (!params) return 0;
    const int rec = api->GetParamOffset(fn, "Recipe"), ret = api->GetParamOffset(fn, "ReturnValue");
    PL_Object* st = api->FindObject("/Script/PumpkinOnline.CarpentryRecipe");
    PL_PropertyInfo prod;
    if (rec < 0 || ret < 0 || !st || api->GetPropertyInfo(st, "ProducedFurnitureItem", &prod) != 0) return 0;
    char b[128];
    if (api->ReadFName(static_cast<char*>(params) + rec + prod.offset, b, sizeof b) <= 0) return 0;
    if (ItemLocked(b)) static_cast<uint8_t*>(params)[ret] = 0;
    return 0;
}

int OnNpcGift(void*, PL_Object*, PL_Object* fn, void* params) {
    const std::string item = FNameParam(fn, params, "Item");
    const Node* n = nullptr;
    if (!item.empty() && ItemLocked(item, &n)) {
        prog.gifted.insert(Lower(item));
        Save();
        Toast("Gift: " + DisplayName(item) + " is now unlocked for you!", 5000);
    }
    return 0;
}

// Selling: XP from the coins it earned (coins before vs after).
int g_coinsBefore = -1;
int Coins() {
    PL_Object* pc = pl::LocalController();
    PL_Object* fn = pc ? api->FindFunction(pc, "GetCoins") : nullptr;
    if (!fn) return -1;
    pl::Call c(fn);
    return c.Run(pc).Get<int32_t>("ReturnValue");
}
int OnSellPre(void*, PL_Object*, PL_Object*, void*) {
    g_coinsBefore = Coins();
    return 0;
}
int OnSellPost(void*, PL_Object*, PL_Object*, void*) {
    const int now = Coins();
    if (g_coinsBefore >= 0 && now > g_coinsBefore && cfg.xpPerCoins > 0)
        AddXp((now - g_coinsBefore) / cfg.xpPerCoins, "selling");
    g_coinsBefore = -1;
    return 0;
}

// ---------------- tick: keys, the save that is loaded ----------------
PL_Object* g_pc = nullptr;
ULONGLONG g_nextCheck = 0;

void OnTick(void*, float) {
    if (pl::KeyPressed(cfg.menuKey)) OpenMenu(!g_menuOpen);
    if (g_menuOpen) {
        if (pl::KeyPressed(VK_ESCAPE)) OpenMenu(false);
        if (pl::KeyPressed(VK_LEFT) || pl::KeyPressed('Q')) --g_scroll;
        if (pl::KeyPressed(VK_RIGHT) || pl::KeyPressed('E')) ++g_scroll;
        if (pl::KeyPressed(VK_UP) || pl::KeyPressed('W')) --g_vscroll;
        if (pl::KeyPressed(VK_DOWN) || pl::KeyPressed('S')) ++g_vscroll;
        if (pl::KeyPressed(VK_PRIOR)) g_vscroll -= 3;
        if (pl::KeyPressed(VK_NEXT)) g_vscroll += 3;
        if (!pl::LocalCharacter()) OpenMenu(false);
    }
    if (GetTickCount64() < g_nextCheck) return;
    g_nextCheck = GetTickCount64() + 1000;
    PL_Object* pc = pl::LocalController();
    if (!pc || !pl::LocalCharacter()) return;
    if (!g_font && !cfg.font.empty() && api->version >= 4) {
        static bool triedFont = false;
        if (!triedFont) { triedFont = true; g_font = api->LoadObject(cfg.font.c_str()); }
    }
    char slot[256] = "";
    if (const auto* s = pl::Field<char>(pc, "CurrentSaveSlot")) api->ReadFString(s, slot, sizeof slot);
    if (pc == g_pc && prog.loaded && prog.slot == slot) return;
    if (!slot[0] || strcmp(slot, "-1") == 0) return;  // not set yet (still loading)
    g_pc = pc;
    if (g_items.empty() && ReadItemRows(pc)) {
        pl::Logf(kName, "%zu items in the game", g_items.size());
        if (cfg.autoSeeds) MakeSeedNodes();
        LayoutOwnNodes();
        DumpItems();
    }
    LoadProgress(slot);
}

void CmdSkills(void*, const char*) {
    pl::Logf(kName, "%s", Status().c_str());
    for (int t = 0; t < TabCount; ++t) {
        std::string line;
        for (const auto& n : cfg.nodes)
            if (n.tab == t) line += (line.empty() ? "" : ", ") + n.key + (prog.unlocked.count(n.key) ? "*" : "");
        if (!line.empty()) pl::Logf(kName, "%s: %s", kTabNames[t], line.c_str());
    }
}
void CmdUnlock(void*, const char* args) { pl::Logf(kName, "%s", Unlock(args ? args : "").c_str()); }
void CmdXp(void*, const char* args) { AddXp(atof(args ? args : "0"), "console"); }
void CmdDump(void*, const char*) { DumpItems(); }
}  // namespace

extern "C" __declspec(dllexport) int PL_ModInit(const PL_API* a, const char* modDir) {
    api = a;
    if (api->version < 3) return 1;
    pl::Init(api);
    g_modDir = modDir;
    const std::string ini = g_modDir + "\\skills.ini";
    cfg.menuKey = pl::IniKey(ini, "Keys", "SkillMenu", cfg.menuKey);
    cfg.barScale = pl::IniFloat(ini, "XpBar", "PixelSize", cfg.barScale);
    cfg.barBottom = pl::IniFloat(ini, "XpBar", "BottomGap", cfg.barBottom);
    cfg.textScale = std::clamp(pl::IniFloat(ini, "Menu", "TextSize", cfg.textScale), 0.5f, 4.0f);
    char buf[260];
    GetPrivateProfileStringA("Menu", "Background", cfg.bgTex.c_str(), buf, sizeof buf, ini.c_str());
    cfg.bgTex = buf;
    GetPrivateProfileStringA("Menu", "Font", cfg.font.c_str(), buf, sizeof buf, ini.c_str());
    cfg.font = buf;
    LoadConfig();
    g_barEmpty = LoadPixmap(ModDir() / "art" / "xp_bar_empty.png");
    g_barFull = LoadPixmap(ModDir() / "art" / "xp_bar_full.png");
    g_drawHudFn = api->FindObject("/Script/Engine.HUD:ReceiveDrawHUD");
    if (!g_drawHudFn) pl::Logf(kName, "WARNING: HUD draw event not found - no XP bar / menu");
    api->HookProcessEvent(OnProcessEvent, nullptr, nullptr);
    api->HookFunction(kBuyItem, OnBuyItem, nullptr, nullptr);
    api->HookFunction(kPlaceSeeds, OnPlaceSeedsPre, OnPlaceSeedsPost, nullptr);
    api->HookFunction(kHarvest, OnHarvest, nullptr, nullptr);
    api->HookFunction(kCarpentryHas, nullptr, OnCarpentryHasPost, nullptr);
    api->HookFunction(kNpcGift, OnNpcGift, nullptr, nullptr);
    api->HookFunction(kSellItem, OnSellPre, OnSellPost, nullptr);
    api->HookFunction(kShippingBin, OnSellPre, OnSellPost, nullptr);
    api->HookFunction(kSellAnimal, OnSellPre, OnSellPost, nullptr);
    api->AddConsoleCommand(kName, "skills", "skill tree: list skills (* = unlocked)", CmdSkills, nullptr);
    api->AddConsoleCommand(kName, "unlock", "skill tree: unlock a skill with a skill point", CmdUnlock, nullptr);
    api->AddConsoleCommand(kName, "skillxp", "skill tree: add XP (testing)", CmdXp, nullptr);
    api->AddConsoleCommand(kName, "skilldump", "write items.txt / tree.txt in the mod folder", CmdDump, nullptr);
    api->OnTick(OnTick, nullptr);
    pl::Logf(kName, "ready: F2 skill tree, XP bar at the bottom (keys in skills.ini)%s",
             api->version < 4 ? " - loader older than API v4: no game textures in the menu" : "");
    return 0;
}
