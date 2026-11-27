"""Generate small native checks from production parsers, without loading the game.

The generated harness belongs under ignored local/. It verifies framing and
admission only; actual-client tests must establish network/UI behavior.
"""
from pathlib import Path
import re

ROOT = Path(__file__).resolve().parents[2]
SOURCE = ROOT / 'HolocureMultiplayerMod/HolocureMultiplayerMod/source'


def function(text, signature):
    match = re.search(r'^' + re.escape(signature) + r'\b[\s\S]*?^}', text, re.MULTILINE)
    if not match:
        raise RuntimeError(f'Production function changed: {signature}')
    return match.group(0)


def main():
    sync = (SOURCE / 'TeamSync.cpp').read_text()
    overview = (SOURCE / 'TeamOverview.cpp').read_text()
    out = ROOT / 'local/team-sync-checks'
    out.mkdir(exist_ok=True)
    harness = r'''
#include "nlohmann/json.hpp"
#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <iostream>
#include <mutex>
#include <set>
#include <stdexcept>
#include <string>
#include <unordered_map>
using Json = nlohmann::json;
constexpr size_t maximumPayload = 16384;
constexpr unsigned char wireVersion = 2;
constexpr int maximumSprite = 65535;
std::atomic<uint64_t> receiverEpoch{0}, rejectedWire{0};
std::mutex pendingMutex;
Json pending, pendingPayout;
bool pendingAvailable = false, isHost = false, hasConnected = true;
int clientID = 1;
std::unordered_map<uint32_t,int> lobbyPlayerDataMap{{0,0},{1,0}};
bool onThread() { return true; }
std::string incoming;
size_t offset = 0, largestRead = 0;
int calls = 0, changeEpochAt = 0;
int receiveBytesFromPlayer(uint32_t, char* output, int length) {
    ++calls;
    if (calls == changeEpochAt) ++receiverEpoch;
    largestRead = (std::max)(largestRead, static_cast<size_t>(length));
    if (length < 0 || incoming.size() - offset < static_cast<size_t>(length)) return -1;
    std::copy_n(incoming.data() + offset, length, output);
    offset += static_cast<size_t>(length);
    return length;
}
'''
    for signature in ('bool boundedText', 'bool envelope', 'bool fresh', 'int Receive'):
        harness += '\n' + function(sync, signature) + '\n'
    harness += '\n' + function(overview, 'bool ValidateRemote') + '\n'
    harness += r'''
unsigned checks = 0;
void require(bool value, const char* description) {
    ++checks;
    if (!value) throw std::runtime_error(description);
}
Json row(uint32_t id) {
    Json group = {{"available",true},{"entries",Json::array({{{"id","starter"},{"level",1}}})},{"text","Starter Lv1"}};
    return {{"player_id",id},{"live",true},{"name","Player"},{"character","Ame"},
        {"currentHP",50},{"HP",50},{"SPD",1.3},{"specialMeter",0},
        {"weapons",group},{"items",group},{"skills",group}};
}
Json overview() {
    return Json::parse(Json({{"active",true},{"rows",Json::array({row(0),row(1)})}}).dump());
}
Json valid() {
    return Json::parse(Json({{"schema",2},{"session",std::string(32,'a')},{"run",uint64_t(1)},
        {"revision",uint64_t(1)},{"room",17},{"overview",overview()},
        {"report",{{"run",uint64_t(1)},{"active",true}}},{"revives",Json::object()},{"duets",Json::object()},{"loot",Json::object()}}).dump());
}
void prepare(const std::string& payload, unsigned version = wireVersion, size_t declared = 0) {
    if (declared == 0) declared = payload.size();
    incoming = std::string{static_cast<char>(version), static_cast<char>(declared >> 8), static_cast<char>(declared & 255)} + payload;
    offset = largestRead = 0;
    calls = changeEpochAt = 0;
    pending = nullptr;
    pendingPayout = nullptr;
    pendingAvailable = false;
    isHost = false;
}
int main() {
    try {
        const auto sample = valid();
        const auto payload = sample.dump();
        require(envelope(sample), "valid envelope rejected");
        require(ValidateRemote(overview()), "valid actual two-row overview rejected");
        prepare(payload);
        require(Receive(0) == static_cast<int>(payload.size() + 3) && pendingAvailable && pending == sample,
            "normal host snapshot was not queued intact");
        require(offset == incoming.size(), "normal frame left bytes behind");
        for (unsigned version = 0; version < 256; ++version) {
            prepare(payload, version);
            const int received = Receive(0);
            require((received > 0) == (version == wireVersion), "wrong wire version accepted");
            require(offset == incoming.size(), "version rejection did not consume bounded frame");
        }
        for (size_t length : {size_t(16385),size_t(32768),size_t(65535)}) {
            prepare(std::string(length,'x'));
            require(Receive(0) < 0 && !pendingAvailable, "oversize payload accepted");
            require(offset == incoming.size() && largestRead <= 512, "oversize rejection lost stream framing or allocated large read");
        }
        prepare(payload.substr(0,payload.size()-1),wireVersion,payload.size());
        require(Receive(0) < 0 && !pendingAvailable, "truncated body accepted");
        incoming = "\1\0";
        offset = 0;
        require(Receive(0) < 0, "truncated prefix accepted");
        prepare("{");
        require(Receive(0) < 0 && !pendingAvailable, "malformed JSON accepted");
        prepare(std::string(13,'[') + std::string(13,']'));
        require(Receive(0) < 0 && !pendingAvailable, "excessive JSON nesting accepted");
        require(boundedText(R"({"literal":"[[[[\\\""})"), "quoted brackets broke nesting validation");
        prepare(payload);
        isHost = true;
        require(Receive(1) < 0 && !pendingAvailable && offset == incoming.size(), "guest forged authoritative snapshot");
        prepare(payload);
        require(Receive(2) < 0 && !pendingAvailable, "wrong sender accepted");
        prepare(payload);
        changeEpochAt = 2;
        require(Receive(0) < 0 && !pendingAvailable, "snapshot crossed session reset during receive");
        auto bad = sample;
        bad["session"] = std::string(32,'z');
        require(!envelope(bad), "invalid nonce accepted");
        bad = sample; bad["report"]["run"] = 2;
        require(!envelope(bad), "report run differs from envelope");
        require(fresh("a","a",1,1,4,5), "new revision rejected");
        require(!fresh("a","a",1,1,5,5), "duplicate revision accepted");
        require(!fresh("a","a",2,1,5,6), "old run accepted");
        require(!fresh("a","b",1,1,5,6), "old/foreign party nonce accepted");
        require(fresh("a","a",1,2,5,6), "new run rejected");
        auto finished = sample;
        finished["report"]["active"] = false;
        finished["report"]["coin_payout"] = 137;
        auto nextRun = sample;
        nextRun["run"] = nextRun["report"]["run"] = uint64_t(2);
        nextRun["revision"] = uint64_t(2);
        prepare(nextRun.dump());
        pending = finished;
        pendingAvailable = true;
        require(Receive(0) > 0 && pending == nextRun && pendingPayout == finished,
            "next run overtook and lost an unprocessed payout");
        auto rows = overview();
        rows["rows"][1]["player_id"] = uint32_t(99);
        require(!ValidateRemote(rows), "unknown participant accepted");
        rows = overview(); rows["rows"][1]["player_id"] = uint32_t(0);
        require(!ValidateRemote(rows), "duplicate participant accepted");
        rows = overview(); rows["rows"][1]["items"]["entries"][0]["level"] = -1;
        require(!ValidateRemote(rows), "invalid acquired level accepted");
        rows = overview(); rows["rows"][1]["name"] = std::string(129,'a');
        require(!ValidateRemote(rows), "unbounded name accepted");
        rows = overview(); rows["rows"][1]["currentHP"] = "unknown";
        require(!ValidateRemote(rows), "non-numeric stat accepted");
        rows = overview(); rows["rows"][1]["currentHP"] = nullptr;
        require(ValidateRemote(rows), "explicit unavailable stat rejected");
        rows["rows"][1]["portrait"] = 32u;
        rows["rows"][1]["specCD"] = 160.0;
        rows["rows"][1]["items"]["entries"][0]["icon"] = 64u;
        require(ValidateRemote(rows), "valid HUD metadata rejected");
        rows["rows"][1]["items"]["entries"][0]["icon"] = 65536u;
        require(!ValidateRemote(rows), "out-of-range sprite accepted");
        rows["rows"][1]["items"]["entries"][0]["icon"] = 64u;
        rows["rows"][1]["portrait"] = -1;
        require(!ValidateRemote(rows), "negative portrait accepted");
        std::cout << "PASS: " << checks << " production parser/admission assertions; no game simulation.\n";
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n'; return 1;
    }
}
'''
    (out / 'checks.cpp').write_text(harness, encoding='utf-8')
    print(out / 'checks.cpp')


if __name__ == '__main__':
    main()
