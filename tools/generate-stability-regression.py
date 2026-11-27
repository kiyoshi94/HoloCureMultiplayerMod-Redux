"""Extract and exercise production packet parsing/queue helpers without the game.

Writes generated C++ only below ignored local/stability-regression/. Compile it
with tools/test-stability.ps1 in a matching Windows C++ development environment.
"""
from pathlib import Path

root = Path(__file__).resolve().parents[1]
source = root / 'HolocureMultiplayerMod/HolocureMultiplayerMod/source'
network = (source / 'NetworkFunctions.cpp').read_text()
messages = (source / 'MessageStructs.cpp').read_text()
message_header = (source / 'MessageStructs.h').read_text()

def function(text, signature):
    start = text.index(signature)
    opening = text.index('{', start)
    depth = 1
    end = opening + 1
    while depth:
        depth += (text[end] == '{') - (text[end] == '}')
        end += 1
    return text[start:end]

validation = network[network.index('namespace LevelUpChoiceValidation'):network.index('\nnamespace\n{')]
state_start = network.index('\nnamespace\n{')
state_end = network.index('\n\tbool acceptClientChoice', state_start)
state = network[state_start:state_end] + '\n}\n'

prefix = r'''
#include <WinSock2.h>
#include <cstdint>
#include <cstring>
#include <cstdlib>
#include <iostream>
#include <string>
#include <vector>
#include <queue>
#include <mutex>
#include <unordered_map>
#include <semaphore>
#include <functional>
#include <chrono>
#include <thread>
static bool hasConnected = true;
static size_t assertions = 0;
#define CHECK(test) do { ++assertions; if (!(test)) { std::cerr << "FAIL line " << __LINE__ << ": " #test "\n"; std::exit(1); } } while (0)
static std::vector<unsigned char> wire;
static std::vector<int> returns;
static size_t wirePosition = 0, readCalls = 0;
static bool allowEndOfStream = false;
static std::function<void()> onRead;
int receiveBytesFromPlayer(uint32_t, char* output, int length) {
    const size_t call = readCalls++;
    if (onRead) { auto callback = std::move(onRead); onRead = {}; callback(); }
    const int result = call < returns.size() ? returns[call] : length;
    if (result <= 0) return result;
    if (allowEndOfStream && wirePosition + static_cast<size_t>(result) > wire.size()) return 0;
    CHECK(result <= length);
    CHECK(wirePosition + static_cast<size_t>(result) <= wire.size());
    std::memcpy(output, wire.data() + wirePosition, static_cast<size_t>(result));
    wirePosition += static_cast<size_t>(result);
    return result;
}
void input(std::vector<unsigned char> bytes, std::vector<int> responses = {}) {
    wire = std::move(bytes); returns = std::move(responses); wirePosition = readCalls = 0; onRead = {};
    allowEndOfStream = false;
}
'''

types = ''
for name in ['LevelUpClientChoice', 'EliminateLevelUpClientChoice', 'HoldLevelUpClientChoice']:
    types += f'''struct message{name} {{
        char levelUpOption = 0;
        uint32_t m_playerID = 0;
        int receiveMessage(uint32_t playerID);
    }};\n'''

queue_declarations = ''
for kind in ['levelUp', 'eliminateLevelUp', 'holdLevelUp']:
    message = kind[0].upper() + kind[1:] + 'ClientChoice'
    queue_declarations += f'''std::binary_semaphore {kind}ClientChoiceMessageQueueLock(1);
    std::queue<QueuedLevelUpChoice<message{message}>> {kind}ClientChoiceMessageQueue;\n'''

queue_declarations += 'std::unordered_map<uint32_t, int> levelUpOptionNamesMap;\n'
queue_declarations += '''
std::binary_semaphore levelUpOptionsMessageQueueLock(1);
std::queue<messageLevelUpOptions> levelUpOptionsMessageQueue;
'''

tests = r'''
template<typename Message, typename Queue>
void checkReceiver(int (*receive)(uint32_t), Queue& queue, bool allowReroll) {
    beginClientOptions(7);
    for (int byte = 0; byte < 256; ++byte) {
        queue = {};
        input({static_cast<unsigned char>(byte)});
        CHECK(receive(7) == 1);
        CHECK(queue.size() == static_cast<size_t>(byte <= (allowReroll ? 4 : 3)));
        if (!queue.empty()) {
            CHECK(queue.front().message.m_playerID == 7);
            CHECK(queue.front().generation == currentOptionsGeneration(7));
        }
    }
    for (int failure : {-1, 0}) {
        queue = {};
        input({}, {failure});
        CHECK(receive(7) == failure);
        CHECK(queue.empty());
    }
    queue = {};
    input({0});
    CHECK(receive(999) == 1);
    CHECK(queue.empty()); // No pending menu may create a default choice.
    const auto oldGeneration = currentOptionsGeneration(7);
    input({0});
    onRead = [] { beginClientOptions(7); };
    CHECK(receive(7) == 1);
    CHECK(queue.front().generation == oldGeneration);
    CHECK(queue.front().generation != currentOptionsGeneration(7));
    queue = {};
    for (size_t i = 0; i < maxQueuedLevelUpChoices + 20; ++i) {
        input({0}); CHECK(receive(7) == 1);
    }
    CHECK(queue.size() == maxQueuedLevelUpChoices);
}

struct SocketPair {
    SOCKET listener = INVALID_SOCKET, reader = INVALID_SOCKET, writer = INVALID_SOCKET;
    SocketPair() {
        listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        CHECK(listener != INVALID_SOCKET);
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        CHECK(bind(listener, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == 0);
        CHECK(listen(listener, 1) == 0);
        int length = sizeof(address);
        CHECK(getsockname(listener, reinterpret_cast<sockaddr*>(&address), &length) == 0);
        writer = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        CHECK(writer != INVALID_SOCKET);
        CHECK(connect(writer, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == 0);
        reader = accept(listener, nullptr, nullptr);
        CHECK(reader != INVALID_SOCKET);
        u_long nonblocking = 1;
        CHECK(ioctlsocket(reader, FIONBIO, &nonblocking) == 0);
        CHECK(ioctlsocket(writer, FIONBIO, &nonblocking) == 0);
    }
    ~SocketPair() {
        if (listener != INVALID_SOCKET) closesocket(listener);
        if (reader != INVALID_SOCKET) closesocket(reader);
        if (writer != INVALID_SOCKET) closesocket(writer);
    }
};
void checkLanReceive() {
    using namespace std::chrono;
    char result[3]{};
    { // Empty message-type polling must remain nonblocking.
        SocketPair pair;
        const auto started = steady_clock::now();
        CHECK(receiveLanPayload(pair.reader, result, 1, false) == -1);
        CHECK(WSAGetLastError() == WSAEWOULDBLOCK);
        CHECK(steady_clock::now() - started < milliseconds(500));
    }
    { // A genuine TCP frame can arrive in separate chunks.
        SocketPair pair;
        CHECK(send(pair.writer, "a", 1, 0) == 1);
        std::thread remainder([&] { std::this_thread::sleep_for(milliseconds(15));
            CHECK(send(pair.writer, "bc", 2, 0) == 2); });
        const int count = receiveLanPayload(pair.reader, result, 3, true, milliseconds(500));
        remainder.join();
        CHECK(count == 3); CHECK(std::memcmp(result, "abc", 3) == 0);
    }
    { // A peer ending a partial payload exits immediately, never spins.
        SocketPair pair;
        CHECK(send(pair.writer, "a", 1, 0) == 1);
        CHECK(shutdown(pair.writer, SD_SEND) == 0);
        const auto started = steady_clock::now();
        CHECK(receiveLanPayload(pair.reader, result, 3, true, milliseconds(500)) == 0);
        CHECK(steady_clock::now() - started < milliseconds(500));
    }
    { // A stalled partial frame is terminal rather than misread as a new type.
        SocketPair pair;
        CHECK(send(pair.writer, "a", 1, 0) == 1);
        const auto started = steady_clock::now();
        CHECK(receiveLanPayload(pair.reader, result, 3, true, milliseconds(20)) == -1);
        CHECK(WSAGetLastError() == WSAECONNABORTED);
        CHECK(steady_clock::now() - started < milliseconds(500));
    }
    {
        SocketPair pair;
        hasConnected = false;
        CHECK(receiveLanPayload(pair.reader, result, 1, true) == 0);
        hasConnected = true;
    }
}

void checkRewardOptions() {
    messageLevelUpOptions menu;
    menu.optionArr[0] = levelUpOption("Weapon", "Weapon A", "a", {"Description A"}, 12, 0, 2, {"Haste"}, 1);
    menu.optionArr[1] = levelUpOption("Weapon", "Weapon B", "b", {"Description B"}, 13, 0, 1, {"Size"}, 0);
    std::vector<char> packet(menu.getMessageSize());
    menu.serialize(packet.data());
    CHECK(packet.front() == MESSAGE_LEVEL_UP_OPTIONS);
    const std::vector<unsigned char> payload(packet.begin() + 1, packet.end());
    for (size_t size = 0; size < payload.size(); ++size) {
        input(std::vector<unsigned char>(payload.begin(), payload.begin() + size));
        allowEndOfStream = true;
        CHECK(receiveLevelUpOptionsMessage(0) == 0);
        CHECK(levelUpOptionsMessageQueue.empty());
    }
    input(payload);
    CHECK(receiveLevelUpOptionsMessage(0) == static_cast<int>(payload.size()));
    CHECK(levelUpOptionsMessageQueue.size() == 1);
    const auto& received = levelUpOptionsMessageQueue.front();
    CHECK(received.optionArr[0].isModsListNew == 1 && received.optionArr[0].weaponAndItemType == 2);
    CHECK(received.optionArr[1].isModsListNew == 0 && received.optionArr[1].weaponAndItemType == 1);
    CHECK(received.optionArr[0].modsList == menu.optionArr[0].modsList);
    CHECK(received.optionArr[1].modsList == menu.optionArr[1].modsList);
    levelUpOptionsMessageQueue.pop();
}

int main() {
    WSADATA startup{};
    CHECK(WSAStartup(MAKEWORD(2, 2), &startup) == 0);
    checkLanReceive();
    checkRewardOptions();
    using namespace LevelUpChoiceValidation;
    for (int byte = 0; byte < 256; ++byte) {
        const char choice = static_cast<char>(byte);
        CHECK(ValidByte(choice, false) == (byte < 4));
        CHECK(ValidByte(choice, true) == (byte < 5));
        for (Kind kind : {Kind::Select, Kind::Eliminate, Kind::Hold, Kind::Reroll}) {
            PendingOptions pending{42, 0, true};
            const bool expected = kind == Kind::Reroll ? byte == 4 : byte < 4;
            CHECK(Accept(pending, 42, choice, kind) == expected);
        }
    }
    PendingOptions pending{42, 0, true};
    CHECK(Accept(pending, 42, 1, Kind::Select));
    CHECK(!Accept(pending, 42, 1, Kind::Select));
    CHECK(!Accept(pending, 42, 2, Kind::Select));
    CHECK(!Accept(pending, 42, 4, Kind::Reroll));
    pending = {43, 0, true};
    CHECK(!Accept(pending, 42, 1, Kind::Select)); // Previous menu/run ticket.
    CHECK(!Accept(pending, 0, 1, Kind::Select));
    CHECK(Accept(pending, 43, 2, Kind::Eliminate));
    CHECK(!Accept(pending, 43, 2, Kind::Eliminate));
    CHECK(!Accept(pending, 43, 2, Kind::Select));
    CHECK(Accept(pending, 43, 1, Kind::Select));
    pending = {44, 0, true};
    CHECK(Accept(pending, 44, 4, Kind::Reroll));
    CHECK(!Accept(pending, 44, 4, Kind::Reroll));
    pending = {45, 0, true};
    CHECK(!Accept(pending, 44, 4, Kind::Reroll));
    checkReceiver<messageLevelUpClientChoice>(receiveLevelUpClientChoiceMessage, levelUpClientChoiceMessageQueue, true);
    checkReceiver<messageEliminateLevelUpClientChoice>(receiveEliminateLevelUpClientChoiceMessage, eliminateLevelUpClientChoiceMessageQueue, false);
    checkReceiver<messageHoldLevelUpClientChoice>(receiveHoldLevelUpClientChoiceMessage, holdLevelUpClientChoiceMessageQueue, false);

    const auto beforeReset = currentOptionsGeneration(7);
    levelUpOptionNamesMap[7] = 1;
    ResetPendingUpgradeChoices();
    CHECK(currentOptionsGeneration(7) == 0);
    CHECK(levelUpOptionNamesMap.empty());
    CHECK(levelUpClientChoiceMessageQueue.empty());
    CHECK(eliminateLevelUpClientChoiceMessageQueue.empty());
    CHECK(holdLevelUpClientChoiceMessageQueue.empty());
    beginClientOptions(7);
    CHECK(currentOptionsGeneration(7) > beforeReset);
    PendingOptions afterReset{currentOptionsGeneration(7), 0, true};
    CHECK(!Accept(afterReset, beforeReset, 1, Kind::Select));

    std::string value = "unchanged";
    for (unsigned length = 32768; length <= 65535; ++length) {
        input({static_cast<unsigned char>(length >> 8), static_cast<unsigned char>(length)});
        CHECK(receiveString(7, &value) == -1);
        CHECK(value == "unchanged"); CHECK(readCalls == 1);
    }
    for (int failure : {-1, 0, 1}) {
        input({0, 3}, {failure});
        CHECK(receiveString(7, &value) <= 0); CHECK(value == "unchanged");
    }
    for (int failure : {-1, 0, 1, 2}) {
        input({0, 3, 'a', 'b', 'c'}, {2, failure});
        CHECK(receiveString(7, &value) <= 0); CHECK(value == "unchanged");
    }
    for (unsigned length : {0u, 1u, 255u, 32767u}) {
        std::vector<unsigned char> data(length + 2, 'z');
        data[0] = static_cast<unsigned char>(length >> 8); data[1] = static_cast<unsigned char>(length);
        input(data);
        CHECK(receiveString(7, &value) == static_cast<int>(length + 2));
        CHECK(value == std::string(length, 'z'));
    }
    input({0, 3, 'a', 0, 'b'});
    CHECK(receiveString(7, &value) == 5);
    const std::string retained = value;
    input({0, 1, 'x'});
    CHECK(receiveString(7, &value) == 3);
    CHECK(retained == std::string("a\0b", 3)); // Caller owns bytes after receive storage is gone.
    CHECK(value == "x");
    input({0, 1, 'x'});
    CHECK(receiveString(7, nullptr) == -1); CHECK(readCalls == 0);
    std::cout << "PASS: " << assertions << " assertions; production-extracted parser, receive queues and choice validation\n";
}
'''

parts = [prefix]
parts += [function(message_header, 'inline void ' + name + '(') for name in
          ('readByteBufferToShort', 'writeShortToByteBuffer', 'writeStringToByteBuffer', 'writeCharToByteBuffer')]
parts += [
    '#pragma warning(push)\n#pragma warning(disable: 4018 5038)\nconstexpr char MESSAGE_LEVEL_UP_OPTIONS = 1;',
    function(message_header, 'struct levelUpOption\n') + ';',
    function(message_header, 'struct messageLevelUpOptions\n') + ';',
    '#pragma warning(pop)',
    validation, types, state, queue_declarations,
]
for name in ['LevelUpClientChoice', 'EliminateLevelUpClientChoice', 'HoldLevelUpClientChoice']:
    parts.append(function(messages, f'int message{name}::receiveMessage('))
    parts.append(function(network, f'int receive{name}Message('))
parts += [
    function(network, 'void ResetPendingUpgradeChoices('),
    function(network, 'int receiveLanPayload('),
    function(messages, 'int receiveString('),
    function(messages, 'int levelUpOption::receiveMessage('),
    function(messages, 'int messageLevelUpOptions::receiveMessage('),
    function(network, 'int receiveLevelUpOptionsMessage('),
    tests,
]
output = root / 'local/stability-regression'
output.mkdir(parents=True, exist_ok=True)
target = output / 'regression.cpp'
if target.exists():
    import shutil, uuid
    shutil.copy2(target, output / ('regression-' + uuid.uuid4().hex[:8] + '.cpp.bak'))
target.write_text('\n'.join(parts), encoding='utf-8')
print('Extracted production functions to ignored local/stability-regression/regression.cpp')
