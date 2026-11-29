#include <WinSock2.h>
#include "MovementPrediction.h"
#include "MovementModel.h"
#include "NetworkFunctions.h"
#include "CommonFunctions.h"
#include "CodeEvents.h"
#include "TeamRevives.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <deque>
#include <unordered_map>

namespace MovementPrediction {
namespace {
using Json = nlohmann::json;
constexpr size_t maximumPending = 240;
constexpr double interpolationMs = 40.0;
std::atomic<uint32_t> hostEpoch{1};
std::unordered_map<uint32_t, uint32_t> hostAcks;
MovementModel::Predictor local;
double offsetX = 0, offsetY = 0;
bool blocked = true;
unsigned char serverFlags = 0;
uint32_t latestLocalTick = 0;
playerData localHostPose;
bool hasLocalPose = false;
double localFacing = 0;
double spriteFacingSign = 1;
unsigned char localHeld = 0;
uint64_t predictedFrames = 0, predictedBeforeAck = 0, corrections = 0, hardResets = 0;
uint64_t interpolations = 0, entityInterpolations = 0;
uint64_t delayedCommands = 0, delayedSnapshots = 0;
size_t maxPending = 0;
double maxCorrection = 0;

struct Outbound {
    ULONGLONG due;
    std::array<char, 14> bytes;
};
struct Incoming {
    ULONGLONG due;
    playerData state;
};
struct Sample {
    ULONGLONG received;
    double x, y;
};
struct Remote {
    uint32_t epoch = 0, tick = 0;
    std::deque<Sample> samples;
    playerData state;
};
struct Entity {
    std::deque<Sample> samples;
};
std::deque<Outbound> outgoing;
std::deque<Incoming> incoming;
std::unordered_map<uint32_t, Remote> remotes;
std::unordered_map<int, Entity> entities;
std::unordered_map<CInstance*, std::pair<double, double>> drawing;
unsigned delayMs = 0, jitterMs = 0;

bool numeric(const RValue& value) {
    return value.m_Kind == VALUE_REAL || value.m_Kind == VALUE_INT32 ||
        value.m_Kind == VALUE_INT64 || value.m_Kind == VALUE_BOOL;
}

bool active(const RValue& actor, VariableNames name) {
    const auto value = getInstanceVariable(actor, name);
    return numeric(value) && value.ToBoolean();
}

bool localActor(RValue& actor) {
    const auto found = playerMap.find(clientID);
    if (found == playerMap.end() ||
        !g_ModuleInterface->CallBuiltin("instance_exists", {found->second}).ToBoolean()) return false;
    actor = found->second;
    return true;
}

bool controlsBlocked() {
    return !hasConnected || isHost || isClientPaused || hasHostPaused || IsWaitingForParty() ||
        TeamRevives::IsDowned(clientID);
}

ULONGLONG dueTime(uint32_t serial) {
    const int jitter = jitterMs ? static_cast<int>((serial * 1103515245u + 12345u) % (jitterMs * 2 + 1)) -
        static_cast<int>(jitterMs) : 0;
    return GetTickCount64() + (std::max)(0, static_cast<int>(delayMs) + jitter);
}

void writePosition(const RValue& actor, double x, double y) {
    setInstanceVariable(actor, GML_x, x);
    setInstanceVariable(actor, GML_y, y);
}

bool locomotionPose(const playerData& state, const RValue& actor) {
    const auto idle = getInstanceVariable(actor, GML_idleSprite);
    const auto run = getInstanceVariable(actor, GML_runSprite);
    if ((!numeric(idle) && idle.m_Kind != VALUE_REF) ||
        (!numeric(run) && run.m_Kind != VALUE_REF)) return false;
    return state.spriteIndex == idle.ToInt32() || state.spriteIndex == run.ToInt32();
}

void observeLocalPose(const playerData& state, bool newEpoch) {
    RValue actor;
    if (!localActor(actor)) return;
    const bool locomotion = locomotionPose(state, actor);
    if (!hasLocalPose || newEpoch || serverFlags || controlsBlocked() ||
        !locomotion || !locomotionPose(localHostPose, actor))
        localFacing = state.direction;
    if (locomotion) {
        constexpr double radiansPerDegree = 3.14159265358979323846 / 180.0;
        const double horizontalFacing = std::cos(state.direction * radiansPerDegree);
        // Near a vertical aim the native sprite can keep either horizontal
        // facing. Calibrate orientation only when the facing is unambiguous.
        if (std::abs(horizontalFacing) > 0.25 && state.imageXScale != 0)
            spriteFacingSign = std::copysign(1.0, state.imageXScale) *
                std::copysign(1.0, horizontalFacing);
    }
    localHostPose = state;
    hasLocalPose = true;
}

void displayLocalPose(const RValue& actor) {
    if (!hasLocalPose) return;
    const bool predict = !controlsBlocked() && !serverFlags && locomotionPose(localHostPose, actor);
    if (predict) {
        setInstanceVariable(actor, GML_sprite_index,
            getInstanceVariable(actor, localHeld ? GML_runSprite : GML_idleSprite));
        setInstanceVariable(actor, GML_direction, localFacing);
        constexpr double radiansPerDegree = 3.14159265358979323846 / 180.0;
        const double horizontalFacing = std::cos(localFacing * radiansPerDegree);
        double scale = localHostPose.imageXScale;
        if (std::abs(horizontalFacing) > 0.01)
            scale = std::abs(scale) * spriteFacingSign * std::copysign(1.0, horizontalFacing);
        setInstanceVariable(actor, GML_image_xscale, scale);
        setInstanceVariable(actor, GML_isMoving, localHeld != 0);
    } else {
        // Transformations and special poses remain the host's native pose.
        setInstanceVariable(actor, GML_sprite_index, localHostPose.spriteIndex);
        setInstanceVariable(actor, GML_direction, localHostPose.direction);
        setInstanceVariable(actor, GML_image_xscale, localHostPose.imageXScale);
    }
    setInstanceVariable(actor, GML_image_yscale, localHostPose.imageYScale);
    setInstanceVariable(actor, GML_image_index, localHostPose.truncatedImageIndex);
}

void displayLocal() {
    RValue actor;
    if (!local.epoch || !localActor(actor)) return;
    const double x = local.x + offsetX, y = local.y + offsetY;
    writePosition(actor, x, y);
    displayLocalPose(actor);
    clientCamPosX = static_cast<float>(x);
    clientCamPosY = static_cast<float>(y);
}

void pushSample(std::deque<Sample>& samples, double x, double y) {
    const auto now = GetTickCount64();
    if (!samples.empty() && std::hypot(x - samples.back().x, y - samples.back().y) > 160)
        samples.clear();
    samples.push_back({now, x, y});
    while (samples.size() > 16) samples.pop_front();
}

Sample interpolate(std::deque<Sample>& samples) {
    const auto now = GetTickCount64();
    const ULONGLONG target = now > interpolationMs ? now - static_cast<ULONGLONG>(interpolationMs) : 0;
    while (samples.size() > 2 && samples[1].received <= target) samples.pop_front();
    if (samples.size() < 2 || target <= samples.front().received) return samples.front();
    const auto& first = samples[0];
    const auto& second = samples[1];
    if (target >= second.received || first.received == second.received) return second;
    const double t = static_cast<double>(target - first.received) / (second.received - first.received);
    return {target, first.x + (second.x - first.x) * t, first.y + (second.y - first.y) * t};
}

void accept(const playerData& state) {
    if (state.m_playerID == clientID) {
        if (local.epoch && state.movementEpoch < local.epoch) return;
        if (local.epoch == state.movementEpoch && state.movementTick <= latestLocalTick) return;
        const bool newEpoch = local.epoch != state.movementEpoch;
        const double oldX = local.x + offsetX, oldY = local.y + offsetY;
        const auto previousAck = local.acknowledged;
        const double jump = std::hypot(state.xPos - local.serverX, state.yPos - local.serverY);
        if (!local.Reconcile(state.movementEpoch, state.movementAck, state.xPos, state.yPos, state.curSpeed)) return;
        latestLocalTick = state.movementTick;
        serverFlags = state.movementFlags;
        observeLocalPose(state, newEpoch);
        const bool teleport = !newEpoch && jump > 64.0 + std::abs(state.curSpeed) *
            (static_cast<double>(state.movementAck - previousAck) + 1.0);
        if (newEpoch || teleport || serverFlags || controlsBlocked()) {
            local.pending.clear();
            local.x = state.xPos;
            local.y = state.yPos;
            offsetX = offsetY = 0;
            outgoing.clear();
            ++hardResets;
        } else {
            const double errorX = oldX - local.x, errorY = oldY - local.y;
            const double error = std::hypot(errorX, errorY);
            maxCorrection = (std::max)(maxCorrection, error);
            if (error > 0.01) ++corrections;
            if (error < 64) { offsetX = errorX; offsetY = errorY; }
            else { offsetX = offsetY = 0; ++hardResets; }
        }
        return;
    }
    auto& remote = remotes[state.m_playerID];
    if (remote.epoch > state.movementEpoch ||
        (remote.epoch == state.movementEpoch && remote.tick >= state.movementTick)) return;
    if (remote.epoch != state.movementEpoch || state.movementFlags) remote.samples.clear();
    remote.epoch = state.movementEpoch;
    remote.tick = state.movementTick;
    remote.state = state;
    pushSample(remote.samples, state.xPos, state.yPos);
}
}

uint32_t HostEpoch() { return hostEpoch.load(); }

void HostProcessed(uint32_t player, uint32_t sequence) {
    hostAcks[player] = sequence;
}

void FillHostState(playerData& state, const RValue& actor) {
    state.movementEpoch = HostEpoch();
    state.movementAck = hostAcks[state.m_playerID];
    state.movementTick = timeNum;
    state.movementFlags = active(actor, GML_isDashing) ? 1 : 0;
    if (state.curHP <= 0 || TeamRevives::IsDowned(state.m_playerID) || IsWaitingForParty())
        state.movementFlags |= 2;
}

void ResetHostInputs() {
    ++hostEpoch;
    hostAcks.clear();
}

bool ObservePlayer(const playerData& state) {
    if (!state.movementEpoch || !std::isfinite(state.xPos) || !std::isfinite(state.yPos) ||
        !std::isfinite(state.curSpeed) || state.curSpeed < 0 ||
        !std::isfinite(state.direction) || !std::isfinite(state.imageXScale) ||
        !std::isfinite(state.imageYScale)) return false;
    Incoming next{dueTime(state.movementTick), state};
    if (!delayMs) accept(state);
    else {
        ++delayedSnapshots;
        if (incoming.size() >= 256) incoming.pop_front();
        incoming.push_back(std::move(next));
    }
    return true;
}

int SubmitInput(MessageTypes kind, float direction, unsigned char held) {
    RValue actor;
    if (controlsBlocked() || !local.epoch || !localActor(actor) ||
        (serverFlags & 2) || local.pending.size() >= maximumPending) return -1;
    const int horizontal = static_cast<int>((held >> 3) & 1) - static_cast<int>((held >> 2) & 1);
    const int vertical = static_cast<int>(held & 1) - static_cast<int>((held >> 1) & 1);
    const bool dashing = (serverFlags & 1) != 0;
    const auto sequence = local.Predict(dashing ? 0 : horizontal, dashing ? 0 : vertical);
    ++predictedFrames;
    if (!dashing && (horizontal || vertical) && sequence > local.acknowledged) ++predictedBeforeAck;
    maxPending = (std::max)(maxPending, local.pending.size());
    localHeld = held;
    if (!dashing && hasLocalPose && locomotionPose(localHostPose, actor)) {
        if (kind != MESSAGE_INPUT_NO_AIM) localFacing = direction;
        else if (held) {
            const auto target = g_ModuleInterface->CallBuiltin("point_direction", {0.0, 0.0,
                static_cast<double>(horizontal), static_cast<double>(vertical)});
            const auto difference = g_ModuleInterface->CallBuiltin("angle_difference", {localFacing, target});
            localFacing -= std::clamp(difference.ToDouble(), -24.0, 24.0);
        }
    }
    Outbound command{dueTime(sequence), {}};
    int offset = 0;
    writeCharToByteBuffer(command.bytes.data(), kind, offset);
    writeLongToByteBuffer(command.bytes.data(), local.epoch, offset);
    writeLongToByteBuffer(command.bytes.data(), sequence, offset);
    writeFloatToByteBuffer(command.bytes.data(), direction, offset);
    writeCharToByteBuffer(command.bytes.data(), held, offset);
    if (!outgoing.empty()) command.due = (std::max)(command.due, outgoing.back().due);
    outgoing.push_back(command);
    if (delayMs) ++delayedCommands;
    displayLocal();
    return static_cast<int>(command.bytes.size());
}

void Tick() {
    if (!hasConnected || isHost) return;
    const auto now = GetTickCount64();
    while (!incoming.empty() && incoming.front().due <= now) {
        accept(incoming.front().state);
        incoming.pop_front();
    }
    const bool stopped = controlsBlocked() || (serverFlags & 2);
    if (stopped) {
        if (!blocked) {
            local.pending.clear();
            outgoing.clear();
            local.x = local.serverX;
            local.y = local.serverY;
            offsetX = offsetY = 0;
        }
        blocked = true;
        displayLocal();
        return;
    }
    blocked = false;
    while (!outgoing.empty() && outgoing.front().due <= now) {
        auto& command = outgoing.front();
        sendBytesToPlayer(0, command.bytes.data(), static_cast<int>(command.bytes.size()),
            NETWORKING_MESSAGE_RELIABLE_MOVEMENT);
        outgoing.pop_front();
    }
    offsetX *= 0.75;
    offsetY *= 0.75;
    displayLocal();
    for (auto& [id, remote] : remotes) {
        const auto actor = playerMap.find(id);
        if (actor == playerMap.end() || remote.samples.empty() ||
            !g_ModuleInterface->CallBuiltin("instance_exists", {actor->second}).ToBoolean()) continue;
        const auto position = interpolate(remote.samples);
        const double oldX = getInstanceVariable(actor->second, GML_x).ToDouble();
        const double oldY = getInstanceVariable(actor->second, GML_y).ToDouble();
        if (std::hypot(position.x - oldX, position.y - oldY) > 0.001) ++interpolations;
        writePosition(actor->second, position.x, position.y);
        setInstanceVariable(actor->second, GML_direction, remote.state.direction);
        setInstanceVariable(actor->second, GML_image_xscale, remote.state.imageXScale);
        setInstanceVariable(actor->second, GML_image_yscale, remote.state.imageYScale);
        setInstanceVariable(actor->second, GML_sprite_index, remote.state.spriteIndex);
        setInstanceVariable(actor->second, GML_image_index, remote.state.truncatedImageIndex);
    }
}

void ObserveEntity(const RValue& actor) {
    if (isHost || !g_ModuleInterface->CallBuiltin("instance_exists", {actor}).ToBoolean()) return;
    const int id = getInstanceVariable(actor, GML_id).ToInt32();
    if (entities.size() >= 10000 && !entities.contains(id)) return;
    pushSample(entities[id].samples, getInstanceVariable(actor, GML_x).ToDouble(),
        getInstanceVariable(actor, GML_y).ToDouble());
}

void ForgetEntity(const RValue& actor) {
    if (!isHost && g_ModuleInterface->CallBuiltin("instance_exists", {actor}).ToBoolean())
        entities.erase(getInstanceVariable(actor, GML_id).ToInt32());
}

void BeginEntityDraw(CInstance* actor) {
    if (isHost || !hasConnected || controlsBlocked() || !actor) return;
    const int id = getInstanceVariable(actor, GML_id).ToInt32();
    const auto found = entities.find(id);
    if (found == entities.end() || found->second.samples.empty()) return;
    const auto position = interpolate(found->second.samples);
    const double x = getInstanceVariable(actor, GML_x).ToDouble();
    const double y = getInstanceVariable(actor, GML_y).ToDouble();
    drawing[actor] = {x, y};
    if (std::hypot(position.x - x, position.y - y) > 0.001) ++entityInterpolations;
    writePosition(actor, position.x, position.y);
}

void EndEntityDraw(CInstance* actor) {
    const auto found = drawing.find(actor);
    if (found == drawing.end()) return;
    writePosition(actor, found->second.first, found->second.second);
    drawing.erase(found);
}

void Reset() {
    ResetHostInputs();
    local = {};
    offsetX = offsetY = 0;
    latestLocalTick = 0;
    localHostPose = {};
    hasLocalPose = false;
    localFacing = 0;
    spriteFacingSign = 1;
    localHeld = 0;
    serverFlags = 0;
    blocked = true;
    outgoing.clear();
    incoming.clear();
    remotes.clear();
    entities.clear();
    drawing.clear();
    delayMs = jitterMs = 0;
}

Json Snapshot() {
    return {{"local_x", local.x + offsetX}, {"local_y", local.y + offsetY},
        {"local_facing", localFacing}, {"host_facing", localHostPose.direction},
        {"authoritative_sprite", localHostPose.spriteIndex}, {"local_held", localHeld},
        {"server_x", local.serverX}, {"server_y", local.serverY}, {"last_sent", local.sent},
        {"last_ack", local.acknowledged}, {"pending_inputs", local.pending.size()}, {"max_pending", maxPending},
        {"predicted_frames", predictedFrames}, {"predicted_before_ack", predictedBeforeAck},
        {"corrections", corrections}, {"max_correction", maxCorrection}, {"hard_resets", hardResets},
        {"remote_interpolations", interpolations}, {"entity_interpolations", entityInterpolations},
        {"epoch", local.epoch}, {"blocked", blocked}, {"one_way_delay_ms", delayMs}, {"jitter_ms", jitterMs},
        {"test_one_way_ms", delayMs}, {"test_jitter_ms", jitterMs},
        {"delayed_command_count", delayedCommands}, {"delayed_snapshot_count", delayedSnapshots}};
}

#if defined(COOP_TEST_BRIDGE) && COOP_TEST_BRIDGE
void TestSetLatency(unsigned oneWayMs, unsigned variationMs) {
    delayMs = (std::min)(oneWayMs, 500u);
    jitterMs = (std::min)(variationMs, 50u);
}
#endif
}
