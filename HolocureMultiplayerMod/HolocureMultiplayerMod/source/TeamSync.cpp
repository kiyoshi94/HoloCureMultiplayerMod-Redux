#include <WS2tcpip.h>
#include <bcrypt.h>
#pragma comment(lib, "bcrypt.lib")
#include "TeamSync.h"
#include "TeamOverview.h"
#include "TeamRunStats.h"
#include "TeamRevives.h"
#include "DuetSpecials.h"
#include "TeamLoot.h"
#include "SupportItems.h"
#include "NetworkFunctions.h"
#include "ScriptFunctions.h"
#include "CodeEvents.h"
#include <array>
#include <atomic>
#include <limits>
#include <mutex>
#include <string>
#include <vector>

extern std::unordered_map<uint32_t, uint64> clientIDToSteamIDMap;

namespace TeamSync {
namespace {
using Json = nlohmann::json;
constexpr size_t maximumPayload = 16384;
constexpr unsigned char wireVersion = 2;
DWORD gameThread = 0;
bool connectedPreviously = false, wasHost = false;
std::string session;
std::uint64_t revision = 0, acceptedRevision = 0, acceptedRun = 0;
std::uint64_t payoutRun = 0;
std::uint64_t sentPackets = 0, acceptedPackets = 0, rejectedPackets = 0;
std::atomic<std::uint64_t> receiverEpoch{0}, rejectedWire{0};
unsigned refresh = 0;
std::mutex pendingMutex;
Json pending;
Json pendingPayout;
bool pendingAvailable = false;
struct Action { std::uint32_t sender; std::uint64_t epoch; Json body; };
std::vector<Action> pendingActions;
std::uint64_t rejectedActions = 0;
ULONGLONG acceptedAt = 0;
std::string lastError;

bool onThread() { return gameThread != 0 && gameThread == GetCurrentThreadId(); }

// Bound nesting before constructing a JSON tree. Strings/escaped quotes do not
// count as brackets, so legitimate names cannot alter this framing check.
bool boundedText(const std::string& text) {
    unsigned depth = 0;
    bool quoted = false, escaped = false;
    for (const unsigned char ch : text) {
        if (quoted) {
            if (escaped) escaped = false;
            else if (ch == '\\') escaped = true;
            else if (ch == '"') quoted = false;
        } else if (ch == '"') quoted = true;
        else if (ch == '{' || ch == '[') { if (++depth > 12) return false; }
        else if (ch == '}' || ch == ']') { if (depth == 0) return false; --depth; }
    }
    return depth == 0 && !quoted;
}

bool envelope(const Json& value) {
    if (!value.is_object() || value.size() != 10 || !value.contains("schema") || value["schema"] != 2 ||
        !value.contains("session") || !value["session"].is_string() ||
        !value.contains("run") || !value["run"].is_number_unsigned() ||
        !value.contains("revision") || !value["revision"].is_number_unsigned() ||
        value["revision"].get<std::uint64_t>() == 0 ||
        !value.contains("room") || !value["room"].is_number_integer() ||
        !value.contains("overview") || !value["overview"].is_object() ||
        !value.contains("report") || !value["report"].is_object() ||
        !value.contains("revives") || !value["revives"].is_object() ||
        !value.contains("duets") || !value["duets"].is_object() ||
        !value.contains("loot") || !value["loot"].is_object()) return false;
    const auto& nonce = value["session"].get_ref<const std::string&>();
    if (nonce.size() != 32) return false;
    for (const auto ch : nonce) if (!((ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f'))) return false;
    const auto& report = value["report"];
    if (!report.contains("run") || report["run"] != value["run"] ||
        !report.contains("active") || !report["active"].is_boolean()) return false;
    return true;
}

bool fresh(const std::string& knownSession, const std::string& incomingSession,
    std::uint64_t knownRun, std::uint64_t incomingRun,
    std::uint64_t knownRevision, std::uint64_t incomingRevision) {
    return (knownSession.empty() || knownSession == incomingSession) &&
        incomingRun >= knownRun && incomingRevision > knownRevision;
}

std::string newSession() {
    std::array<unsigned char, 16> bytes{};
    if (BCryptGenRandom(nullptr, bytes.data(), static_cast<ULONG>(bytes.size()), BCRYPT_USE_SYSTEM_PREFERRED_RNG) < 0)
        return {};
    constexpr char hex[] = "0123456789abcdef";
    std::string result;
    result.reserve(32);
    for (const auto byte : bytes) { result += hex[byte >> 4]; result += hex[byte & 15]; }
    return result;
}

bool roomNumber(int& result) {
    YYTK::RValue room;
    if (!Aurie::AurieSuccess(g_ModuleInterface->GetBuiltin("room", nullptr, NULL_INDEX, room))) return false;
    if (room.m_Kind != YYTK::VALUE_REF && room.m_Kind != YYTK::VALUE_REAL &&
        room.m_Kind != YYTK::VALUE_INT32 && room.m_Kind != YYTK::VALUE_INT64) return false;
    result = room.ToInt32();
    // The native host moves its persistent manager into the pause room.
    // Guests draw their menus in the stage room for the same active run.
    static const int pauseRoom = g_ModuleInterface->CallBuiltin("asset_get_index", {"rm_PauseRoom"}).ToInt32();
    if (result == pauseRoom && curSelectedMap >= 0) result = curSelectedMap;
    return result >= 0;
}
}

int Receive(std::uint32_t sender) {
    const auto epoch = receiverEpoch.load();
    std::array<char, 3> header{};
    const auto headerRead = receiveBytesFromPlayer(sender, header.data(), static_cast<int>(header.size()));
    if (headerRead != static_cast<int>(header.size())) { ++rejectedWire; return headerRead <= 0 ? headerRead : -1; }
    const size_t length = (static_cast<unsigned char>(header[1]) << 8) | static_cast<unsigned char>(header[2]);
    if (length == 0) { ++rejectedWire; return -1; }
    if (length > maximumPayload) {
        // The declared size is uint16, so draining cannot allocate an attacker-
        // sized object. Keep the stream aligned if the complete bad frame exists.
        std::array<char, 512> discarded{};
        size_t remaining = length;
        while (remaining != 0) {
            const auto chunk = static_cast<int>((std::min)(remaining, discarded.size()));
            const auto read = receiveBytesFromPlayer(sender, discarded.data(), chunk);
            if (read != chunk) { ++rejectedWire; return read <= 0 ? read : -1; }
            remaining -= static_cast<size_t>(chunk);
        }
        ++rejectedWire;
        return -1;
    }
    std::string payload(length, '\0');
    const auto payloadRead = receiveBytesFromPlayer(sender, payload.data(), static_cast<int>(length));
    if (payloadRead != static_cast<int>(length)) { ++rejectedWire; return payloadRead <= 0 ? payloadRead : -1; }
    // Hosts never accept authoritative team snapshots from a guest. The full
    // bounded payload is consumed first to preserve the reliable stream frame.
    if (static_cast<unsigned char>(header[0]) != wireVersion || isHost || sender != 0 ||
        epoch != receiverEpoch.load() || !boundedText(payload)) { ++rejectedWire; return -1; }
    auto value = Json::parse(payload, nullptr, false);
    if (value.is_discarded() || !envelope(value)) { ++rejectedWire; return -1; }
    {
        std::lock_guard<std::mutex> lock(pendingMutex);
        if (epoch != receiverEpoch.load()) { ++rejectedWire; return -1; }
        // Preserve the completed payout if a newer run reaches the receiver
        // before the game thread has handled the final snapshot.
        if (pendingAvailable && pendingPayout.is_null() && pending["report"].contains("coin_payout") &&
            pending["run"] < value["run"]) pendingPayout = std::move(pending);
        pending = std::move(value);
        pendingAvailable = true;
    }
    return static_cast<int>(header.size() + length);
}

int ReceiveAction(std::uint32_t sender) {
    const auto epoch = receiverEpoch.load();
    std::array<char, 3> header{};
    int received = receiveBytesFromPlayer(sender, header.data(), 3);
    if (received != 3) return received <= 0 ? received : -1;
    const auto length = (static_cast<unsigned char>(header[1]) << 8) | static_cast<unsigned char>(header[2]);
    if (length == 0 || length > 1024) {
        std::array<char, 512> discard{};
        int remaining = length;
        while (remaining > 0) {
            const int part = (std::min)(remaining, static_cast<int>(discard.size()));
            received = receiveBytesFromPlayer(sender, discard.data(), part);
            if (received != part) return received <= 0 ? received : -1;
            remaining -= part;
        }
        return -1;
    }
    std::string text(length, '\0');
    received = receiveBytesFromPlayer(sender, text.data(), length);
    if (received != length) return received <= 0 ? received : -1;
    if (!isHost || sender == 0 || static_cast<unsigned char>(header[0]) != wireVersion || !boundedText(text)) return -1;
    auto body = Json::parse(text, nullptr, false);
    if (!body.is_object() || body.size() != 5 || !body.contains("schema") || body["schema"] != 1 ||
        !body.contains("session") || !body["session"].is_string() || body["session"].get_ref<const std::string&>().size() != 32 ||
        !body.contains("run") || !body["run"].is_number_unsigned() ||
        !body.contains("action") || !body["action"].is_object()) return -1;
    // The fifth field is a monotonically supplied action format marker.
    if (!body.contains("format") || body["format"] != 1) return -1;
    std::lock_guard<std::mutex> lock(pendingMutex);
    if (epoch != receiverEpoch.load() || pendingActions.size() >= 32) return -1;
    pendingActions.push_back({sender, epoch, std::move(body)});
    return length + 3;
}

namespace {
bool applyLootPass(uint32_t sender, uint64_t run, const Json& action) {
    return action.size() == 5 && action.value("kind", "") == "loot_pass" &&
        action.at("recipient").is_number_unsigned() && action.at("recipient").get<uint64_t>() <= UINT32_MAX &&
        action.at("ticket").is_number_unsigned() && action.at("revision").is_number_unsigned() && action.at("box_coins").is_number() &&
        PassOpenReward(sender, run, action.at("ticket").get<uint64_t>(),
            action.at("revision").get<uint64_t>(), action.at("recipient").get<uint32_t>(), action.at("box_coins").get<double>());
}
}

bool SendAction(const Json& action) {
    if (!onThread() || !hasConnected || !action.is_object()) return false;
    try {
        if (isHost) return applyLootPass(0, TeamRunStats::RunOrdinal(), action);
        if (session.empty() || !TeamRunStats::RunOrdinal()) return false;
        const Json body = {{"schema", 1}, {"format", 1}, {"session", session}, {"run", TeamRunStats::RunOrdinal()}, {"action", action}};
        const auto text = body.dump();
        if (text.empty() || text.size() > 1024) return false;
        std::vector<char> packet(text.size() + 4);
        packet[0] = MESSAGE_TEAM_ACTION; packet[1] = wireVersion;
        packet[2] = static_cast<char>(text.size() >> 8); packet[3] = static_cast<char>(text.size() & 255);
        std::copy(text.begin(), text.end(), packet.begin() + 4);
        return sendBytesToPlayer(0, packet.data(), static_cast<int>(packet.size()), NETWORKING_MESSAGE_USING_TCP) == static_cast<int>(packet.size());
    } catch (...) { return false; }
}

void MarkCoinPayout(std::uint64_t run) {
    if (onThread() && hasConnected && isHost && !session.empty()) payoutRun = run;
}

void Flush() {
    if (!onThread() || !hasConnected || !isHost || session.empty()) return;
    try {
        int room = -1;
        if (!roomNumber(room)) return;
        const auto overview = TeamOverview::Snapshot();
        auto report = TeamRunStats::Snapshot();
        if (TeamRunStats::RunOrdinal() == 0) return;
        if (TeamRunStats::RunOrdinal() != payoutRun) report.erase("coin_payout");
        if (revision == (std::numeric_limits<std::uint64_t>::max)()) { lastError = "revision_exhausted"; return; }
        Json value = {{"schema", 2}, {"session", session}, {"run", TeamRunStats::RunOrdinal()},
            {"revision", ++revision}, {"room", room}, {"overview", overview}, {"report", report},
            {"revives", TeamRevives::Snapshot()}, {"duets", DuetSpecials::Snapshot()}, {"loot", TeamLoot::Snapshot()}};
        auto payload = value.dump();
        if (payload.size() > maximumPayload && report["active"] == false) {
            // The final report fits even if the full four-player builds do not.
            for (const auto* key : {"overview", "revives", "duets", "loot"}) value[key] = Json::object();
            payload = value.dump();
        }
        if (payload.empty() || payload.size() > maximumPayload) { lastError = "snapshot_exceeds_bound"; return; }
        std::vector<char> packet(4 + payload.size());
        packet[0] = static_cast<char>(MESSAGE_TEAM_SNAPSHOT);
        packet[1] = static_cast<char>(wireVersion);
        packet[2] = static_cast<char>((payload.size() >> 8) & 255);
        packet[3] = static_cast<char>(payload.size() & 255);
        std::copy(payload.begin(), payload.end(), packet.begin() + 4);
        for (const auto& peer : lobbyPlayerDataMap) {
            if (peer.first == 0 || clientIDToSteamIDMap.find(peer.first) == clientIDToSteamIDMap.end()) continue;
            if (sendBytesToPlayer(peer.first, packet.data(), static_cast<int>(packet.size()), NETWORKING_MESSAGE_USING_TCP) == static_cast<int>(packet.size()))
                ++sentPackets;
            else lastError = "snapshot_send_failed";
        }
    } catch (const std::exception&) { lastError = "snapshot_publish_failed"; }
}

void Reset() {
    // Call only on the game thread after ending the party's receiver. It may
    // also run during startup before any team UI calls have bound their thread.
    if (gameThread != 0 && !onThread()) return;
    ++receiverEpoch;
    {
        std::lock_guard<std::mutex> lock(pendingMutex);
        pending = nullptr;
        pendingPayout = nullptr;
        pendingAvailable = false;
        pendingActions.clear();
    }
    connectedPreviously = false;
    session.clear();
    revision = acceptedRevision = acceptedRun = 0;
    payoutRun = 0;
    refresh = 0;
    acceptedAt = 0;
    TeamOverview::ResetRemoteSession();
    TeamRunStats::ResetRemoteSession();
    TeamRevives::Reset();
    DuetSpecials::Reset();
    TeamLoot::Reset();
}

void Tick() {
    if (!gameThread) gameThread = GetCurrentThreadId();
    if (!onThread()) return;
    if (!hasConnected) {
        if (connectedPreviously) Reset();
        return;
    }
    if (!connectedPreviously || wasHost != isHost) {
        // The first guest packet may race the first game-thread tick. Preserve
        // its bounded pending data here; explicit party cleanup owns Reset().
        session.clear();
        revision = acceptedRevision = acceptedRun = 0;
        payoutRun = 0;
        refresh = 0;
        if (isHost) session = newSession();
        connectedPreviously = true;
        wasHost = isHost;
    }
    if (isHost) {
        std::vector<Action> actions;
        { std::lock_guard<std::mutex> lock(pendingMutex); actions.swap(pendingActions); }
        for (const auto& incoming : actions) {
            try {
                const auto& body = incoming.body;
                const auto& action = body.at("action");
                if (incoming.epoch != receiverEpoch.load() || body.at("session") != session ||
                    body.at("run") != TeamRunStats::RunOrdinal() ||
                    clientIDToSteamIDMap.find(incoming.sender) == clientIDToSteamIDMap.end()) {
                    ++rejectedActions;
                    continue;
                }
                const auto kind = action.value("kind", "");
                if (kind == "support_use") {
                    if (action.size() != 1 || !SupportItems::ApplyGuest(incoming.sender)) ++rejectedActions;
                    continue;
                }
                if (!applyLootPass(incoming.sender, body.at("run").get<uint64_t>(), action)) ++rejectedActions;
            } catch (...) { ++rejectedActions; }
        }
        if (++refresh >= 30) { Flush(); refresh = 0; }
        return;
    }
    Json value, payout;
    {
        std::lock_guard<std::mutex> lock(pendingMutex);
        if (!pendingAvailable) return;
        value = std::move(pending);
        payout.swap(pendingPayout);
        pendingAvailable = false;
    }
    const auto apply = [](Json& value) { try {
        const auto incomingRun = value["run"].get<std::uint64_t>();
        const auto incomingRevision = value["revision"].get<std::uint64_t>();
        const auto incomingSession = value["session"].get<std::string>();
        int room = -1;
        const bool sameRoom = roomNumber(room) && value["room"] == room;
        // An ended report may arrive after the normal return-to-lobby packet.
        // The old stage's live overview is never installed into the lobby.
        const bool ended = value["report"]["active"] == false;
        if (!fresh(session, incomingSession, acceptedRun, incomingRun, acceptedRevision, incomingRevision) || (!sameRoom && !ended)) {
            ++rejectedPackets;
            return;
        }
        const bool applyOverview = sameRoom && TeamOverview::ValidateRemote(value["overview"]);
        const bool applyRevives = sameRoom && TeamRevives::ValidateRemote(value["revives"]);
        const bool applyDuets = sameRoom && DuetSpecials::ValidateRemote(value["duets"]);
        const bool applyLoot = sameRoom && TeamLoot::ValidateRemote(value["loot"]);
        if (!TeamRunStats::ValidateRemote(value["report"]) ||
            (!ended && (!applyOverview || !applyRevives || !applyDuets || !applyLoot))) { ++rejectedPackets; return; }
        // Actor data can disappear as the native game-over room is drawn.
        // An independently valid final report still belongs to this run.
        if (applyOverview && !TeamOverview::ApplyRemote(value["overview"]) && !ended) { ++rejectedPackets; return; }
        if (!TeamRunStats::ApplyRemote(value["report"])) { ++rejectedPackets; return; }
        if (applyRevives) TeamRevives::ApplyRemote(value["revives"]);
        if (applyDuets) DuetSpecials::ApplyRemote(value["duets"]);
        if (applyLoot) TeamLoot::ApplyRemote(value["loot"]);
        session = incomingSession;
        acceptedRun = incomingRun;
        acceptedRevision = incomingRevision;
        acceptedAt = GetTickCount64();
        ++acceptedPackets;
    } catch (const std::exception&) { ++rejectedPackets; lastError = "snapshot_apply_failed"; } };
    if (!payout.is_null()) apply(payout);
    apply(value);
}

Json Snapshot() {
    if (!onThread()) return {{"status", "wrong_thread"}};
    return {{"schema", 1}, {"protocol", wireVersion}, {"payload_limit", maximumPayload},
        {"session", session}, {"host_revision", revision}, {"accepted_revision", acceptedRevision},
        {"accepted_run", acceptedRun}, {"sent_packets", sentPackets}, {"accepted_packets", acceptedPackets},
        {"rejected_packets", rejectedPackets}, {"rejected_wire_packets", rejectedWire.load()}, {"rejected_actions", rejectedActions},
        {"snapshot_age_ms", acceptedAt ? Json(GetTickCount64() - acceptedAt) : Json(nullptr)}, {"last_error", lastError}};
}
}
