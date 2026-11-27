#include <WinSock2.h>
#include "TeamLoot.h"
#include "ModuleMain.h"
#include "ScriptFunctions.h"
#include "CodeEvents.h"
#include "NetworkFunctions.h"
#include "TeamOverview.h"
#include "TeamRunStats.h"
#include "TeamRevives.h"
#include "TeamSync.h"
#include <algorithm>
#include <climits>
#include <cmath>
#include <string>
#include <vector>

extern std::unordered_map<std::uint32_t, uint64> clientIDToSteamIDMap;

namespace TeamLoot {
namespace {
using Json = nlohmann::json;
using YYTK::RValue;
DWORD gameThread = 0;
Model::Router router;
Json remote = {{"schema", 1}, {"run", std::uint64_t(0)}, {"active", false},
    {"preferences", Json::array()}, {"interaction", nullptr}, {"claimed_world_count", 0u}};
struct PendingPass {
    std::uint64_t run = 0, ticket = 0;
    ULONGLONG since = 0;
};
std::optional<PendingPass> pendingPass;
bool pickerOpen = false, consumePress = false;
std::size_t selectedRecipient = 0;
std::string error;

bool thread() {
    if (!gameThread) gameThread = GetCurrentThreadId();
    return gameThread == GetCurrentThreadId();
}
bool stage() {
    if (!hasConnected || !g_ModuleInterface || playerMap.empty() || objPlayerManagerIndex < 0) return false;
    RValue room;
    return Aurie::AurieSuccess(g_ModuleInterface->GetBuiltin("room", nullptr, NULL_INDEX, room)) &&
        room.ToInt32() != rmTitle && g_ModuleInterface->CallBuiltin("instance_number", {objPlayerManagerIndex}).ToInt32() == 1;
}
int engineID(const RValue& instance, const char* name) {
    const auto value = g_ModuleInterface->CallBuiltin("variable_instance_get", {instance, name});
    if (value.m_Kind == YYTK::VALUE_REF) return value.ToInt32();
    if (value.m_Kind != YYTK::VALUE_REAL && value.m_Kind != YYTK::VALUE_INT32 && value.m_Kind != YYTK::VALUE_INT64) return -1;
    const double number = value.ToDouble();
    return std::isfinite(number) && number >= 0 && number <= INT_MAX && std::floor(number) == number ? static_cast<int>(number) : -1;
}
std::string safeName(std::string value) {
    for (char& c : value) if (static_cast<unsigned char>(c) < 32 || c == '#') c = ' ';
    if (value.size() > 48) {
        std::size_t end = 48;
        while (end && (static_cast<unsigned char>(value[end]) & 0xC0) == 0x80) --end;
        value.resize(end);
    }
    return value;
}
std::vector<std::uint32_t> members() {
    std::vector<std::uint32_t> ids;
    for (const auto& row : lobbyPlayerDataMap) {
        const auto player = playerMap.find(row.first);
        // Native reward menus deactivate world actors. Roster ownership remains
        // valid throughout that pause, including retained spectator actors.
        if (player == playerMap.end()) continue;
        // Retained spectator actors are deliberately not filtered by CanAct.
        if (isHost && row.first != 0 && clientIDToSteamIDMap.find(row.first) == clientIDToSteamIDMap.end()) continue;
        ids.push_back(row.first);
        if (ids.size() > Model::PartyCap) return {};
    }
    std::sort(ids.begin(), ids.end());
    return ids;
}
void prepare() {
    const auto run = TeamRunStats::RunOrdinal();
    if (isHost && router.Run() != run) {
        router.Reset(run);
        pendingPass.reset();
        pickerOpen = consumePress = false;
        error.clear();
    }
    if (isHost) {
        const auto ids = members();
        if (!ids.empty()) router.SetMembers(ids);
    }
}
const char* kindName(Kind kind) {
    switch (kind) { case Kind::Box: return "box"; case Kind::Anvil: return "anvil"; case Kind::GoldenAnvil: return "golden_anvil";
        case Kind::Stamp: return "stamp"; }
    return "unknown";
}
const char* phaseName(Model::Phase phase) {
    switch (phase) { case Model::Phase::Reserved: return "reserved"; case Model::Phase::Offered: return "offered";
        case Model::Phase::Consumed: return "consumed"; case Model::Phase::Closed: return "closed"; }
    return "unknown";
}
Json interactionJson() {
    const auto& current = router.Current();
    if (!current) return nullptr;
    const auto& t = current->ticket;
    return {{"run", t.run}, {"ticket", t.id}, {"preference_revision", t.revision},
        {"opener", t.opener}, {"recipient", t.recipient}, {"world_instance", t.world_instance},
        {"kind", kindName(t.kind)}, {"phase", phaseName(current->phase)},
        {"reward_count", current->reward_count}, {"consumed_mask", current->consumed_mask}};
}
bool unsignedValue(const Json& value, std::uint64_t maximum) {
    return value.is_number_unsigned() && value.get<std::uint64_t>() <= maximum;
}

struct OpenReward {
    std::uint64_t run, ticket, revision;
    std::uint32_t owner;
};

std::optional<OpenReward> openReward() {
    if (!hasConnected) return {};
    if (isHost) {
        const auto& interaction = router.Current();
        if (!interaction || interaction->phase != Model::Phase::Offered || interaction->consumed_mask) return {};
        const auto& ticket = interaction->ticket;
        return OpenReward{ticket.run, ticket.id, ticket.revision, ticket.recipient};
    }
    const auto& interaction = remote["interaction"];
    if (interaction.is_null() || interaction["phase"] != "offered" || interaction["consumed_mask"] != 0) return {};
    return OpenReward{interaction["run"].get<std::uint64_t>(), interaction["ticket"].get<std::uint64_t>(),
        interaction["preference_revision"].get<std::uint64_t>(), interaction["recipient"].get<std::uint32_t>()};
}

std::vector<std::uint32_t> recipients() {
    auto result = members();
    std::erase(result, static_cast<std::uint32_t>(clientID));
    return result;
}

std::string recipientName(std::uint32_t id) {
    if (!isHost) for (const auto& row : remote["preferences"]) {
        if (row["player_id"] == id) return safeName(row["name"].get<std::string>());
    }
    return safeName(TeamOverview::PlayerName(id));
}

struct Point { double x, y; };
struct Bounds {
    double x, y, width, height;
    bool Contains(Point point) const {
        return point.x >= x && point.x < x + width && point.y >= y && point.y < y + height;
    }
};
constexpr double buttonHeight = 24, rowHeight = 22;

std::optional<Bounds> passButton() {
    const double width = g_ModuleInterface->CallBuiltin("display_get_gui_width", {}).ToDouble();
    const double height = g_ModuleInterface->CallBuiltin("display_get_gui_height", {}).ToDouble();
    if (!std::isfinite(width) || !std::isfinite(height) || width < 220 || height < 140) return {};
    return Bounds{std::floor(width - 126), std::floor(height - 55), 118, buttonHeight};
}

Bounds recipientRow(const Bounds& button, std::size_t index, std::size_t count) {
    return {button.x, button.y - 4 - rowHeight * (count - index), button.width, rowHeight};
}

Point pointer() {
    return {g_ModuleInterface->CallBuiltin("device_mouse_x_to_gui", {0}).ToDouble(),
        g_ModuleInterface->CallBuiltin("device_mouse_y_to_gui", {0}).ToDouble()};
}

bool pressed(const char* builtin, int key) {
    return g_ModuleInterface->CallBuiltin(builtin, {key}).ToBoolean();
}

bool gamepadPressed(int key) {
    return g_ModuleInterface->CallBuiltin("gamepad_button_check_pressed", {0, key}).ToBoolean();
}

constexpr int gamepadConfirm = 32769, gamepadCancel = 32770, gamepadPass = 32772;
constexpr int gamepadUp = 32781, gamepadDown = 32782;

bool passAvailable(const std::optional<OpenReward>& reward) {
    return reward && reward->owner == clientID && reward->revision == 0 && CanPassOpenReward();
}

struct DrawState {
    RValue color, alpha, font, horizontal, vertical;
    DrawState() : color(g_ModuleInterface->CallBuiltin("draw_get_color", {})),
        alpha(g_ModuleInterface->CallBuiltin("draw_get_alpha", {})), font(g_ModuleInterface->CallBuiltin("draw_get_font", {})),
        horizontal(g_ModuleInterface->CallBuiltin("draw_get_halign", {})), vertical(g_ModuleInterface->CallBuiltin("draw_get_valign", {})) {}
    ~DrawState() {
        g_ModuleInterface->CallBuiltin("draw_set_color", {color}); g_ModuleInterface->CallBuiltin("draw_set_alpha", {alpha});
        g_ModuleInterface->CallBuiltin("draw_set_font", {font}); g_ModuleInterface->CallBuiltin("draw_set_halign", {horizontal});
        g_ModuleInterface->CallBuiltin("draw_set_valign", {vertical});
    }
};

void drawButton(const Bounds& bounds, bool selected, std::string title) {
    const double innerWidth = bounds.width - 14;
    const double scale = 0.87;
    const bool initiallyClipped = g_ModuleInterface->CallBuiltin("string_width", {title.c_str()}).ToDouble() * scale > innerWidth;
    if (initiallyClipped) {
        while (title.size() > 4 &&
            g_ModuleInterface->CallBuiltin("string_width", {(title + "...").c_str()}).ToDouble() * scale > innerWidth) {
            auto end = title.size() - 1;
            while (end && (static_cast<unsigned char>(title[end]) & 0xC0) == 0x80) --end;
            title.resize(end);
        }
        title += "...";
    }
    g_ModuleInterface->CallBuiltin("draw_set_color", {selected ? 0x56422B : 0x261A12});
    g_ModuleInterface->CallBuiltin("draw_rectangle", {bounds.x, bounds.y, bounds.x + bounds.width, bounds.y + bounds.height, false});
    g_ModuleInterface->CallBuiltin("draw_set_color", {selected ? 0xF5DA80 : 0x8E7761});
    g_ModuleInterface->CallBuiltin("draw_rectangle", {bounds.x, bounds.y, bounds.x + bounds.width, bounds.y + bounds.height, true});
    g_ModuleInterface->CallBuiltin("draw_set_color", {0xF4EFE7});
    g_ModuleInterface->CallBuiltin("draw_text_transformed", {bounds.x + 7, bounds.y + 6, title.c_str(), scale, scale, 0});
}
}

void BeginRun() {
    if (!thread()) return;
    router.Reset(TeamRunStats::RunOrdinal());
    pendingPass.reset();
    pickerOpen = consumePress = false;
    error.clear();
    if (isHost) prepare();
}
void Reset() {
    if (!thread()) return;
    router.Reset(0);
    pendingPass.reset();
    pickerOpen = consumePress = false;
    error.clear();
    remote = {{"schema", 1}, {"run", std::uint64_t(0)}, {"active", false}, {"preferences", Json::array()},
        {"interaction", nullptr}, {"claimed_world_count", 0u}};
}
const char* LastError() { return error.c_str(); }

bool CanTransfer(std::uint32_t sender, std::uint64_t run, std::uint64_t ticket,
    std::uint64_t revision, std::uint32_t recipient) {
    if (!thread() || !isHost || !stage()) return false;
    prepare();
    return router.CanTransfer(sender, run, ticket, revision, recipient);
}
std::optional<Ticket> Transfer(std::uint32_t sender, std::uint64_t run, std::uint64_t ticket,
    std::uint64_t revision, std::uint32_t recipient) {
    if (!CanTransfer(sender, run, ticket, revision, recipient)) return {};
    // The caller updates native controls before publishing the new owner.
    return router.Transfer(sender, run, ticket, revision, recipient);
}
std::optional<Ticket> Claim(Kind kind, YYTK::CInstance* world, std::uint32_t opener) {
    if (!thread() || !isHost || !stage() || !world || !TeamRevives::CanAct(opener) ||
        !g_ModuleInterface->CallBuiltin("instance_exists", {RValue(world)}).ToBoolean()) return {};
    prepare();
    int expected = -1;
    switch (kind) {
        case Kind::Box: expected = objHoloBoxIndex; break;
        case Kind::Anvil: expected = objHoloAnvilIndex; break;
        case Kind::GoldenAnvil: expected = objGoldenAnvilIndex; break;
        case Kind::Stamp: expected = objStickerIndex; break;
    }
    if (expected < 0 || engineID(RValue(world), "object_index") != expected) {
        error = "Loot object did not match its native type"; return {};
    }
    const auto ticket = router.Claim(kind, engineID(RValue(world), "id"), opener);
    if (!ticket) { error = "Loot is already reserved, consumed, or unavailable"; return {}; }
    error.clear();
    TeamSync::Flush();
    return ticket;
}
bool BeginReward(std::uint64_t ticket, unsigned count) {
    if (!thread() || !isHost || !stage()) return false;
    const bool accepted = router.Offer(ticket, count);
    if (accepted) TeamSync::Flush();
    return accepted;
}
bool CanTakeReward(std::uint32_t sender, std::uint64_t run, std::uint64_t ticket, unsigned slot) {
    if (!thread() || !isHost || !stage()) return false;
    prepare();
    return router.CanTake(sender, run, ticket, slot);
}
bool TakeReward(std::uint32_t sender, std::uint64_t run, std::uint64_t ticket, unsigned slot) {
    if (!CanTakeReward(sender, run, ticket, slot)) return false;
    return router.Take(sender, run, ticket, slot);
}
bool Complete(std::uint64_t ticket, bool reuseWorld) {
    if (!thread() || !isHost) return false;
    const bool accepted = router.Complete(ticket, reuseWorld);
    if (accepted) TeamSync::Flush();
    return accepted;
}
bool CancelBeforeReward(std::uint64_t ticket) {
    if (!thread() || !isHost) return false;
    const bool accepted = router.CancelBeforeOffer(ticket);
    if (accepted) TeamSync::Flush();
    return accepted;
}
std::optional<Ticket> ActiveTicket() {
    if (!thread() || !isHost || !router.Current() || router.Current()->phase == Model::Phase::Closed) return {};
    return router.Current()->ticket;
}

Json Snapshot() {
    if (!thread()) return nullptr;
    if (!isHost) return remote;
    prepare();
    Json preferences = Json::array();
    for (const auto id : members()) {
        preferences.push_back({{"player_id", id}, {"recipient", id}, {"revision", std::uint64_t(0)},
            {"name", safeName(TeamOverview::PlayerName(id))}, {"inactive", !TeamRevives::CanAct(id)}});
    }
    return {{"schema", 1}, {"run", router.Run()}, {"active", stage()}, {"preferences", preferences},
        {"interaction", interactionJson()}, {"claimed_world_count", router.ClaimedCount()}};
}
bool ValidateRemote(const Json& value) {
    try {
        if (!value.is_object() || value.value("schema", 0) != 1 || !value.contains("run") ||
            !unsignedValue(value["run"], UINT64_MAX) || !value.contains("active") || !value["active"].is_boolean() ||
            !value.contains("preferences") || !value["preferences"].is_array() || value["preferences"].size() > Model::PartyCap ||
            !value.contains("interaction") || !value.contains("claimed_world_count") ||
            !unsignedValue(value["claimed_world_count"], Model::InteractionCap)) return false;
        std::vector<std::uint32_t> ids;
        for (const auto& row : value["preferences"]) {
            if (!row.is_object() || !row.contains("player_id") || !unsignedValue(row["player_id"], UINT32_MAX) ||
                !row.contains("recipient") || !unsignedValue(row["recipient"], UINT32_MAX) ||
                !row.contains("revision") || !unsignedValue(row["revision"], UINT64_MAX) ||
                !row.contains("name") || !row["name"].is_string() || row["name"].get_ref<const std::string&>().size() > 48 ||
                !row.contains("inactive") || !row["inactive"].is_boolean()) return false;
            const auto id = row["player_id"].get<std::uint32_t>();
            if (std::find(ids.begin(), ids.end(), id) != ids.end()) return false;
            ids.push_back(id);
        }
        for (const auto& row : value["preferences"])
            if (std::find(ids.begin(), ids.end(), row["recipient"].get<std::uint32_t>()) == ids.end()) return false;
        if (value["run"] == 0 && (value["active"] == true || !ids.empty() || !value["interaction"].is_null())) return false;
        const auto& interaction = value["interaction"];
        if (!interaction.is_null()) {
            if (!interaction.is_object() || !interaction.contains("run") || interaction["run"] != value["run"] ||
                !interaction.contains("ticket") || !unsignedValue(interaction["ticket"], UINT64_MAX) || interaction["ticket"] == 0 ||
                !interaction.contains("preference_revision") || !unsignedValue(interaction["preference_revision"], 1) ||
                !interaction.contains("opener") || !unsignedValue(interaction["opener"], UINT32_MAX) ||
                !interaction.contains("recipient") || !unsignedValue(interaction["recipient"], UINT32_MAX) ||
                !interaction.contains("world_instance") || !interaction["world_instance"].is_number_integer() ||
                interaction["world_instance"].get<std::int64_t>() < 0 || interaction["world_instance"].get<std::int64_t>() > INT_MAX ||
                !interaction.contains("reward_count") || !unsignedValue(interaction["reward_count"], 3) ||
                !interaction.contains("consumed_mask") || !unsignedValue(interaction["consumed_mask"], 7)) return false;
            const auto kind = interaction.value("kind", ""), phase = interaction.value("phase", "");
            if (kind != "box" && kind != "anvil" && kind != "golden_anvil" && kind != "stamp") return false;
            if (phase != "reserved" && phase != "offered" && phase != "consumed" && phase != "closed") return false;
            const unsigned count = interaction["reward_count"].get<unsigned>();
            const unsigned mask = interaction["consumed_mask"].get<unsigned>();
            if ((kind != "box" && count > 1) || mask >= (1u << count) ||
                ((phase == "offered" || phase == "consumed") && count == 0) ||
                (phase == "consumed" && mask != (1u << count) - 1u)) return false;
        }
        return true;
    } catch (...) { return false; }
}
bool ApplyRemote(const Json& value) {
    if (!thread() || isHost || !ValidateRemote(value)) return false;
    // TeamSync owns the authenticated session/run/revision ordering envelope.
    const auto& next = value["interaction"];
    const auto& previous = remote["interaction"];
    const bool handedOff = !next.is_null() && next["preference_revision"] == 1 &&
        next["opener"] == clientID && next["recipient"] != clientID &&
        (previous.is_null() || previous["run"] != next["run"] || previous["ticket"] != next["ticket"] ||
            previous["preference_revision"] != next["preference_revision"]);
    const bool ownMenu = handedOff && !previous.is_null() && previous["run"] == next["run"] &&
        previous["ticket"] == next["ticket"] && previous["recipient"] == clientID;
    const bool ownRequest = handedOff && pendingPass &&
        next["run"] == pendingPass->run && next["ticket"] == pendingPass->ticket;
    remote = value;
    if (handedOff && (ownMenu || ownRequest)) {
        pendingPass.reset();
        pickerOpen = false;
        error.clear();
        ClosePassedGuestReward();
    }
    return true;
}

bool RequestPass(std::uint32_t recipient) {
    if (!thread() || pendingPass) return false;
    const auto reward = openReward();
    if (!passAvailable(reward)) return false;
    const auto choices = recipients();
    if (std::find(choices.begin(), choices.end(), recipient) == choices.end()) return false;
    pickerOpen = false;
    error.clear();
    if (!TeamSync::SendAction({{"kind", "loot_pass"}, {"ticket", reward->ticket}, {"revision", reward->revision},
            {"recipient", recipient}, {"box_coins", OpenBoxRevealedCoins()}})) {
        error = "Could not pass loot";
        return false;
    }
    if (!isHost) pendingPass = PendingPass{reward->run, reward->ticket, GetTickCount64()};
    return true;
}

bool BlocksNativeConfirm() {
    if (!thread() || !hasConnected) return false;
    if (pickerOpen || pendingPass || consumePress) return true;
    if (!passAvailable(openReward()) || !pressed("mouse_check_button_pressed", 1)) return false;
    const auto button = passButton();
    return button && button->Contains(pointer()) && !recipients().empty();
}

void Tick() {
    if (!thread()) return;
    consumePress = false;
    const auto reward = openReward();
    if (pendingPass) {
        if (!reward || reward->run != pendingPass->run || reward->ticket != pendingPass->ticket ||
            reward->owner != clientID || reward->revision != 0) pendingPass.reset();
        else if (GetTickCount64() - pendingPass->since > 3000) {
            pendingPass.reset();
            error = "Pass timed out. Try again.";
        }
    }
    if (!passAvailable(reward)) {
        pickerOpen = false;
        if (!pendingPass) error.clear();
        return;
    }
    if (pendingPass) return;
    const auto choices = recipients();
    const auto button = passButton();
    if (choices.empty() || !button) { pickerOpen = false; return; }
    const bool click = pressed("mouse_check_button_pressed", 1);
    const auto mouse = click ? pointer() : Point{-1, -1};
    const bool open = pressed("keyboard_check_pressed", VK_TAB) || gamepadPressed(gamepadPass);
    if (!pickerOpen) {
        if (!open && !button->Contains(mouse)) return;
        consumePress = true;
        if (choices.size() == 1) RequestPass(choices.front());
        else { pickerOpen = true; selectedRecipient = 0; }
        return;
    }
    if (open || pressed("keyboard_check_pressed", VK_ESCAPE) || gamepadPressed(gamepadCancel)) {
        consumePress = true;
        pickerOpen = false;
        return;
    }
    selectedRecipient = (std::min)(selectedRecipient, choices.size() - 1);
    if (pressed("keyboard_check_pressed", VK_UP) || gamepadPressed(gamepadUp))
        selectedRecipient = (selectedRecipient + choices.size() - 1) % choices.size();
    if (pressed("keyboard_check_pressed", VK_DOWN) || gamepadPressed(gamepadDown))
        selectedRecipient = (selectedRecipient + 1) % choices.size();
    if (pressed("keyboard_check_pressed", VK_RETURN) || pressed("keyboard_check_pressed", VK_SPACE) ||
        gamepadPressed(gamepadConfirm)) {
        consumePress = true;
        RequestPass(choices[selectedRecipient]);
    } else if (click) {
        consumePress = true;
        for (std::size_t index = 0; index < choices.size(); ++index) {
            if (!recipientRow(*button, index, choices.size()).Contains(mouse)) continue;
            RequestPass(choices[index]);
            return;
        }
        pickerOpen = false;
    }
}

void Draw() {
    if (!thread() || !passAvailable(openReward())) return;
    const auto choices = recipients();
    const auto button = passButton();
    if (choices.empty() || !button) return;
    DrawState saved;
    const auto mouse = pointer();
    g_ModuleInterface->CallBuiltin("draw_set_alpha", {0.96});
    static const int font = g_ModuleInterface->CallBuiltin("asset_get_index", {"englishPixel"}).ToInt32();
    g_ModuleInterface->CallBuiltin("draw_set_font", {font});
    g_ModuleInterface->CallBuiltin("draw_set_halign", {0}); g_ModuleInterface->CallBuiltin("draw_set_valign", {0});
    const char* label = pendingPass ? "Passing loot..." : pickerOpen ? "Cancel pass" : "Pass loot  [Tab / Y]";
    drawButton(*button, button->Contains(mouse), label);
    if (pickerOpen) for (std::size_t index = 0; index < choices.size(); ++index) {
        const auto row = recipientRow(*button, index, choices.size());
        const auto id = choices[index];
        const bool selected = index == selectedRecipient || row.Contains(mouse);
        drawButton(row, selected, recipientName(id));
    }
    if (!error.empty() && !pickerOpen && !pendingPass) {
        g_ModuleInterface->CallBuiltin("draw_set_color", {0x96BFFF});
        g_ModuleInterface->CallBuiltin("draw_text_transformed", {button->x + 4, button->y - 13, error.c_str(), 0.79, 0.79, 0});
    }
}
}
