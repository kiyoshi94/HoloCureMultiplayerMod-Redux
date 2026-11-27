#include <WS2tcpip.h>
#include "TeamOverview.h"
#include "TeamRunStats.h"
#include "TeamRevives.h"
#include "CodeEvents.h"
#include "CommonFunctions.h"
#include "ModuleMain.h"
#include "ScriptFunctions.h"
#include "NetworkFunctions.h"
#include "steam/steam_api.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <string>
#include <string_view>
#include <set>
#include <vector>

extern bool isSteamInitialized;
extern std::unordered_map<uint32_t, uint64> clientIDToSteamIDMap;

namespace TeamOverview {
namespace {
using Json = nlohmann::json;
using YYTK::RValue;
bool visible = true, active = false;
DWORD gameThread = 0;
unsigned refresh = 0;
int managerID = -1;
Json rows = Json::array();
Json remoteRows = Json::array();
ULONGLONG remoteReceived = 0;
bool remoteAvailable = false;
constexpr int maximumSprite = 65535;
constexpr int cyan = 0xF5DA80, primary = 0xF4EFE7, secondary = 0xC7B8A8;
constexpr double cardWidth = 152, cardHeight = 73, cardGap = 7;

bool onThread() { return gameThread && gameThread == GetCurrentThreadId(); }

bool number(const RValue& value, double& result) {
    if (value.m_Kind != YYTK::VALUE_REAL && value.m_Kind != YYTK::VALUE_INT32 &&
        value.m_Kind != YYTK::VALUE_INT64) return false;
    result = value.ToDouble();
    return std::isfinite(result);
}

bool field(const RValue& owner, const char* name, RValue& output) {
    const bool structure = g_ModuleInterface->CallBuiltin("is_struct", {owner}).ToBoolean();
    if (!g_ModuleInterface->CallBuiltin(structure ? "variable_struct_exists" : "variable_instance_exists",
        {owner, name}).ToBoolean()) return false;
    output = g_ModuleInterface->CallBuiltin(structure ? "variable_struct_get" : "variable_instance_get", {owner, name});
    return true;
}

std::string shortText(std::string text, size_t cap = 72) {
    for (auto& ch : text) if (static_cast<unsigned char>(ch) < 32 || ch == '#') ch = ' ';
    if (text.size() <= cap) return text;
    size_t end = cap;
    while (end && (static_cast<unsigned char>(text[end]) & 0xC0) == 0x80) --end;
    return text.substr(0, end) + "...";
}

std::string displayID(const std::string& id) {
    std::string out;
    for (size_t i = 0; i < id.size() && out.size() < 80; ++i) {
        const unsigned char c = static_cast<unsigned char>(id[i]);
        if (c == '_') out += ' ';
        else {
            if (i && c >= 'A' && c <= 'Z' && id[i - 1] >= 'a' && id[i - 1] <= 'z') out += ' ';
            out += static_cast<char>(c);
        }
    }
    return shortText(out, 64);
}

std::string format(const Json& value) {
    if (!value.is_number()) return "?";
    char text[48]{};
    std::snprintf(text, sizeof(text), "%.0f", value.get<double>());
    return text;
}

Json stat(const RValue& instance, const char* name) {
    RValue value;
    double result = 0;
    return field(instance, name, value) && number(value, result) ? Json(result) : Json(nullptr);
}

int assetID(const RValue& value) {
    if (value.m_Kind == YYTK::VALUE_REF) {
        const auto index = static_cast<std::uint32_t>(value.m_i64);
        return index <= maximumSprite ? static_cast<int>(index) : -1;
    }
    double index = 0;
    return number(value, index) && index >= 0 && index <= maximumSprite && std::floor(index) == index
        ? static_cast<int>(index) : -1;
}

int spriteField(const RValue& object, const char* key) {
    if (object.m_Kind != YYTK::VALUE_OBJECT) return -1;
    RValue sprite;
    return field(object, key, sprite) ? assetID(sprite) : -1;
}

RValue catalogEntry(const std::unordered_map<uint32_t, RValue>& catalog, uint32_t player, const RValue& key) {
    const auto found = catalog.find(player);
    if (found == catalog.end()) return {};
    return g_ModuleInterface->CallBuiltin("ds_map_find_value", {found->second, key});
}

int itemIcon(uint32_t player, const RValue& key, const RValue& entry, bool weapon) {
    if (const int direct = spriteField(entry, "optionIcon"); direct >= 0) return direct;
    if (!weapon) return -1;
    const auto attack = catalogEntry(playerAttackIndexMapMap, player, key);
    RValue config;
    return attack.m_Kind == YYTK::VALUE_OBJECT && field(attack, "config", config) ? spriteField(config, "optionIcon") : -1;
}

int portrait(const std::string& character) {
    if (character.empty()) return -1;
    const auto catalog = g_ModuleInterface->CallBuiltin("variable_global_get", {"characterData"});
    if (catalog.m_Kind != YYTK::VALUE_REF && catalog.m_Kind != YYTK::VALUE_REAL &&
        catalog.m_Kind != YYTK::VALUE_INT32 && catalog.m_Kind != YYTK::VALUE_INT64) return -1;
    const auto data = g_ModuleInterface->CallBuiltin("ds_map_find_value", {catalog, character.c_str()});
    return spriteField(data, "port");
}

enum class Inventory { Weapons, Items, Skills };
Json inventory(const std::unordered_map<uint32_t, RValue>& map, uint32_t player, Inventory kind) {
    const bool weapon = kind == Inventory::Weapons;
    Json result = {{"available", false}, {"entries", Json::array()}, {"truncated", false}};
    const auto found = map.find(player);
    if (found == map.end() || !g_ModuleInterface->CallBuiltin("is_struct", {found->second}).ToBoolean()) {
        result["text"] = "Unavailable";
        return result;
    }
    // InitializeCharacter creates items/perks as empty acquired structs; their
    // uppercase ITEMS/PERKS counterparts are catalogs and must not be enumerated.
    // Weapons include unacquired definitions at level 0. Native AddItem puts
    // acquired item keys in items. Their icon and zero-based level live in
    // the per-player ITEMS catalog. The native HUD adds one for display.
    const auto names = g_ModuleInterface->CallBuiltin("variable_struct_get_names", {found->second});
    const int total = g_ModuleInterface->CallBuiltin("array_length", {names}).ToInt32();
    size_t unknown = 0;
    std::string text;
    for (int index = 0; index < total && index < 64; ++index) {
        const auto key = names[index];
        if (key.m_Kind != YYTK::VALUE_STRING) { ++unknown; continue; }
        const auto id = shortText(std::string(key.ToString()), 48);
        const auto entry = g_ModuleInterface->CallBuiltin("variable_struct_get", {found->second, key});
        const auto definition = kind == Inventory::Items ? catalogEntry(playerItemsMapMap, player, key) : entry;
        double level = 0;
        RValue stored;
        const bool known = (definition.m_Kind == YYTK::VALUE_OBJECT &&
            field(definition, "level", stored) && number(stored, level)) ||
            (kind == Inventory::Skills && number(entry, level));
        if (!known) { ++unknown; continue; }
        if (kind == Inventory::Items) level += 1;
        if (level <= 0) continue;
        if (result["entries"].size() == 8) { result["truncated"] = true; continue; }
        Json row = {{"id", id}, {"level", level}};
        if (kind != Inventory::Skills) {
            const int icon = itemIcon(player, key, definition, weapon);
            if (icon >= 0) row["icon"] = icon;
        }
        result["entries"].push_back(std::move(row));
        if (!text.empty()) text += ", ";
        text += displayID(id) + " Lv" + format(level);
    }
    result["available"] = true;
    result["truncated"] = result["truncated"] == true || total > 64;
    result["unknown_entries"] = unknown;
    if (text.empty()) text = unknown ? "Unavailable (entry format)" : (total > 64 ? "None in shown entries" : "None yet");
    if (result["truncated"] == true) text += " (+ more entries)";
    if (unknown && !result["entries"].empty()) text += " (some unavailable)";
    result["text"] = shortText(text, 180);
    return result;
}

void capture() {
    rows = Json::array();
    std::vector<uint32_t> ids;
    for (const auto& entry : playerMap) {
        ids.push_back(entry.first);
        std::sort(ids.begin(), ids.end());
        if (ids.size() > 4) ids.pop_back();
    }
    for (const auto id : ids) {
        const auto player = playerMap.find(id);
        if (player == playerMap.end()) continue;
        const bool live = g_ModuleInterface->CallBuiltin("instance_exists", {player->second}).ToBoolean();
        Json row = {{"player_id", id}, {"live", live}, {"name", PlayerName(id)}, {"character", "Unavailable"}};
        row["downed"] = TeamRevives::IsDowned(id);
        const auto lobby = lobbyPlayerDataMap.find(id);
        if (lobby != lobbyPlayerDataMap.end()) {
            if (!lobby->second.charName.empty()) row["character"] = displayID(lobby->second.charName);
            if (isHost) {
                const int icon = portrait(lobby->second.charName);
                if (icon >= 0) row["portrait"] = icon;
            }
        }
        for (const auto* name : {"currentHP", "HP", "SPD", "specialMeter", "specCD"})
            row[name] = live ? stat(player->second, name) : Json(nullptr);
        if (row["downed"] == true) row["currentHP"] = 0;
        if (live) {
            RValue name;
            if (field(player->second, "charName", name) && name.m_Kind == YYTK::VALUE_STRING)
                row["character"] = shortText(std::string(name.ToString()), 64);
        }
        if (isHost && live) {
            row["weapons"] = inventory(playerWeaponMap, id, Inventory::Weapons);
            row["items"] = inventory(playerItemsMap, id, Inventory::Items);
            row["skills"] = inventory(playerPerksMap, id, Inventory::Skills);
        } else {
            const Json unavailable = {{"available", false}, {"text", isHost ? "Player unavailable" : "Waiting for host snapshot"}};
            row["weapons"] = row["items"] = row["skills"] = unavailable;
        }
        rows.push_back(row);
    }
}

void text(double x, double y, const std::string& value, double width, double scale, int tint) {
    std::string shown = shortText(value, 240);
    // Clip at UTF-8 character boundaries to preserve a single readable GUI line.
    for (int tries = 0; tries < 240 && shown.size() > 3 &&
        g_ModuleInterface->CallBuiltin("string_width", {shown.c_str()}).ToDouble() * scale > width; ++tries) {
        if (shown.ends_with("...")) shown.resize(shown.size() - 3);
        size_t end = shown.size() - 1;
        while (end && (static_cast<unsigned char>(shown[end]) & 0xC0) == 0x80) --end;
        shown.resize(end);
        shown += "...";
    }
    g_ModuleInterface->CallBuiltin("draw_set_color", {0x000000});
    g_ModuleInterface->CallBuiltin("draw_text_transformed", {x + 1, y + 1, shown.c_str(), scale, scale, 0});
    g_ModuleInterface->CallBuiltin("draw_set_color", {tint});
    g_ModuleInterface->CallBuiltin("draw_text_transformed", {x, y, shown.c_str(), scale, scale, 0});
}

struct DrawState {
    RValue color, alpha, font, horizontal, vertical;
    DrawState() : color(g_ModuleInterface->CallBuiltin("draw_get_color", {})),
        alpha(g_ModuleInterface->CallBuiltin("draw_get_alpha", {})),
        font(g_ModuleInterface->CallBuiltin("draw_get_font", {})),
        horizontal(g_ModuleInterface->CallBuiltin("draw_get_halign", {})),
        vertical(g_ModuleInterface->CallBuiltin("draw_get_valign", {})) {}
    ~DrawState() {
        g_ModuleInterface->CallBuiltin("draw_set_color", {color});
        g_ModuleInterface->CallBuiltin("draw_set_alpha", {alpha});
        g_ModuleInterface->CallBuiltin("draw_set_font", {font});
        g_ModuleInterface->CallBuiltin("draw_set_halign", {horizontal});
        g_ModuleInterface->CallBuiltin("draw_set_valign", {vertical});
    }
};

void color(int value) { g_ModuleInterface->CallBuiltin("draw_set_color", {value}); }

void rectangle(double x, double y, double w, double h, int tint) {
    color(tint);
    g_ModuleInterface->CallBuiltin("draw_rectangle", {x, y, x + w, y + h, false});
}

struct SpriteSize { double width = 0, height = 0; };
std::unordered_map<int, SpriteSize> spriteSizes;

bool drawIcon(const Json& entry, const char* key, double x, double y, double size) {
    const int sprite = entry.value(key, -1);
    if (sprite < 0 || sprite == sprEmptyIndex) return false;
    auto [found, added] = spriteSizes.try_emplace(sprite);
    auto& dimensions = found->second;
    if (added && g_ModuleInterface->CallBuiltin("sprite_exists", {sprite}).ToBoolean()) {
        dimensions.width = g_ModuleInterface->CallBuiltin("sprite_get_width", {sprite}).ToDouble();
        dimensions.height = g_ModuleInterface->CallBuiltin("sprite_get_height", {sprite}).ToDouble();
    }
    if (dimensions.width <= 0 || dimensions.height <= 0) return false;
    const double scale = size / (std::max)(dimensions.width, dimensions.height);
    const double w = dimensions.width * scale, h = dimensions.height * scale;
    g_ModuleInterface->CallBuiltin("draw_sprite_stretched", {sprite, 0, std::round(x + (size - w) / 2),
        std::round(y + (size - h) / 2), std::round(w), std::round(h)});
    return true;
}

double ratio(const Json& value, const Json& maximum) {
    if (!value.is_number() || !maximum.is_number() || maximum.get<double>() <= 0) return 0;
    return std::clamp(value.get<double>() / maximum.get<double>(), 0.0, 1.0);
}

void bar(double x, double y, double width, double fill, int tint) {
    rectangle(x, y, width, 4, 0x44332B);
    const double filled = std::round(width * fill);
    if (filled > 0) rectangle(x, y, filled, 4, tint);
}

void drawInventory(const Json& group, const char* empty, double x, double y) {
    const auto entries = group.find("entries");
    if (entries == group.end() || entries->empty()) {
        text(x, y + 4, group.value("available", false) ? empty : "Syncing build...", cardWidth - 10, 0.8, secondary);
        return;
    }
    double slot = x;
    for (const auto& entry : *entries) {
        if (!drawIcon(entry, "icon", slot + 1, y + 1, 13))
            text(slot + 2, y + 2, displayID(entry["id"].get<std::string>()), 12, 0.76, secondary);
        const auto level = format(entry["level"]);
        const double labelWidth = std::clamp(g_ModuleInterface->CallBuiltin("string_width", {level.c_str()}).ToDouble() * 0.78 + 2, 5.0, 14.0);
        text(slot + 16 - labelWidth, y + 9, level, labelWidth - 1, 0.78, 0x7BE5FF);
        slot += 17;
    }
}

bool coveredByMenu(CInstance* manager) {
    if (!manager || IsWaitingForParty() || TeamRunStats::IsVisible() || (!isHost && (isClientPaused || hasHostPaused)))
        return true;
    for (const auto flag : {GML_paused, GML_leveled, GML_gotBox, GML_gotAnvil, GML_gotGoldenAnvil,
        GML_gotSticker, GML_gameOvered, GML_gameWon, GML_gameDone}) {
        const auto value = getInstanceVariable(manager, flag);
        double numeric = 0;
        if ((value.m_Kind == YYTK::VALUE_BOOL && value.ToBoolean()) || (number(value, numeric) && numeric != 0))
            return true;
    }
    return false;
}
}

std::string PlayerName(std::uint32_t id) {
    if (isSteamInitialized && isHost && SteamFriends()) {
        const char* name = nullptr;
        if (id == 0) name = SteamFriends()->GetPersonaName();
        else if (const auto steam = clientIDToSteamIDMap.find(id); steam != clientIDToSteamIDMap.end() && steam->second)
            name = SteamFriends()->GetFriendPersonaName(CSteamID(steam->second));
        if (name && *name && std::string_view(name) != "[unknown]") return shortText(name, 48);
    }
    const auto seat = lobbyPlayerDataMap.find(id);
    if (seat != lobbyPlayerDataMap.end() && !seat->second.playerName.empty() && seat->second.playerName != std::to_string(id))
        return shortText(seat->second.playerName, 48);
    return "P" + std::to_string(id);
}

void Tick() {
    if (!gameThread) gameThread = GetCurrentThreadId();
    if (!onThread() || !g_ModuleInterface) return;
    try {
        active = hasConnected && !playerMap.empty() &&
            g_ModuleInterface->CallBuiltin("instance_number", {objPlayerManagerIndex}).ToInt32() == 1;
        if (!active) { rows = Json::array(); managerID = -1; refresh = 0; ResetRemoteSession(); return; }
        const auto manager = g_ModuleInterface->CallBuiltin("instance_find", {objPlayerManagerIndex, 0});
        const int id = g_ModuleInterface->CallBuiltin("variable_instance_get", {manager, "id"}).ToInt32();
        if (managerID != -1 && managerID != id) { rows = Json::array(); ResetRemoteSession(); }
        managerID = id;
        if (!IsWaitingForParty() && g_ModuleInterface->CallBuiltin("keyboard_check_pressed", {117}).ToBoolean()) SetVisible(!visible); // F6
        // Paused native menus deactivate the world; keep its last valid build.
        if (isHost && !rows.empty() && g_ModuleInterface->CallBuiltin("variable_instance_get", {manager, "paused"}).ToBoolean()) {
            refresh = 30; return;
        }
        if (++refresh >= 30 || rows.empty()) {
            capture();
            if (!isHost && remoteAvailable && GetTickCount64() - remoteReceived <= 2000)
                rows = remoteRows;
            refresh = 0;
        }
    } catch (...) { rows = Json::array(); }
}

void Draw(CInstance* manager) {
    if (!onThread() || !visible || !active || rows.empty()) return;
    try {
        if (coveredByMenu(manager)) return;
        const double width = g_ModuleInterface->CallBuiltin("display_get_gui_width", {}).ToDouble();
        const double height = g_ModuleInterface->CallBuiltin("display_get_gui_height", {}).ToDouble();
        if (!std::isfinite(width) || !std::isfinite(height) || width < 320 || height < 240) return;
        std::array<const Json*, 3> teammates{};
        size_t count = 0;
        for (const auto& row : rows) {
            if (row["player_id"] == clientID || count == teammates.size()) continue;
            teammates[count++] = &row;
        }
        if (!count) return;
        DrawState previous;
        const double x = std::floor(width - cardWidth - 8);
        const double gap = std::clamp((height - count * cardHeight - 8.0) / 2.0, 1.0, cardGap);
        const double totalHeight = (cardHeight + gap) * count - gap;
        const double y = std::floor((std::max)(8.0, (height - totalHeight) / 2));
        static const int font = assetID(g_ModuleInterface->CallBuiltin("asset_get_index", {"englishPixel"}));
        g_ModuleInterface->CallBuiltin("draw_set_font", {font});
        g_ModuleInterface->CallBuiltin("draw_set_halign", {0});
        g_ModuleInterface->CallBuiltin("draw_set_valign", {0});
        for (size_t index = 0; index < count; ++index) {
            const auto& row = *teammates[index];
            const auto id = row["player_id"].get<uint32_t>();
            const bool downed = TeamRevives::IsDowned(id);
            const double top = y + (cardHeight + gap) * index;
            g_ModuleInterface->CallBuiltin("draw_set_alpha", {downed ? 0.58 : 1.0});
            text(x + 5, top + 2, row["name"].get<std::string>(), cardWidth - 10, 1.0, cyan);
            if (!drawIcon(row, "portrait", x + 5, top + 15, 22))
                text(x + 9, top + 21, "P" + std::to_string(id), 17, 0.9, secondary);
            const double statsX = x + 32;
            const double statsWidth = cardWidth - 37;
            const auto actor = playerMap.find(id);
            double currentHP = 0;
            const auto hp = downed ? Json(0) : actor != playerMap.end() &&
                number(getInstanceVariable(actor->second, GML_currentHP), currentHP) ? Json(currentHP) : row["currentHP"];
            const auto maxHP = row["HP"];
            text(statsX, top + 15, downed ? "Spectating" : "HP " + format(hp) + "/" + format(maxHP), statsWidth, 0.9, primary);
            bar(statsX, top + 24, statsWidth, ratio(hp, maxHP), 0x82E160);
            double meter = 0;
            const auto charge = actor != playerMap.end() &&
                number(getInstanceVariable(actor->second, GML_specialMeter), meter) ? Json(meter) : row["specialMeter"];
            const auto capacity = row.value("specCD", Json(nullptr));
            const double special = ratio(charge, capacity);
            text(statsX, top + 30, special >= 1 && !downed ? "READY" : "SP", 26, 0.82, secondary);
            bar(statsX + 28, top + 32, statsWidth - 28, downed ? 0 : special, cyan);
            drawInventory(row["weapons"], "No weapons", x + 5, top + 39);
            drawInventory(row["items"], "No items", x + 5, top + 56);
        }
    } catch (...) {}
}

void SetVisible(bool value) { if (onThread()) visible = value; }
bool IsVisible() { return onThread() && visible && active; }
Json Snapshot() { return {{"visible", IsVisible()}, {"active", active}, {"player_cap", 4},
    {"inventory_source", isHost ? "host" : (remoteAvailable && GetTickCount64() - remoteReceived <= 2000 ? "host_snapshot" : "pending")}, {"rows", rows}}; }

bool ValidateRemote(const Json& snapshot) {
    if (!onThread() || isHost || !hasConnected || !snapshot.is_object() ||
        !snapshot.contains("active") || !snapshot["active"].is_boolean() ||
        !snapshot.contains("rows") || !snapshot["rows"].is_array() || snapshot["rows"].size() > 4) return false;
    if (!snapshot["active"].get<bool>()) return snapshot["rows"].empty();
    std::set<uint32_t> ids;
    for (const auto& row : snapshot["rows"]) {
        if (!row.is_object() || !row.contains("player_id") || !row["player_id"].is_number_unsigned() ||
            row["player_id"].get<uint64_t>() > UINT32_MAX || !row.contains("live") || !row["live"].is_boolean()) return false;
        const auto id = row["player_id"].get<uint32_t>();
        if (!ids.insert(id).second || lobbyPlayerDataMap.find(id) == lobbyPlayerDataMap.end()) return false;
        if (row.contains("portrait") && (!row["portrait"].is_number_unsigned() ||
            row["portrait"].get<std::uint64_t>() > maximumSprite)) return false;
        if (row.contains("specCD") && !row["specCD"].is_null() &&
            (!row["specCD"].is_number() || !std::isfinite(row["specCD"].get<double>()))) return false;
        for (const auto* name : {"name", "character"})
            if (!row.contains(name) || !row[name].is_string() || row[name].get_ref<const std::string&>().size() > 128) return false;
        for (const auto* name : {"currentHP", "HP", "SPD", "specialMeter"}) {
            if (!row.contains(name) || (!row[name].is_null() &&
                (!row[name].is_number() || !std::isfinite(row[name].get<double>())))) return false;
        }
        for (const auto* name : {"weapons", "items", "skills"}) {
            if (!row.contains(name)) return false;
            const auto& group = row[name];
            if (!group.is_object() || !group.contains("available") || !group["available"].is_boolean() ||
                !group.contains("text") || !group["text"].is_string() || group["text"].get_ref<const std::string&>().size() > 256) return false;
            if (group.contains("entries")) {
                if (!group["entries"].is_array() || group["entries"].size() > 8) return false;
                for (const auto& entry : group["entries"]) {
                    if (!entry.is_object() || !entry.contains("id") || !entry["id"].is_string() ||
                        entry["id"].get_ref<const std::string&>().size() > 64 || !entry.contains("level") ||
                        !entry["level"].is_number() || !std::isfinite(entry["level"].get<double>()) || entry["level"].get<double>() <= 0) return false;
                    if (entry.contains("icon") && (!entry["icon"].is_number_unsigned() ||
                        entry["icon"].get<std::uint64_t>() > maximumSprite)) return false;
                }
            }
        }
    }
    if (ids.empty() || ids.find(0) == ids.end() || ids.find(static_cast<uint32_t>(clientID)) == ids.end()) return false;
    return true;
}

bool ApplyRemote(const Json& snapshot) {
    if (!ValidateRemote(snapshot)) return false;
    if (!snapshot["active"].get<bool>()) { ResetRemoteSession(); return true; }
    remoteRows = snapshot["rows"];
    // Names are content, never formatting directives to GameMaker's draw_text.
    for (auto& row : remoteRows) {
        row["name"] = shortText(row["name"].get<std::string>(), 48);
        row["character"] = shortText(row["character"].get<std::string>(), 64);
        for (const auto* name : {"weapons", "items", "skills"})
            row[name]["text"] = shortText(row[name]["text"].get<std::string>(), 180);
    }
    remoteReceived = GetTickCount64();
    remoteAvailable = true;
    rows = remoteRows;
    return true;
}

void ResetRemoteSession() {
    if (!onThread()) return;
    remoteAvailable = false;
    remoteReceived = 0;
    remoteRows = Json::array();
    spriteSizes.clear();
    if (!isHost) rows = Json::array();
}
}
