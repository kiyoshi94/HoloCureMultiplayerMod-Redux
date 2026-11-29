#pragma comment(lib, "iphlpapi.lib")
#include <WS2tcpip.h>
#include "CodeEvents.h"
#include <YYToolkit/YYTK_Shared.hpp>
#include "CallbackManager/CallbackManagerInterface.h"
#include "ModuleMain.h"
#include "ScriptFunctions.h"
#include "CommonFunctions.h"
#include "NetworkFunctions.h"
#include "SteamLobbyBrowser.h"
#include "Button.h"
#include "TestBridge.h"
#include "TeamOverview.h"
#include "TeamRunStats.h"
#include "TeamSync.h"
#include "TeamRevives.h"
#include "DuetSpecials.h"
#include "TeamLoot.h"
#include "SupportItems.h"
#include "CombatFeedback.h"
#include "MovementPrediction.h"
#include "steam/steam_api.h"
#include <fstream>
#include <iphlpapi.h>
#include <semaphore>
#include <thread>
#include <numbers>
#include <limits>

namespace { std::optional<double> eventNumber(const RValue& value); }

extern menuGrid lanSessionMenuGrid;
extern menuGrid lobbyMenuGrid;
extern menuGrid selectingCharacterMenuGrid;
extern menuGrid selectingMapMenuGrid;
extern CSteamLobbyBrowser* steamLobbyBrowser;
extern std::unordered_map<uint64, uint32_t> steamIDToClientIDMap;
extern std::unordered_map<uint32_t, uint64> clientIDToSteamIDMap;
extern std::unordered_map<uint64, steamConnection> steamIDToConnectionMap;
extern std::unordered_map<std::string, emoteData> emoteDataMap;
extern std::vector<emoteData> emoteOrderedList;
extern std::unordered_map<uint32_t, messageEmote> playerEmoteMap;
extern std::vector<uint32_t> curPlayerIDStack;
extern HWND hWnd;

bool hasJoinedSteamLobby = false;

std::vector<destructableData> createDestructableMessagesList;
std::unordered_map<uint32_t, bool> hasClientPlayerDisconnected;

int lastSentPingMessage = 0;
bool hasSent = false;

bool hasUsedSticker = false;

CInstance* playerManagerInstanceVar = nullptr;

std::unordered_map<CInstance*, instanceData> instanceToIDMap;

std::unordered_map<CInstance*, attackData> attackToIDMap;

std::unordered_map<short, RValue> preCreateMap;

std::unordered_map<short, RValue> vfxMap;

std::unordered_map<short, RValue> afterImageMap;

std::unordered_map<ULONG, SOCKET> listenForClientSocketMap;

bool isAnyInteracting = false;
bool hasClientFinishedInteracting = true;


std::string collidedStickerID;

bool hasSelectedMap = false;
int curSelectedMap = -1;
int curSelectedGameMode = -1;
int curSelectedStageSprite = -1;
int curSteamLobbyMemberIndex = 0;
int curSteamLobbyOptionMemberIndex = 0;
CSteamID curSelectedSteamID;

bool hasHostPaused = false;

bool isClientLeavingGame = false;

extern IP_ADAPTER_ADDRESSES* adapterAddresses;

// TODO: Improve this to assign better IDs
uint32_t curUnusedPlayerID = 1;

std::thread messageHandlerThread;

extern std::binary_semaphore lastTimeReceivedMoveDataMapLock;
extern std::unordered_map<uint32_t, clientMovementQueueData> lastTimeReceivedMoveDataMap;
extern bool isSteamInitialized;

std::unordered_map<int, RValue> clientInstanceMap;

// TODO: Make sure that the additional players will teleport accordingly on the infinite maps when crossing the border

void drawTextOutline(CInstance* Self, double xPos, double yPos, std::string text, double outlineWidth, int outlineColor, double numOutline, double linePixelSeparation, double pixelsBeforeLineBreak, int textColor, double alpha)
{
	RValue** args = new RValue*[10];
	args[0] = new RValue(xPos);
	args[1] = new RValue(yPos);
	args[2] = new RValue(text);
	args[3] = new RValue(outlineWidth);
	args[4] = new RValue(static_cast<double>(outlineColor));
	args[5] = new RValue(numOutline);
	args[6] = new RValue(linePixelSeparation);
	args[7] = new RValue(pixelsBeforeLineBreak);
	args[8] = new RValue(static_cast<double>(textColor));
	args[9] = new RValue(alpha);
	RValue returnVal;
	origDrawTextOutlineScript(Self, nullptr, returnVal, 10, args);
}

bool hasInitializedInputManagerSettings = false;
void WaitingInputManagerStepBefore(std::tuple<CInstance*, CInstance*, CCode*, int, RValue*>&) {
    if (IsWaitingForParty()) callbackManagerInterfacePtr->CancelOriginalFunction();
}

void InputManagerCreateBefore(std::tuple<CInstance*, CInstance*, CCode*, int, RValue*>& Args)
{
	if (!hasInitializedInputManagerSettings)
	{
		printf("Start initializing\n");
		hasInitializedInputManagerSettings = true;
	}
}

inline uint32_t getPlayerID(CInstance* currentPlayerPtr)
{
	for (auto& curPlayerData : playerMap)
	{
		uint32_t playerID = curPlayerData.first;
		RValue playerInstance = curPlayerData.second;
		//		printf("%p %p\n", currentPlayerPtr, playerList[playerIndex].ToInstance());
		if (currentPlayerPtr == playerInstance.ToInstance())
		{
			return playerID;
		}
	}
	// TODO: Should probably designate something else to be the not found ID
	return 100000;
}

void PlayerMouse53After(std::tuple<CInstance*, CInstance*, CCode*, int, RValue*>& Args)
{
}

void PlayerDrawBefore(std::tuple<CInstance*, CInstance*, CCode*, int, RValue*>& Args)
{
	TeamRevives::BeforePlayerDraw(std::get<0>(Args));
	if (hasConnected && isHost)
	{
		CInstance* Self = std::get<0>(Args);
		uint32_t playerID = getPlayerID(getInstanceVariable(Self, GML_id).ToInstance());
		RValue attackController = g_ModuleInterface->CallBuiltin("instance_find", { objAttackControllerIndex, 0 });
		swapPlayerDataPush(playerManagerInstanceVar, attackController, playerID);
	}
}

void PlayerDrawAfter(std::tuple<CInstance*, CInstance*, CCode*, int, RValue*>& Args)
{
	if (hasConnected)
	{
		CInstance* Self = std::get<0>(Args);
		CInstance* Other = std::get<1>(Args);
		RValue returnVal;
		uint32_t playerID = getPlayerID(getInstanceVariable(Self, GML_id).ToInstance());

		if (playerID == 100000)
		{
			return;
		}

		g_ModuleInterface->CallBuiltin("draw_set_halign", { 1 });

		// Draw player num
		double curXPos = getInstanceVariable(Self, GML_x).ToDouble();
		double curYPos = getInstanceVariable(Self, GML_y).ToDouble();
		drawTextOutline(Self, curXPos, curYPos, std::format("P{}", lobbyPlayerDataMap[playerID].playerName), 1, 0x000000, 14, 0, 100, 0xFFFFFF, 1);

		auto& curEmoteMessage = playerEmoteMap[playerID];
		if (!curEmoteMessage.emoteName.empty())
		{
			if (curEmoteMessage.frameDuration > 0)
			{
				auto curEmoteFind = emoteDataMap.find(curEmoteMessage.emoteName);
				if (curEmoteFind != emoteDataMap.end())
				{
					// TODO: Adjust this to scale other image sizes that aren't 512 x 512 down to 64 x 64
					g_ModuleInterface->CallBuiltin("draw_sprite_ext", { curEmoteFind->second.sprite, 0, curXPos - 32, curYPos - 96, .125, .125, 0, 0xFFFFFF, .8 });
				}
				curEmoteMessage.frameDuration--;
			}
		}

		// Draw ping numbers under all clients for the host and only under the host for the clients
		// Equivalent to xor, but probably not as readable
		if ((isHost && playerID != 0) || (!isHost && playerID == 0))
		{
			drawTextOutline(Self, curXPos, curYPos + 10, std::format("{} ms", playerPingMap[playerID]), 1, 0x000000, 14, 0, 100, 0xFFFFFF, 1);
		}

		if (isSteamInitialized)
		{
			auto steamNetworkingSockets = SteamNetworkingSockets();
			if (steamNetworkingSockets)
			{
				SteamNetConnectionRealTimeStatus_t status;
				if (isHost && playerID != 0)
				{
					const auto& steamConnection = steamIDToConnectionMap[clientIDToSteamIDMap[playerID]];
					steamNetworkingSockets->GetConnectionRealTimeStatus(steamConnection.curConnection, &status, 0, NULL);
					// Display the upload speed to the client
					drawTextOutline(Self, curXPos, curYPos + 20, std::format("{:.3} kbps", status.m_flOutBytesPerSec / 1000.0), 1, 0x000000, 14, 0, 100, 0xFFFFFF, 1);
				}
				else if (!isHost && playerID == 0)
				{
					const auto& steamConnection = steamLobbyBrowser->getSteamLobbyHostConnection();
					steamNetworkingSockets->GetConnectionRealTimeStatus(steamConnection.curConnection, &status, 0, NULL);
					// Display the upload speed to the host
					drawTextOutline(Self, curXPos, curYPos + 20, std::format("{:.3} kbps", status.m_flInBytesPerSec / 1000.0), 1, 0x000000, 14, 0, 100, 0xFFFFFF, 1);
				}
			}
		}

		if (clientID == playerID)
		{
			double halfScreenWidth = 320;
			double halfScreenHeight = 180;
			double edgeX = 300;
			double edgeY = 160;
			for (auto& curPlayerData : playerMap)
			{
				uint32_t curPlayerID = curPlayerData.first;
				RValue curPlayerInstance = curPlayerData.second;
				if (playerID == curPlayerID)
				{
					continue;
				}
				double xPos = getInstanceVariable(curPlayerInstance, GML_x).ToDouble();
				double yPos = getInstanceVariable(curPlayerInstance, GML_y).ToDouble();
				RValue arrowDir = g_ModuleInterface->CallBuiltin("point_direction", { curXPos, curYPos, xPos, yPos });
				// Check if the client player isn't on screen
				if (xPos < curXPos - halfScreenWidth - 15 || xPos > curXPos + halfScreenWidth + 15
					|| yPos < curYPos - halfScreenHeight - 15 || yPos > curYPos + halfScreenHeight + 15)
				{
					double clientXPosDiff = xPos - curXPos;
					double clientYPosDiff = yPos - curYPos;
					double clientArrowXPosDiff = 0;
					double clientArrowYPosDiff = 0;
					if (abs(clientXPosDiff / edgeX) > abs(clientYPosDiff / edgeY))
					{
						if (clientXPosDiff > 0)
						{
							clientArrowXPosDiff = edgeX;
						}
						else
						{
							clientArrowXPosDiff = -edgeX;
						}
						clientArrowYPosDiff = clientArrowXPosDiff / clientXPosDiff * clientYPosDiff;
					}
					else
					{
						if (clientYPosDiff > 0)
						{
							clientArrowYPosDiff = edgeY;
						}
						else
						{
							clientArrowYPosDiff = -edgeY;
						}
						clientArrowXPosDiff = clientArrowYPosDiff / clientYPosDiff * clientXPosDiff;
					}
					double clientArrowXPos = curXPos + clientArrowXPosDiff;
					double clientArrowYPos = curYPos + clientArrowYPosDiff;
					g_ModuleInterface->CallBuiltin("draw_sprite_ext", { sprSummonPointerIndex, 0, clientArrowXPos, clientArrowYPos, 1, 1, arrowDir, static_cast<double>(0xFFFFFF), 1 });
					double clientArrowDiffLength = sqrt(clientArrowXPosDiff * clientArrowXPosDiff + clientArrowYPosDiff * clientArrowYPosDiff);
					double clientArrowXDir = clientArrowXPosDiff / clientArrowDiffLength;
					double clientArrowYDir = clientArrowYPosDiff / clientArrowDiffLength;
					drawTextOutline(Self, clientArrowXPos - clientArrowXDir * 30, clientArrowYPos - clientArrowYDir * 30 - 5, std::format("P{}", lobbyPlayerDataMap[curPlayerID].playerName), 1, 0x000000, 14, 0, 100, 0xFFFFFF, 1);

					if ((isHost && curPlayerID != 0) || (!isHost && curPlayerID == 0))
					{
						drawTextOutline(Self, clientArrowXPos - clientArrowXDir * 30, clientArrowYPos - clientArrowYDir * 30 + 5, std::format("{} ms", playerPingMap[curPlayerID]), 1, 0x000000, 14, 0, 100, 0xFFFFFF, 1);
					}
				}
			}
		}

		if (isHost)
		{
			RValue attackController = g_ModuleInterface->CallBuiltin("instance_find", { objAttackControllerIndex, 0 });
			swapPlayerDataPop(playerManagerInstanceVar, attackController);
		}
	}
	TeamRevives::DrawPlayer(std::get<0>(Args));
}

void resetAllData()
{
    MovementPrediction::Reset();
    CombatFeedback::Reset();
	instanceToIDMap.clear();
	pickupableToIDMap.clear();
	preCreateMap.clear();
	vfxMap.clear();
	clientInstanceMap.clear();
	interactableMap.clear();
	clientSocketMap.clear();
	playerDataMap.clear();
	curPlayerIDStack.clear();
	isPlayerCreatedMap.clear();
	playerManagerInstanceVar = nullptr;
	ResetRemoteReward();
	hasClientFinishedInteracting = true;
	isAnyInteracting = false;
	collidedStickerID = "";
	curSteamLobbyMemberIndex = 0;
	curSelectedSteamID = CSteamID();
	hasSelectedMap = false;
	curSelectedMap = -1;
	curSelectedGameMode = -1;
	curSelectedStageSprite = -1;
	availableInstanceIDs = {};
	availableAttackIDs = {};
	availablePickupableIDs = {};
	availablePreCreateIDs = {};
	availableVFXIDs = {};
	availableInteractableIDs = {};
	levelUpPausedList = {};
	currentAnvilRolledMods = {};
	destructableMap.clear();

	clientCamPosX = 0;
	clientCamPosY = 0;

	clientID = 0;
	timeNum = 0;

	isClientUsingBox = false;
	isClientUsingAnvil = false;
	isClientUsingGoldenAnvil = false;
	isClientUsingStamp = false;

	hasObtainedClientID = false;

	isClientPaused = false;
	playerMap.clear();
	playerWeaponMap.clear();
	playerPerksMap.clear();
	playerItemsMapMap.clear();
	playerItemsMap.clear();
	playerAttackIndexMapMap.clear();
	currentStickersMap.clear();
	playerPingMap.clear();
	lobbyPlayerDataMap.clear();
	summonMap.clear();
	customDrawScriptMap.clear();
}

void clientLeaveGame(bool isHostDisconnected)
{
	hasHostPaused = false;
	hasConnected = false;
	if (!isHostDisconnected && messageHandlerThread.joinable())
	{
		// TODO: Maybe potential race condition where it tries to join when it already joined?
		messageHandlerThread.join();
	}
	// TODO: Should probably find a better way to fix this issue other than just setting hasConnected back to true until it reaches the title screen
	hasConnected = true;
	steamLobbyBrowser->leaveLobby();
	closesocket(serverSocket);
	serverSocket = INVALID_SOCKET;
	closesocket(connectClientSocket);
	connectClientSocket = INVALID_SOCKET;
	closesocket(broadcastSocket);
	broadcastSocket = INVALID_SOCKET;
	if (adapterAddresses != NULL)
	{
		free(adapterAddresses);
	}
	adapterAddresses = NULL;
	callbackManagerInterfacePtr->LogToFile(MODNAME, "client left game");
	if (playerManagerInstanceVar != nullptr)
	{
		g_ModuleInterface->CallBuiltin("instance_destroy", { playerManagerInstanceVar });
	}
	// TODO: Try to find a better way to get around attacks not being destroyed after leaving the room
	g_ModuleInterface->CallBuiltin("instance_destroy", { objAttackIndex });
	g_ModuleInterface->CallBuiltin("room_restart", {});
	g_ModuleInterface->CallBuiltin("room_goto", { rmTitle });
	g_ModuleInterface->CallBuiltin("variable_global_set", { "resetLevel", true });
	resetAllData();
	cleanupPlayerGameData();
	cleanupPlayerClientData();
}

void InputControllerObjectStep1Before(std::tuple<CInstance*, CInstance*, CCode*, int, RValue*>& Args)
{
	TeamRevives::Tick();
	DuetSpecials::Tick();
	TeamOverview::Tick();
	TeamRunStats::Tick();
	TeamLoot::Tick();
	TeamSync::Tick();
	CombatFeedback::Tick();
#if defined(COOP_TEST_BRIDGE) && COOP_TEST_BRIDGE
	CoopTestBridge::Tick();
#endif
	if (isSteamInitialized)
	{
		SteamAPI_RunCallbacks();
	}
	CInstance* Self = std::get<0>(Args);
	CInstance* Other = std::get<1>(Args);
	RValue returnVal;
	if (hasConnected)
	{
		handleEmoteMessage();
		handleCharDataMessage();
		if (isHost)
		{
			handleEliminateLevelUpClientChoiceMessage();
			handleClientSpecialAttackMessage();
			handleBoxTakeOptionMessage();
			handleAnvilChooseOptionMessage();
			handleClientGainMoneyMessage();
			handleClientAnvilEnchantMessage();
			handleStickerChooseOptionMessage();
			handleChooseCollabMessage();
			handleInteractFinishedMessage();
			handleHoldLevelUpClientChoiceMessage();
			handleLevelUpClientChoiceMessage();
			for (auto& curClientIDMapping : clientIDToSteamIDMap)
			{
				uint32_t clientPlayerID = curClientIDMapping.first;
				if (lastSentPingMessage != timeNum && timeNum % 60 == 0)
				{
					sendPing(clientPlayerID);
				}
			}
			if (lastSentPingMessage != timeNum && timeNum % 60 == 0)
			{
				lastSentPingMessage = timeNum;
			}
			if (!playerMap.empty())
			{
				sendAllClientPlayerDataMessage();
				sendAllGameDataMessage();
				if (!hasSent)
				{
					// TODO: Should probably add retries in case the message failed to send
					sendAllRoomMessage();
					hasSent = true;
				}
				else
				{
					// TODO: Pretty hacky way of doing stuff a frame after the room message is sent. Should probably do this some other way
					// Make sure that the destructable instances are created after switching rooms
					for (auto& destructable : createDestructableMessagesList)
					{
						sendAllDestructableCreateMessage(destructable);
					}
					createDestructableMessagesList.clear();
				}
				sendAllInstanceCreateMessage();
				sendAllInstanceUpdateMessage();
				sendAllInstanceDeleteMessage();

				sendAllAttackCreateMessage();
				sendAllAttackUpdateMessage();
				sendAllAttackDeleteMessage();
			}
		}
		else
		{
            FlushClientStampCompletion();
			if (isClientLeavingGame)
			{
				clientLeaveGame(true);
				isClientLeavingGame = false;
			}
			handleRoomMessage();
			handleInstanceCreateMessage();
			handleInstanceUpdateMessage();
			handleInstanceDeleteMessage();
			handleClientPlayerDataMessage();
			handleAttackCreateMessage();
			handleAttackUpdateMessage();
			handleAttackDeleteMessage();
			handleClientIDMessage();
			handlePickupableCreateMessage();
			handlePickupableUpdateMessage();
			handlePickupableDeleteMessage();
			handleGameDataMessage();
			handleDestructableCreateMessage();
			handleDestructableBreakMessage();
			handleCautionCreateMessage();
			handlePreCreateUpdateMessage();
			handleVFXUpdateMessage();
			handleInteractableCreateMessage();
			handleInteractableDeleteMessage();
			handleInteractablePlayerInteractedMessage();
			handleStickerPlayerInteractedMessage();
			handleBoxPlayerInteractedMessage();
			handleBuffDataMessage();
			handleReturnToLobby();
			handleLobbyPlayerDisconnected();
			handleHostHasPaused();
			handleHostHasUnpaused();
			handleKaelaOreAmount();

			if (lastSentPingMessage != timeNum && timeNum % 60 == 0)
			{
				sendPing(0);
				lastSentPingMessage = timeNum;
			}
			sendInputMessage(0);
			MovementPrediction::Tick();
		}
	}
}

void instanceSendMessage(CInstance* Self)
{
	// TODO: Find a way to not need every instance to query this variable to reduce potential lag
	RValue forceFullDataSend = getInstanceVariable(Self, GML_forceFullDataSend);
	auto mapInstance = instanceToIDMap.find(Self);
	if (mapInstance == instanceToIDMap.end() || forceFullDataSend.ToBoolean())
	{
		int instanceID = -1;
		if (mapInstance == instanceToIDMap.end())
		{
			instanceID = availableInstanceIDs.front();
		}
		else
		{
			instanceID = mapInstance->second.instanceID;
		}

		if (forceFullDataSend.ToBoolean())
		{
			setInstanceVariable(Self, GML_forceFullDataSend, false);
		}
		
		float xPos = static_cast<float>(getInstanceVariable(Self, GML_x).ToDouble());
		float yPos = static_cast<float>(getInstanceVariable(Self, GML_y).ToDouble());
		float imageXScale = static_cast<float>(getInstanceVariable(Self, GML_image_xscale).ToDouble());
		float imageYScale = static_cast<float>(getInstanceVariable(Self, GML_image_yscale).ToDouble());
		// Probably should change this to uint16_t
		short spriteIndex = static_cast<short>(lround(getInstanceVariable(Self, GML_sprite_index).ToDouble()));
		char truncatedImageIndex = static_cast<char>(getInstanceVariable(Self, GML_image_index).ToDouble());
		bool transparent = getInstanceVariable(Self, GML_transparent).ToBoolean();
		// seems like there's something that doesn't have a sprite at the beginning? Not sure what it is
		// Maybe it's the additional player I created?
		// temp code to just make it work for now
		if (spriteIndex < 0)
		{
			spriteIndex = 0;
		}
		instanceData data(xPos, yPos, 0, 0, imageXScale, imageYScale, spriteIndex, instanceID, truncatedImageIndex, 0, 1, transparent);
		instanceToIDMap[Self] = data;
		//			if (spriteIndex >= 0)
		{
			instancesCreateMessage.addInstance(data);
			if (instancesCreateMessage.numInstances >= instanceCreateDataLen)
			{
				sendAllInstanceCreateMessage();
			}
		}

		availableInstanceIDs.pop();
	}
	else
	{
		float xPos = static_cast<float>(getInstanceVariable(Self, GML_x).ToDouble());
		float yPos = static_cast<float>(getInstanceVariable(Self, GML_y).ToDouble());
		float imageXScale = static_cast<float>(getInstanceVariable(Self, GML_image_xscale).ToDouble());
		float imageYScale = static_cast<float>(getInstanceVariable(Self, GML_image_yscale).ToDouble());
		// Probably should change this to uint16_t
		short spriteIndex = static_cast<short>(lround(getInstanceVariable(Self, GML_sprite_index).ToDouble()));
		char truncatedImageIndex = static_cast<char>(getInstanceVariable(Self, GML_image_index).ToDouble());
		// TODO: Maybe find a way to avoid needing to set a new bit in the hasChangedVar for transparency since it barely changes
		char hasVarChanged = 0;
		instanceData prevData = mapInstance->second;
		// Mark dirty bits if anything has changed
		if (abs(xPos - prevData.xPos) > 1e-3 || abs(yPos - prevData.yPos) > 1e-3)
		{
			setBitInByte(hasVarChanged, 0);
			// Determine if it should send exact
			if (abs(xPos - prevData.xPos) > 32000 / 10 || abs(yPos - prevData.yPos) > 32000 / 10 || prevData.frameCount % 10 == 0)
			{
				setBitInByte(hasVarChanged, 1);
			}
			if (abs(xPos - prevData.xPos) > 127 / 10 || abs(yPos - prevData.yPos) > 127 / 10)
			{
				setBitInByte(hasVarChanged, 2);
			}
		}
		if (abs(imageXScale - prevData.imageXScale) > 1e-3 || abs(imageYScale - prevData.imageYScale) > 1e-3)
		{
			setBitInByte(hasVarChanged, 3);
		}
		if (spriteIndex != prevData.spriteIndex)
		{
			setBitInByte(hasVarChanged, 4);
		}
		instanceData data(xPos, yPos, static_cast<short>((xPos - prevData.xPos) * 10.0), static_cast<short>((yPos - prevData.yPos) * 10.0), imageXScale, imageYScale, spriteIndex, prevData.instanceID, truncatedImageIndex, hasVarChanged, prevData.frameCount + 1, false);
		instanceToIDMap[Self] = data;
		instancesUpdateMessage.addInstance(data);
		if (instancesUpdateMessage.numInstances >= instanceUpdateDataLen)
		{
			sendAllInstanceUpdateMessage();
		}
	}
}

void BaseMobDrawBefore(std::tuple<CInstance*, CInstance*, CCode*, int, RValue*>& args)
{
    MovementPrediction::BeginEntityDraw(std::get<0>(args));
}

void BaseMobDrawAfter(std::tuple<CInstance*, CInstance*, CCode*, int, RValue*>& args)
{
    MovementPrediction::EndEntityDraw(std::get<0>(args));
}

void EnemyStepBefore(std::tuple<CInstance*, CInstance*, CCode*, int, RValue*>& Args)
{
	if (hasConnected)
	{
		CInstance* Self = std::get<0>(Args);
		RValue followTarget = getInstanceVariable(Self, GML_followTarget);
        if (isHost && (followTarget.m_Kind == VALUE_REF || followTarget.m_Kind == VALUE_OBJECT))
        {
            const double x = getInstanceVariable(Self, GML_x).ToDouble();
            const double y = getInstanceVariable(Self, GML_y).ToDouble();
            double nearest = (std::numeric_limits<double>::max)();
            const RValue* target = nullptr;
            for (const auto& player : playerMap) {
                if (TeamRevives::IsEnabled() && TeamRevives::IsUntargetable(player.first)) continue;
                const double dx = getInstanceVariable(player.second, GML_x).ToDouble() - x;
                const double dy = getInstanceVariable(player.second, GML_y).ToDouble() - y;
                if (dx*dx + dy*dy < nearest) { nearest = dx*dx + dy*dy; target = &player.second; }
            }
            if (target) setInstanceVariable(Self, GML_followTarget, *target);
            else callbackManagerInterfacePtr->CancelOriginalFunction();
        }

		if (isHost)
		{
			if (getInstanceVariable(Self, GML_isDead).ToBoolean())
			{
				return;
			}
			// TODO: Use UDP in order to send these messages
			CInstance* Self = std::get<0>(Args);
			instanceSendMessage(Self);
		}
	}
}

void PlayerManagerCreateBefore(std::tuple<CInstance*, CInstance*, CCode*, int, RValue*>& Args)
{
	CInstance* Self = std::get<0>(Args);
	setInstanceVariable(Self, GML_depth, 99);
}

void PlayerManagerStepBefore(std::tuple<CInstance*, CInstance*, CCode*, int, RValue*>& Args)
{
	if (hasConnected)
	{
		CInstance* Self = std::get<0>(Args);
		playerManagerInstanceVar = Self;
		if (!isHost)
		{
			handleLevelUpOptionsMessage(Self);
			SupportItems::ReadGuestInput(Self);
			// TODO: send correct player data, box data?, ...
			// TODO: send over messages for coins, boxes, and stamps to the client side
			g_ModuleInterface->CallBuiltin("variable_instance_set", { Self, "blackFlash", 0 });
			callbackManagerInterfacePtr->CancelOriginalFunction();
		}
		else
		{
            if (IsWaitingForParty()) { callbackManagerInterfacePtr->CancelOriginalFunction(); return; }
			ResolvePendingAnvilUse(Self);
			if (getInstanceVariable(Self, GML_usedSticker).ToBoolean() && isClientUsingStamp)
			{
				RValue stickerID = getInstanceVariable(Self, GML_stickerID);
				if (g_ModuleInterface->CallBuiltin("instance_exists",{stickerID}).ToBoolean())
                    setInstanceVariable(stickerID,GML_stickerID,RValue(collidedStickerID));
				hasUsedSticker = true;
				isClientUsingStamp = false;
			}
			if (!levelUpPausedList.empty() && !getInstanceVariable(Self, GML_paused).ToBoolean())
			{
				RValue playerManager = g_ModuleInterface->CallBuiltin("instance_find", { objPlayerManagerIndex, 0 });
				RValue playerCharacter = getInstanceVariable(playerManager, GML_playerCharacter);
				if (g_ModuleInterface->CallBuiltin("instance_exists", { playerCharacter }).ToBoolean())
				{
					RValue attackController = g_ModuleInterface->CallBuiltin("instance_find", { objAttackControllerIndex, 0 });
					// Do the actual level ups now that the game isn't paused
                    // Native commands can reenter menu hooks. Move the batch
                    // out before invoking them so a new choice cannot invalidate it.
                    std::vector<levelUpPausedData> applying;
                    applying.swap(levelUpPausedList);
					for (auto& levelUpData : applying)
					{
						uint32_t playerID = levelUpData.playerID;
                        if (playerMap.find(playerID)==playerMap.end()) continue;
						swapPlayerDataPush(Self, attackController, playerID);
						processLevelUp(levelUpData, Self);
						swapPlayerDataPop(Self, attackController);
					}
				}
			}
		}
	}
}

void PlayerManagerStepAfter(std::tuple<CInstance*, CInstance*, CCode*, int, RValue*>& Args)
{
	if (hasConnected && isHost)
	{
		CInstance* Self = std::get<0>(Args);
		if (!getInstanceVariable(Self, GML_paused).ToBoolean())
		{
			SupportItems::TickHost();
			if (hasUsedSticker)
			{
				RValue attackController = g_ModuleInterface->CallBuiltin("instance_find", { objAttackControllerIndex, 0 });
				for (auto& curPlayer : playerMap)
				{
					uint32_t playerID = curPlayer.first;
					if (playerID == 0)
					{
						continue;
					}
					swapPlayerDataPush(playerManagerInstanceVar, attackController, playerID);
					RValue returnVal;
					origUpdatePlayerPlayerManagerOtherScript(playerManagerInstanceVar, nullptr, returnVal, 0, nullptr);
					swapPlayerDataPop(playerManagerInstanceVar, attackController);
				}
				hasUsedSticker = false;
			}
		}
	}
}

void PlayerManagerCleanUpBefore(std::tuple<CInstance*, CInstance*, CCode*, int, RValue*>& Args)
{
	if (hasConnected)
	{
		if (isHost)
		{
			RValue attackController = g_ModuleInterface->CallBuiltin("instance_find", { objAttackControllerIndex, 0 });
			g_ModuleInterface->CallBuiltin("instance_destroy", { attackController });
			// TODO: Add more cleanup stuff here
		}
		else
		{
			callbackManagerInterfacePtr->CancelOriginalFunction();
		}
	}
}

void StageManagerCreateBefore(std::tuple<CInstance*, CInstance*, CCode*, int, RValue*>& Args)
{
	if (hasConnected && !isHost)
	{
		/*
		CInstance* Self = std::get<0>(Args);
		callbackManagerInterfacePtr->CancelOriginalFunction();
		g_ModuleInterface->CallBuiltin("instance_destroy", { RValue(Self) });
		*/
	}
}

void StageManagerStepBefore(std::tuple<CInstance*, CInstance*, CCode*, int, RValue*>& Args)
{
	if (hasConnected && !isHost)
	{
		CInstance* Self = std::get<0>(Args);
		// TODO: Probably don't need to set these every frame
		setInstanceVariable(Self, GML_enabledSpawner, RValue(false));
		setInstanceVariable(Self, GML_sequenceSpawn, RValue(false));
	}
}

void CrateSpawnerCreateBefore(std::tuple<CInstance*, CInstance*, CCode*, int, RValue*>& Args)
{
	if (hasConnected && !isHost)
	{
		callbackManagerInterfacePtr->CancelOriginalFunction();
	}
}
void CrateSpawnerStepBefore(std::tuple<CInstance*, CInstance*, CCode*, int, RValue*>& Args)
{
	if (hasConnected && !isHost)
	{
		callbackManagerInterfacePtr->CancelOriginalFunction();
	}
}

void CamStepBefore(std::tuple<CInstance*, CInstance*, CCode*, int, RValue*>& Args)
{
	if (TeamRevives::UpdateCamera(std::get<0>(Args))) { callbackManagerInterfacePtr->CancelOriginalFunction(); return; }
	if (hasConnected && !isHost)
	{
		CInstance* Self = std::get<0>(Args);
		callbackManagerInterfacePtr->CancelOriginalFunction();
		// temp code
		setInstanceVariable(Self, GML_x, RValue(clientCamPosX));
		setInstanceVariable(Self, GML_y, RValue(clientCamPosY));
	}
}

void CloudMakerAlarmBefore(std::tuple<CInstance*, CInstance*, CCode*, int, RValue*>& Args)
{
	if (hasConnected && !isHost)
	{
		callbackManagerInterfacePtr->CancelOriginalFunction();
	}
}

void BaseMobCreateAfter(std::tuple<CInstance*, CInstance*, CCode*, int, RValue*>& Args)
{
}

void AttackDrawBefore(std::tuple<CInstance*, CInstance*, CCode*, int, RValue*>& args)
{
	if (!hasConnected || isHost) return;
	auto* attack = std::get<0>(args);
	for (const auto flag : {GML_customDrawScriptBelow, GML_customDrawScriptAbove, GML_transparent, GML_isEnemy}) {
		const auto value = getInstanceVariable(attack, flag);
		if (value.m_Kind == VALUE_UNDEFINED || value.m_Kind == VALUE_UNSET)
			setInstanceVariable(attack, flag, flag == GML_isEnemy);
	}
}

void AttackCreateBefore(std::tuple<CInstance*, CInstance*, CCode*, int, RValue*>& Args)
{
	if (hasConnected)
	{
		if (!isHost)
		{
			auto* attack = std::get<0>(Args);
			setInstanceVariable(attack, GML_customDrawScriptBelow, false);
			setInstanceVariable(attack, GML_customDrawScriptAbove, false);
			setInstanceVariable(attack, GML_transparent, false);
			setInstanceVariable(attack, GML_isEnemy, true);
			setInstanceVariable(attack, GML_spriteColor, 0xFFFFFF);
			callbackManagerInterfacePtr->CancelOriginalFunction();
		}
		else
		{
			CInstance* Self = std::get<0>(Args);
			RValue creator = getInstanceVariable(Self, GML_creator);
			RValue config = getInstanceVariable(Self, GML_config);
			if (config.m_Kind != VALUE_UNDEFINED && config.m_Kind != VALUE_UNSET)
			{
				RValue origPlayerCreator = getInstanceVariable(config, GML_origPlayerCreator);
				if (origPlayerCreator.m_Kind != VALUE_UNDEFINED && origPlayerCreator.m_Kind != VALUE_UNSET)
				{
					creator = origPlayerCreator;
				}
			}
			uint32_t playerID = getPlayerID(creator.ToInstance());
			RValue attackController = g_ModuleInterface->CallBuiltin("instance_find", { objAttackControllerIndex, 0 });
			swapPlayerDataPush(playerManagerInstanceVar, attackController, playerID);
		}
	}
}

void AttackCreateAfter(std::tuple<CInstance*, CInstance*, CCode*, int, RValue*>& Args)
{
	if (hasConnected && isHost)
	{
		RValue attackController = g_ModuleInterface->CallBuiltin("instance_find", { objAttackControllerIndex, 0 });
		swapPlayerDataPop(playerManagerInstanceVar, attackController);
        DuetSpecials::ObserveAttackCreated(std::get<0>(Args));
	}
}

void AttackStepBefore(std::tuple<CInstance*, CInstance*, CCode*, int, RValue*>& Args)
{
	if (hasConnected)
	{
		if (isHost)
		{
			// TODO: Use UDP in order to send these messages
			CInstance* Self = std::get<0>(Args);
			RValue creator = getInstanceVariable(Self, GML_creator);
			RValue config = getInstanceVariable(Self, GML_config);
			if (config.m_Kind != VALUE_UNDEFINED && config.m_Kind != VALUE_UNSET)
			{
				RValue origPlayerCreator = getInstanceVariable(config, GML_origPlayerCreator);
				if (origPlayerCreator.m_Kind != VALUE_UNDEFINED && origPlayerCreator.m_Kind != VALUE_UNSET)
				{
					creator = origPlayerCreator;
				}
			}
			uint32_t playerID = getPlayerID(creator.ToInstance());
			RValue attackController = g_ModuleInterface->CallBuiltin("instance_find", { objAttackControllerIndex, 0 });
			swapPlayerDataPush(playerManagerInstanceVar, attackController, playerID);

			auto mapAttack = attackToIDMap.find(Self);
			if (mapAttack == attackToIDMap.end())
			{
				DuetSpecials::ObserveAttackReady(Self);
                if (availableAttackIDs.empty()) return;
				int attackID = availableAttackIDs.front();
				float xPos = static_cast<float>(getInstanceVariable(Self, GML_x).ToDouble());
				float yPos = static_cast<float>(getInstanceVariable(Self, GML_y).ToDouble());
				float imageXScale = static_cast<float>(getInstanceVariable(Self, GML_image_xscale).ToDouble());
				float imageYScale = static_cast<float>(getInstanceVariable(Self, GML_image_yscale).ToDouble());
				float imageAngle = static_cast<float>(getInstanceVariable(Self, GML_image_angle).ToDouble());
				float imageAlpha = static_cast<float>(getInstanceVariable(Self, GML_image_alpha).ToDouble());
				// Probably should change this to uint16_t
				short spriteIndex = static_cast<short>(lround(getInstanceVariable(Self, GML_sprite_index).ToDouble()));
				char truncatedImageIndex = static_cast<char>(getInstanceVariable(Self, GML_image_index).ToDouble());
				attackData data(xPos, yPos, 0, 0, imageXScale, imageYScale, imageAngle, imageAlpha, spriteIndex, attackID, truncatedImageIndex, 0, 1);
				attackToIDMap[Self] = data;
				attackCreateMessage.addAttack(data);
				if (attackCreateMessage.numAttacks >= attackCreateDataLen)
				{
					sendAllAttackCreateMessage();
				}

				availableAttackIDs.pop();
			}
			else
			{
				float xPos = static_cast<float>(getInstanceVariable(Self, GML_x).ToDouble());
				float yPos = static_cast<float>(getInstanceVariable(Self, GML_y).ToDouble());
				float imageXScale = static_cast<float>(getInstanceVariable(Self, GML_image_xscale).ToDouble());
				float imageYScale = static_cast<float>(getInstanceVariable(Self, GML_image_yscale).ToDouble());
				float imageAngle = static_cast<float>(getInstanceVariable(Self, GML_image_angle).ToDouble());
				float imageAlpha = static_cast<float>(getInstanceVariable(Self, GML_image_alpha).ToDouble());
				// Probably should change this to uint16_t
				short spriteIndex = static_cast<short>(lround(getInstanceVariable(Self, GML_sprite_index).ToDouble()));
				char truncatedImageIndex = static_cast<char>(getInstanceVariable(Self, GML_image_index).ToDouble());
				
				char hasVarChanged = 0;
				attackData prevData = mapAttack->second;
				// Mark dirty bits if anything has changed
				if (abs(xPos - prevData.xPos) > 1e-3 || abs(yPos - prevData.yPos) > 1e-3)
				{
					setBitInByte(hasVarChanged, 0);
					// Determine if it should send exact
					if (abs(xPos - prevData.xPos) > 32000 / 10 || abs(yPos - prevData.yPos) > 32000 / 10 || prevData.frameCount % 10 == 0)
					{
						setBitInByte(hasVarChanged, 1);
					}
					if (abs(xPos - prevData.xPos) > 127 / 10 || abs(yPos - prevData.yPos) > 127 / 10)
					{
						setBitInByte(hasVarChanged, 2);
					}
				}
				if (abs(imageAngle - prevData.imageAngle) > 1e-3)
				{
					setBitInByte(hasVarChanged, 3);
				}
				if (abs(imageAlpha - prevData.imageAlpha) > 1e-3)
				{
					setBitInByte(hasVarChanged, 4);
				}
				if (abs(imageXScale - prevData.imageXScale) > 1e-3 || abs(imageYScale - prevData.imageYScale) > 1e-3)
				{
					setBitInByte(hasVarChanged, 5);
				}
				if (spriteIndex != prevData.spriteIndex)
				{
					setBitInByte(hasVarChanged, 6);
				}
				attackData data(xPos, yPos, static_cast<short>((xPos - prevData.xPos) * 10.0), static_cast<short>((yPos - prevData.yPos) * 10.0), imageXScale, imageYScale, imageAngle, imageAlpha, spriteIndex, prevData.instanceID, truncatedImageIndex, hasVarChanged, prevData.frameCount + 1);
				attackToIDMap[Self] = data;
				{
					attackUpdateMessage.addAttack(data);
					if (attackUpdateMessage.numAttacks >= attackUpdateDataLen)
					{
						sendAllAttackUpdateMessage();
					}
				}
			}
		}
		else
		{
			callbackManagerInterfacePtr->CancelOriginalFunction();
		}
	}
}

void AttackStepAfter(std::tuple<CInstance*, CInstance*, CCode*, int, RValue*>& Args)
{
	if (hasConnected && isHost)
	{
		RValue attackController = g_ModuleInterface->CallBuiltin("instance_find", { objAttackControllerIndex, 0 });
		swapPlayerDataPop(playerManagerInstanceVar, attackController);
	}
}

// TODO: Should probably change this to set mask_index to an empty sprite and not run collision code at all
void AttackCollisionBaseMobBefore(std::tuple<CInstance*, CInstance*, CCode*, int, RValue*>& Args)
{
	if (hasConnected)
	{
		if (!isHost)
		{
			callbackManagerInterfacePtr->CancelOriginalFunction();
		}
	}
}

void AttackCollisionObstacleBefore(std::tuple<CInstance*, CInstance*, CCode*, int, RValue*>& Args)
{
	if (hasConnected)
	{
		if (!isHost)
		{
			callbackManagerInterfacePtr->CancelOriginalFunction();
		}
	}
}

void AttackCollisionAttackBefore(std::tuple<CInstance*, CInstance*, CCode*, int, RValue*>& Args)
{
	if (hasConnected)
	{
		if (!isHost)
		{
			callbackManagerInterfacePtr->CancelOriginalFunction();
		}
	}
}

void AttackCleanupBefore(std::tuple<CInstance*, CInstance*, CCode*, int, RValue*>& Args)
{
	if (hasConnected)
	{
		if (!isHost)
		{
			callbackManagerInterfacePtr->CancelOriginalFunction();
		}
	}
}

void AttackDestroyBefore(std::tuple<CInstance*, CInstance*, CCode*, int, RValue*>& Args)
{
	if (hasConnected)
	{
		if (isHost)
		{
			CInstance* Self = std::get<0>(Args);
			DuetSpecials::ForgetAttack(Self);
			auto attackFind = attackToIDMap.find(Self);
			if (attackFind != attackToIDMap.end())
			{
				uint16_t attackID = attackFind->second.instanceID;

				attackToIDMap.erase(Self);

				attackDeleteMessage.addAttack(attackID);
				if (attackDeleteMessage.numAttacks >= attackDeleteDataLen)
				{
					sendAllAttackDeleteMessage();
				}

				availableAttackIDs.push(attackID);
			}
		}
	}
}

void PlayerStepBefore(std::tuple<CInstance*, CInstance*, CCode*, int, RValue*>& Args)
{
	if (hasConnected)
	{
		if (!isHost)
		{
			RValue clientCurHP = getInstanceVariable(playerMap[clientID], GML_currentHP);
			RValue clientMaxHP = getInstanceVariable(playerMap[clientID], GML_HP);
			g_ModuleInterface->CallBuiltin("variable_global_set", { "currentHP", clientCurHP });
			g_ModuleInterface->CallBuiltin("variable_global_set", { "maxHP", clientMaxHP });
			callbackManagerInterfacePtr->CancelOriginalFunction();
		}
		else
		{
			CInstance* Self = std::get<0>(Args);
			uint32_t playerID = getPlayerID(getInstanceVariable(Self, GML_id).ToInstance());
			RValue attackController = g_ModuleInterface->CallBuiltin("instance_find", { objAttackControllerIndex, 0 });
			swapPlayerDataPush(playerManagerInstanceVar, attackController, playerID);
			if (TeamRevives::IsDowned(playerID) && !TeamRevives::IsResolvingDefeat()) { callbackManagerInterfacePtr->CancelOriginalFunction(); return; }
			// TODO: Can probably make this update every time the timer goes down a second or if it gains a new stack instead
			// TODO: Seems like if it sends the message too early, the player instance might not have been created yet. Could potentially queue up the message until it does exist
			if (timeNum >= 180 && timeNum % 10 == 0)
			{
				if (playerID != 100000 && playerID != 0)
				{
					RValue buffs = getInstanceVariable(Self, GML_buffs);
					RValue buffsNames = g_ModuleInterface->CallBuiltin("variable_instance_get_names", { buffs });
					int buffsNamesLen = static_cast<int>(lround(g_ModuleInterface->CallBuiltin("array_length", { buffsNames }).ToDouble()));
					std::vector<buffData> buffDataList;
					for (int i = 0; i < buffsNamesLen; i++)
					{
						RValue curBuffName = buffsNames[i];
						RValue curBuff = g_ModuleInterface->CallBuiltin("variable_instance_get", { buffs, curBuffName });
						RValue config = getInstanceVariable(curBuff, GML_config);
						RValue stacks = getInstanceVariable(config, GML_stacks);
						// TODO: Check if the assumption that stacks can't be negative is true since this is a kind of hacky way to signal that stacks doesn't exist
						short stacksValue = -1;
						if (stacks.m_Kind == VALUE_REAL)
						{
							stacksValue = static_cast<short>(lround(stacks.ToDouble()));
						}
						short timer = static_cast<short>(lround(getInstanceVariable(curBuff, GML_timer).ToDouble()));
						buffDataList.push_back(buffData(curBuffName.ToString(), timer, stacksValue));
					}
					sendBuffDataMessage(playerID, buffDataList);
				}
			}
		}
	}
}

void PlayerStepAfter(std::tuple<CInstance*, CInstance*, CCode*, int, RValue*>& Args)
{
	// Pretty hacky way of making sure the global hp is set to the host player
	if (hasConnected && isHost)
	{
		CInstance* Self = std::get<0>(Args);
		RValue attackController = g_ModuleInterface->CallBuiltin("instance_find", { objAttackControllerIndex, 0 });
		handleInputMessage(Self);
		RValue hostCurHP = getInstanceVariable(playerMap[0], GML_currentHP);
		RValue hostMaxHP = getInstanceVariable(playerMap[0], GML_HP);
		g_ModuleInterface->CallBuiltin("variable_global_set", { "currentHP", hostCurHP });
		g_ModuleInterface->CallBuiltin("variable_global_set", { "maxHP", hostMaxHP });
		swapPlayerDataPop(playerManagerInstanceVar, attackController);
	}
}

void PlayerManagerDraw64Before(std::tuple<CInstance*, CInstance*, CCode*, int, RValue*>& Args)
{
    if (IsWaitingForParty()) { callbackManagerInterfacePtr->CancelOriginalFunction(); return; }
	if (hasConnected)
	{
		if (!isHost)
		{
			if (isClientPaused)
			{
				CInstance* Self = std::get<0>(Args);
				RValue prevDepth = getInstanceVariable(Self, GML_depth);
				setInstanceVariable(Self, GML_depth, RValue(-15000));
				g_ModuleInterface->CallBuiltin("draw_set_alpha", { 0.7 });
				g_ModuleInterface->CallBuiltin("draw_rectangle_color", { 0, 0, 10000, 10000, 0, 0, 0, 0, 0 });
				g_ModuleInterface->CallBuiltin("draw_set_alpha", { 1.0 });
				setInstanceVariable(Self, GML_depth, prevDepth);
			}
		}
	}
}

int curOffset = 0;
bool isEmoteMenuOpen = false;
bool isEmoteMenuButtonHeld = false;

bool isKeyPressed(int vKey)
{
	return GetForegroundWindow() == hWnd && (GetAsyncKeyState(vKey) & 0xFFFE) != 0;
}

int selectedEmoteNum = -1;

#define GAMEPAD_A_BUTTON 32769
#define GAMEPAD_Y_BUTTON 32772
#define GAMEPAD_LEFT_BUMPER 32773
#define GAMEPAD_RIGHT_BUMPER 32774

void PlayerManagerDraw64After(std::tuple<CInstance*, CInstance*, CCode*, int, RValue*>& Args)
{
    if (IsWaitingForParty()) {
        if (TeamRunStats::HasFinalReport()) {
            TeamRunStats::Draw();
            return;
        }
        CInstance* self=std::get<0>(Args);
        const auto w=g_ModuleInterface->CallBuiltin("display_get_gui_width",{}).ToDouble();
        const auto h=g_ModuleInterface->CallBuiltin("display_get_gui_height",{}).ToDouble();
        const auto alpha=g_ModuleInterface->CallBuiltin("draw_get_alpha",{});
        const auto color=g_ModuleInterface->CallBuiltin("draw_get_color",{});
        const auto horizontal=g_ModuleInterface->CallBuiltin("draw_get_halign",{});
        const auto vertical=g_ModuleInterface->CallBuiltin("draw_get_valign",{});
        const auto font=g_ModuleInterface->CallBuiltin("draw_get_font",{});
        if (isHost) {
            const auto image=getInstanceVariable(self,GML_paused_screen_sprite);
            if (image.ToInt32()>=0 && g_ModuleInterface->CallBuiltin("sprite_exists",{image}).ToBoolean()) {
                g_ModuleInterface->CallBuiltin("draw_set_alpha",{1.0});
                g_ModuleInterface->CallBuiltin("draw_set_color",{0xFFFFFF});
                g_ModuleInterface->CallBuiltin("draw_sprite_stretched",{image,0,0,0,w,h});
            }
        }
        g_ModuleInterface->CallBuiltin("draw_set_alpha",{0.36});
        g_ModuleInterface->CallBuiltin("draw_set_color",{0x666666});
        g_ModuleInterface->CallBuiltin("draw_rectangle",{0,0,w,h,false});
        g_ModuleInterface->CallBuiltin("draw_set_alpha",{1.0});
        g_ModuleInterface->CallBuiltin("draw_set_color",{0xFFFFFF});
        g_ModuleInterface->CallBuiltin("draw_set_halign",{1});
        g_ModuleInterface->CallBuiltin("draw_set_valign",{1});
        g_ModuleInterface->CallBuiltin("draw_set_font",{-1});
        g_ModuleInterface->CallBuiltin("draw_text",{w*0.5,h*0.5,"Waiting for teammate..."});
        g_ModuleInterface->CallBuiltin("draw_set_alpha",{alpha});
        g_ModuleInterface->CallBuiltin("draw_set_color",{color});
        g_ModuleInterface->CallBuiltin("draw_set_halign",{horizontal});
        g_ModuleInterface->CallBuiltin("draw_set_valign",{vertical});
        g_ModuleInterface->CallBuiltin("draw_set_font",{font});
        return;
    }
	if (hasConnected)
	{
		RValue paused = getInstanceVariable(std::get<0>(Args), GML_paused);
		if (!paused.ToBoolean())
		{
			if (isKeyPressed('E'))
			{
				if (!isEmoteMenuButtonHeld)
				{
					isEmoteMenuOpen = !isEmoteMenuOpen;
					isEmoteMenuButtonHeld = true;
				}
			}
			else
			{
				isEmoteMenuButtonHeld = false;
			}

			if (g_ModuleInterface->CallBuiltin("gamepad_button_check_pressed", { 0, GAMEPAD_Y_BUTTON }).ToBoolean())
			{
				isEmoteMenuOpen = !isEmoteMenuOpen;
			}

			if (!isEmoteMenuOpen)
			{
				selectedEmoteNum = -1;
			}

			if (isEmoteMenuOpen)
			{
				if (g_ModuleInterface->CallBuiltin("mouse_wheel_up", {}).ToBoolean())
				{
					if (curOffset > 0)
					{
						curOffset--;
					}
				}
				else if (g_ModuleInterface->CallBuiltin("mouse_wheel_down", {}).ToBoolean())
				{
					if (curOffset < (emoteDataMap.size() - 1) / 8)
					{
						curOffset++;
					}
				}

				if (g_ModuleInterface->CallBuiltin("gamepad_button_check_pressed", { 0, GAMEPAD_LEFT_BUMPER }).ToBoolean())
				{
					if (curOffset > 0)
					{
						curOffset--;
					}
				}
				else if (g_ModuleInterface->CallBuiltin("gamepad_button_check_pressed", { 0, GAMEPAD_RIGHT_BUMPER }).ToBoolean())
				{
					if (curOffset < (emoteDataMap.size() - 1) / 8)
					{
						curOffset++;
					}
				}

				RValue mouseX = g_ModuleInterface->CallBuiltin("device_mouse_x_to_gui", { 0 });
				RValue mouseY = g_ModuleInterface->CallBuiltin("device_mouse_y_to_gui", { 0 });

				RValue returnVal;
				RValue** args = new RValue*[5];
				args[0] = new RValue();
				args[1] = new RValue("aim_left");
				args[2] = new RValue("aim_right");
				args[3] = new RValue("aim_up");
				args[4] = new RValue("aim_down");
				origInputDirectionScript(globalInstance, nullptr, returnVal, 5, args);

				if (returnVal.m_Kind == VALUE_UNDEFINED)
				{
					if ((mouseX.ToDouble() - 320) * (mouseX.ToDouble() - 320) + (mouseY.ToDouble() - (240 - 48)) * (mouseY.ToDouble() - (240 - 48)) < 142 * 142)
					{
						selectedEmoteNum = lround((atan2(mouseY.ToDouble() - (240 - 48), mouseX.ToDouble() - 320) / std::numbers::pi + 1) * 4 + 6) % 8 + curOffset * 8;
					}
				}
				else
				{
					selectedEmoteNum = (lround(-returnVal.ToDouble() + 450) % 360) / 45 + curOffset * 8;
				}

				if (selectedEmoteNum >= 0 && selectedEmoteNum < emoteOrderedList.size())
				{
					std::string emoteName = emoteOrderedList[selectedEmoteNum].emoteName;
					RValue inputManager = g_ModuleInterface->CallBuiltin("instance_find", { objInputManagerIndex, 0 });
					if (g_ModuleInterface->CallBuiltin("mouse_check_button_pressed", { 1 }).ToBoolean() || g_ModuleInterface->CallBuiltin("gamepad_button_check_pressed", { 0, GAMEPAD_A_BUTTON }).ToBoolean())
					{
						if (isHost)
						{
							playerEmoteMap[0] = messageEmote(0, emoteName);
							for (auto& player : lobbyPlayerDataMap)
							{
								if (player.first == 0)
								{
									continue;
								}
								sendEmoteMessage(player.first, 0, emoteName);
							}
						}
						else
						{
							playerEmoteMap[clientID] = messageEmote(clientID, emoteName);
							sendEmoteMessage(0, clientID, emoteName);
						}
					}
				}

				CInstance* Self = std::get<0>(Args);
				for (int i = curOffset * 8; i < (curOffset + 1) * 8 && i < emoteOrderedList.size(); i++)
				{
					double xPosDiff = sin(i * std::numbers::pi / 4) * 110;
					double yPosDiff = -cos(i * std::numbers::pi / 4) * 110;
					double imageXPos = 320 + xPosDiff - 32;
					double imageYPos = 240 + yPosDiff - 80;
					g_ModuleInterface->CallBuiltin("draw_sprite_ext", { emoteOrderedList[i].sprite, 0, imageXPos, imageYPos, .125, .125, 0, 0xFFFFFF, i == selectedEmoteNum ? .9 : .5});
					drawTextOutline(Self, imageXPos, imageYPos + 64, emoteOrderedList[i].illustrator, 1, 0x000000, 8, 0, 440, 0xFFFFFF, 1);
				}

				g_ModuleInterface->CallBuiltin("draw_set_halign", { 1 });
				drawTextOutline(Self, 320, 350, std::format("{}/{}", curOffset + 1, (emoteOrderedList.size() - 1) / 8 + 1), 1, 0x000000, 8, 0, 440, 0xFFFFFF, 1);
			}
		}

		if (isHost)
		{
			if (isHostWaitingForClientUnpause)
			{
				CInstance* Self = std::get<0>(Args);
				g_ModuleInterface->CallBuiltin("draw_set_halign", { 1 });
				drawTextOutline(Self, 320, 50, "Waiting for players...", 1, 0x000000, 14, 0, 440, 0xFFFFFF, 1);
			}
		}
		else
		{
			if (hasHostPaused && !isClientPaused)
			{
				CInstance* Self = std::get<0>(Args);
				g_ModuleInterface->CallBuiltin("draw_set_halign", { 1 });
				drawTextOutline(Self, 320, 50, "Waiting for players...", 1, 0x000000, 14, 0, 440, 0xFFFFFF, 1);
			}
		}
	}
	if (!isEmoteMenuOpen) TeamOverview::Draw(std::get<0>(Args));
	TeamRunStats::Draw();
	TeamRevives::Draw();
	DuetSpecials::Draw();
	TeamLoot::Draw();
}

void EXPCreateBefore(std::tuple<CInstance*, CInstance*, CCode*, int, RValue*>& Args)
{
	if (hasConnected && !isHost)
	{
		CInstance* Self = std::get<0>(Args);
		g_ModuleInterface->CallBuiltin("variable_instance_set", { Self, "expVal", 0 });
	}
}

std::unordered_map<CInstance*, uint16_t> pickupableToIDMap;
std::unordered_map<uint16_t, std::pair<double, double>> pickupableLastPosMap;
std::unordered_map<short, std::pair<uint32_t, int>> clientPickupableImageIndexMap;

// TODO: Add code for exp and holocoindrop that will have them follow the closest summon
void AllPickupableStepBefore(std::tuple<CInstance*, CInstance*, CCode*, int, RValue*>& Args)
{
	if (hasConnected)
	{
		if (isHost)
		{
			CInstance* Self = std::get<0>(Args);
			float xPos = static_cast<float>(getInstanceVariable(Self, GML_x).ToDouble());
			float yPos = static_cast<float>(getInstanceVariable(Self, GML_y).ToDouble());

			double minDis = 1e20;
			uint32_t pos = UINT32_MAX;
			for (auto& curPlayer : playerMap)
			{
				uint32_t playerID = curPlayer.first;
				if (!TeamRevives::CanPickup(playerID) || !g_ModuleInterface->CallBuiltin("instance_exists", {curPlayer.second}).ToBoolean()) continue;
				RValue playerInstance = curPlayer.second;
				double playerXPos = getInstanceVariable(playerInstance, GML_x).ToDouble();
				double playerYPos = getInstanceVariable(playerInstance, GML_y).ToDouble();
				double disSquared = (playerXPos - xPos) * (playerXPos - xPos) + (playerYPos - yPos) * (playerYPos - yPos);
				if (disSquared < minDis)
				{
					minDis = disSquared;
					pos = playerID;
				}
			}
			if (pos != UINT32_MAX) setInstanceVariable(Self, GML_followPlayerID, playerMap.find(pos)->second);
			else { callbackManagerInterfacePtr->CancelOriginalFunction(); return; }

			// TODO: Use UDP in order to send these messages
			auto mapEXP = pickupableToIDMap.find(Self);
			if (mapEXP == pickupableToIDMap.end())
			{
				if (availablePickupableIDs.empty()) return;
				int expID = availablePickupableIDs.front();
				pickupableToIDMap[Self] = expID;
				// Probably should change this to uint16_t
				short spriteIndex = static_cast<short>(lround(getInstanceVariable(Self, GML_sprite_index).ToDouble()));
				char truncatedImageIndex = static_cast<char>(getInstanceVariable(Self, GML_image_index).ToDouble());
				sendAllPickupableCreateMessage(pickupableData(xPos, yPos, spriteIndex, expID, truncatedImageIndex));
				pickupableLastPosMap[expID] = std::make_pair(xPos, yPos);

				availablePickupableIDs.pop();
			}
			else
			{
				// Probably should change this to uint16_t
				short spriteIndex = static_cast<short>(lround(getInstanceVariable(Self, GML_sprite_index).ToDouble()));
				char truncatedImageIndex = static_cast<char>(getInstanceVariable(Self, GML_image_index).ToDouble());
				auto lastPosFind = pickupableLastPosMap.find(mapEXP->second);
				if (lastPosFind != pickupableLastPosMap.end())
				{
					std::pair<double, double>& lastPos = lastPosFind->second;
					// Skip sending pickupable data if it hasn't moved significantly
					if ((lastPos.first - xPos) * (lastPos.first - xPos) + (lastPos.second - yPos) * (lastPos.second - yPos) > 1e-4)
					{
						pickupableLastPosMap[mapEXP->second] = std::make_pair(xPos, yPos);
						sendAllPickupableUpdateMessage(pickupableData(xPos, yPos, spriteIndex, mapEXP->second, truncatedImageIndex));
					}
				}
				else
				{
					pickupableLastPosMap[mapEXP->second] = std::make_pair(xPos, yPos);
					sendAllPickupableUpdateMessage(pickupableData(xPos, yPos, spriteIndex, mapEXP->second, truncatedImageIndex));
				}
			}
		}
		else
		{
			CInstance* Self = std::get<0>(Args);
			callbackManagerInterfacePtr->CancelOriginalFunction();
			// Stage-placed EXP has no replica animation fields. Its step still
			// runs through this callback while the host's drops arrive.
			const auto createdTime = eventNumber(getInstanceVariable(Self, GML_createdTime));
			const auto spritePlaybackSpeed = eventNumber(getInstanceVariable(Self, GML_spritePlaybackSpeed));
			const auto numSubImages = eventNumber(getInstanceVariable(Self, GML_image_number));
			if (!createdTime || !spritePlaybackSpeed || !numSubImages || *numSubImages < 1 || *spritePlaybackSpeed <= 0)
				return;
			const auto initialFrame = eventNumber(g_ModuleInterface->CallBuiltin("variable_instance_get", {Self, "coopPickupStartFrame"})).value_or(0);
            const double elapsed = (std::max)(0.0, static_cast<double>(timeNum) - *createdTime);
			const double frame = std::fmod(initialFrame + elapsed * *spritePlaybackSpeed / 60.0, *numSubImages);
			setInstanceVariable(Self, GML_image_index, RValue(frame));
		}
	}
}

void AllPickupableCollisionPlayerBefore(std::tuple<CInstance*, CInstance*, CCode*, int, RValue*>& Args)
{
	if (hasConnected && isHost && !TeamRevives::CanPickup(getPlayerID(std::get<1>(Args)))) { callbackManagerInterfacePtr->CancelOriginalFunction(); return; }
	if (hasConnected)
	{
		if (isHost)
		{
			CInstance* Self = std::get<0>(Args);
			RValue initialSpawn = getInstanceVariable(Self, GML_initialSpawn);
			if (!initialSpawn.ToBoolean())
			{
				const auto registered = pickupableToIDMap.find(Self);
				if (registered == pickupableToIDMap.end()) return;
				uint16_t expID = registered->second;
				pickupableToIDMap.erase(registered);
				pickupableLastPosMap.erase(expID);

				sendAllPickupableDeleteMessage(expID);

				availablePickupableIDs.push(expID);
			}
		}
		else
		{
			callbackManagerInterfacePtr->CancelOriginalFunction();
		}
	}
}

void AllPickupableCollisionSummonBefore(std::tuple<CInstance*, CInstance*, CCode*, int, RValue*>& Args)
{
	if (hasConnected)
	{
		if (isHost)
		{
			CInstance* Self = std::get<0>(Args);
			RValue initialSpawn = getInstanceVariable(Self, GML_initialSpawn);
			if (!initialSpawn.ToBoolean())
			{
				RValue getSummon = g_ModuleInterface->CallBuiltin("instance_find", { objSummonIndex, 0 });
				if (getInstanceVariable(getSummon, GML_pickupExp).ToBoolean())
				{
					const auto registered = pickupableToIDMap.find(Self);
					if (registered == pickupableToIDMap.end()) return;
					uint16_t pickupableID = registered->second;
					pickupableToIDMap.erase(registered);
					pickupableLastPosMap.erase(pickupableID);

					sendAllPickupableDeleteMessage(pickupableID);

					availablePickupableIDs.push(pickupableID);
				}
			}
		}
		else
		{
			callbackManagerInterfacePtr->CancelOriginalFunction();
		}
	}
}

void EXPCollisionEXPBefore(std::tuple<CInstance*, CInstance*, CCode*, int, RValue*>& Args)
{
	if (hasConnected && isHost)
	{
		CInstance* Self = std::get<0>(Args);
		RValue initialSpawn = getInstanceVariable(Self, GML_initialSpawn);
		if (!initialSpawn.ToBoolean())
		{
			RValue picked = getInstanceVariable(Self, GML_picked);
			if (!picked.ToBoolean())
			{
				CInstance* Other = std::get<1>(Args);
				RValue SelfID = getInstanceVariable(Self, GML_id);
				RValue OtherID = getInstanceVariable(Other, GML_id);
				// TODO: Not sure if this is exactly the same behavior as in the code
				if (SelfID.m_Pointer > OtherID.m_Pointer)
				{
						const auto registered = pickupableToIDMap.find(Other);
						if (registered == pickupableToIDMap.end()) return;
						uint16_t expID = registered->second;
						pickupableToIDMap.erase(registered);
					pickupableLastPosMap.erase(expID);
						const auto survivor = pickupableToIDMap.find(Self);
						if (survivor != pickupableToIDMap.end()) pickupableLastPosMap.erase(survivor->second);

					sendAllPickupableDeleteMessage(expID);

					availablePickupableIDs.push(expID);
				}
			}
		}
	}
}

void YagooPillarCreateBefore(std::tuple<CInstance*, CInstance*, CCode*, int, RValue*>& Args)
{
	if (hasConnected)
	{
		CInstance* Self = std::get<0>(Args);
		if (!isHost)
		{
			if (abs(getInstanceVariable(Self, GML_depth).ToDouble() - 12345) > 1e-3)
			{
				setInstanceVariable(Self, GML_sprite_index, RValue(sprEmptyIndex));
				callbackManagerInterfacePtr->CancelOriginalFunction();
			}
		}
		else
		{
			// TODO: Not the best way to do this, but should still work (Low priority improve this)
			float xPos = static_cast<float>(getInstanceVariable(Self, GML_x).ToDouble());
			float yPos = static_cast<float>(getInstanceVariable(Self, GML_y).ToDouble());
			short destructableIndex = static_cast<short>(destructableMap.size());
			destructableData data = destructableData(xPos, yPos, destructableIndex, 1);
			destructableMap[destructableIndex] = data;
			setInstanceVariable(Self, GML_destructableID, RValue(destructableIndex));
			createDestructableMessagesList.push_back(data);
		}
	}
}

void DestructableCreateBefore(std::tuple<CInstance*, CInstance*, CCode*, int, RValue*>& Args)
{
	if (hasConnected)
	{
		CInstance* Self = std::get<0>(Args);
		if (!isHost)
		{
			if (abs(getInstanceVariable(Self, GML_depth).ToDouble() - 12345) > 1e-3)
			{
				setInstanceVariable(Self, GML_sprite_index, RValue(sprEmptyIndex));
				callbackManagerInterfacePtr->CancelOriginalFunction();
			}
		}
		else
		{
			// TODO: Not the best way to do this, but should still work (Low priority improve this)
			float xPos = static_cast<float>(getInstanceVariable(Self, GML_x).ToDouble());
			float yPos = static_cast<float>(getInstanceVariable(Self, GML_y).ToDouble());
			short destructableIndex = static_cast<short>(destructableMap.size());
			destructableData data = destructableData(xPos, yPos, destructableIndex, 0);
			destructableMap[destructableIndex] = data;
			setInstanceVariable(Self, GML_destructableID, RValue(destructableIndex));
			createDestructableMessagesList.push_back(data);
		}
	}
}

void ObstacleStepBefore(std::tuple<CInstance*, CInstance*, CCode*, int, RValue*>& Args)
{
	if (hasConnected && !isHost)
	{
		// TODO: Could probably find some better way to do this (low priority)
		CInstance* Self = std::get<0>(Args);
		RValue spriteIndex = getInstanceVariable(Self, GML_sprite_index);
		if (abs(spriteIndex.ToDouble() - sprEmptyIndex) < 1e-3)
		{
			g_ModuleInterface->CallBuiltin("instance_destroy", { Self });
			callbackManagerInterfacePtr->CancelOriginalFunction();
		}
	}
}

void YagooPillarStepBefore(std::tuple<CInstance*, CInstance*, CCode*, int, RValue*>& Args)
{
	if (hasConnected && !isHost)
	{
		// TODO: Could probably find some better way to do this (low priority)
		CInstance* Self = std::get<0>(Args);
		RValue spriteIndex = getInstanceVariable(Self, GML_sprite_index);
		if (abs(spriteIndex.ToDouble() - sprEmptyIndex) < 1e-3)
		{
			g_ModuleInterface->CallBuiltin("instance_destroy", { Self });
			callbackManagerInterfacePtr->CancelOriginalFunction();
		}
	}
}

void AttackControllerCreateBefore(std::tuple<CInstance*, CInstance*, CCode*, int, RValue*>& Args)
{
	if (hasConnected && isHost)
	{
		CInstance* Self = std::get<0>(Args);
		setInstanceVariable(Self, GML_persistent, RValue(true));
	}
}

namespace {
std::optional<double> eventNumber(const RValue& value)
{
	if (value.m_Kind != VALUE_REAL && value.m_Kind != VALUE_INT32 && value.m_Kind != VALUE_INT64)
		return std::nullopt;
	const double number = value.ToDouble();
	return std::isfinite(number) ? std::optional<double>(number) : std::nullopt;
}

void replicateCaution(CInstance* self, uint8_t cautionType)
{
	if (!hasConnected || !isHost || !self)
		return;

	const auto lifetime = eventNumber(getInstanceVariable(self, GML_lifetime));
	if (!lifetime || *lifetime >= 1)
		return;

	// Some effects enter this event without a direction. Leave their native step intact.
	const auto direction = eventNumber(getInstanceVariable(self, GML_dir));
	if (!direction)
		return;

	const double roundedDirection = std::round(*direction);
	if (roundedDirection < (std::numeric_limits<short>::min)() ||
		roundedDirection > (std::numeric_limits<short>::max)())
		return;

	const auto x = eventNumber(getInstanceVariable(self, GML_x));
	const auto y = eventNumber(getInstanceVariable(self, GML_y));
	constexpr float maxCoordinate = (std::numeric_limits<float>::max)();
	if (!x || !y || std::abs(*x) > maxCoordinate || std::abs(*y) > maxCoordinate)
		return;

	sendAllCautionCreateMessage(cautionData(static_cast<float>(*x), static_cast<float>(*y),
		static_cast<short>(roundedDirection), cautionType));
}
}

void CautionStepBefore(std::tuple<CInstance*, CInstance*, CCode*, int, RValue*>& Args)
{
	replicateCaution(std::get<0>(Args), 0);
}

void CautionAttackStepBefore(std::tuple<CInstance*, CInstance*, CCode*, int, RValue*>& Args)
{
	replicateCaution(std::get<0>(Args), 1);
}

#if defined(COOP_TEST_BRIDGE) && COOP_TEST_BRIDGE
bool TestCautionDirectionGuard()
{
	RValue undefined;
	undefined.m_Kind = VALUE_UNDEFINED;
	return !eventNumber(undefined) && eventNumber(RValue(90.0)) == 90.0;
}
#endif

void PreCreateStepBefore(std::tuple<CInstance*, CInstance*, CCode*, int, RValue*>& Args)
{
	if (hasConnected)
	{
		if (isHost)
		{
			CInstance* Self = std::get<0>(Args);
			short waitSpawn = static_cast<short>(lround(getInstanceVariable(Self, GML_waitSpawn).ToDouble()));
			if (waitSpawn >= 1)
			{
				float xPos = static_cast<float>(getInstanceVariable(Self, GML_x).ToDouble());
				float yPos = static_cast<float>(getInstanceVariable(Self, GML_y).ToDouble());
				RValue preCreateMapIndex = getInstanceVariable(Self, GML_preCreateMapIndex);
				if (preCreateMapIndex.m_Kind == VALUE_UNSET || preCreateMapIndex.m_Kind == VALUE_UNDEFINED)
				{
					short preCreateID = availablePreCreateIDs.front();
					availablePreCreateIDs.pop();
					preCreateMapIndex = RValue(preCreateID);
					setInstanceVariable(Self, GML_preCreateMapIndex, preCreateMapIndex);
				}

				short preCreateMapIndexVal = static_cast<short>(lround(preCreateMapIndex.ToDouble()));
				if (waitSpawn == 1)
				{
					// Could technically cause issues, but it would require all the IDs to be used which is unlikely
					availablePreCreateIDs.push(preCreateMapIndexVal);
				}

				sendAllPreCreateUpdateMessage(preCreateData(xPos, yPos, waitSpawn, preCreateMapIndexVal));
			}
		}
		else
		{
			callbackManagerInterfacePtr->CancelOriginalFunction();
		}
	}
}

void VFXStepBefore(std::tuple<CInstance*, CInstance*, CCode*, int, RValue*>& Args)
{
	if (hasConnected)
	{
		if (isHost)
		{
			// TODO: Reenable once I optimize the amount of data being uploaded
			/*
			CInstance* Self = std::get<0>(Args);
			short duration = static_cast<short>(lround(getInstanceVariable(Self, GML_duration).ToDouble()));
			if (duration >= 1)
			{
				float xPos = static_cast<float>(getInstanceVariable(Self, GML_x).ToDouble());
				float yPos = static_cast<float>(getInstanceVariable(Self, GML_y).ToDouble());
				float imageXScale = static_cast<float>(getInstanceVariable(Self, GML_image_xscale).ToDouble());
				float imageYScale = static_cast<float>(getInstanceVariable(Self, GML_image_yscale).ToDouble());
				float imageAngle = static_cast<float>(getInstanceVariable(Self, GML_image_angle).ToDouble());
				float imageAlpha = static_cast<float>(getInstanceVariable(Self, GML_image_alpha).ToDouble());
				short spriteIndex = static_cast<short>(getInstanceVariable(Self, GML_sprite_index).ToDouble());
				short imageIndex = static_cast<short>(getInstanceVariable(Self, GML_image_index).ToDouble());
				int spriteColor = static_cast<int>(getInstanceVariable(Self, GML_spriteColor).ToDouble());
				RValue vfxMapIndex = getInstanceVariable(Self, GML_vfxMapIndex);
				if (vfxMapIndex.m_Kind == VALUE_UNSET || vfxMapIndex.m_Kind == VALUE_UNDEFINED)
				{
					short vfxID = availableVFXIDs.front();
					availableVFXIDs.pop();
					vfxMapIndex = RValue(static_cast<double>(vfxID));
					setInstanceVariable(Self, GML_vfxMapIndex, vfxMapIndex);
				}

				short vfxMapIndexVal = static_cast<short>(lround(vfxMapIndex.ToDouble()));
				if (duration <= 2)
				{
					// Could technically cause issues, but it would require all the IDs to be used which is unlikely
					availableVFXIDs.push(vfxMapIndexVal);
					// Hacky way to signal that it should be destroyed
					imageAlpha = -1;
				}

				sendAllVFXUpdateMessage(vfxData(xPos, yPos, imageXScale, imageYScale, imageAngle, imageAlpha, spriteColor, spriteIndex, imageIndex, vfxMapIndexVal, 0));
			}
			*/
		}
		else
		{
			callbackManagerInterfacePtr->CancelOriginalFunction();
		}
	}
}

void AfterImageStepBefore(std::tuple<CInstance*, CInstance*, CCode*, int, RValue*>& Args)
{
	if (hasConnected)
	{
		if (isHost)
		{
			// TODO: Reenable once I optimize the amount of data being uploaded
			/*
			CInstance* Self = std::get<0>(Args);
			short deathTime = static_cast<short>(lround(getInstanceVariable(Self, GML_deathTime).ToDouble()));
			if (deathTime >= 1)
			{
				float xPos = static_cast<float>(getInstanceVariable(Self, GML_x).ToDouble());
				float yPos = static_cast<float>(getInstanceVariable(Self, GML_y).ToDouble());
				float imageXScale = static_cast<float>(getInstanceVariable(Self, GML_image_xscale).ToDouble());
				float imageYScale = static_cast<float>(getInstanceVariable(Self, GML_image_yscale).ToDouble());
				float imageAngle = static_cast<float>(getInstanceVariable(Self, GML_image_angle).ToDouble());
				float imageAlpha = static_cast<float>(getInstanceVariable(Self, GML_image_alpha).ToDouble());
				short spriteIndex = static_cast<short>(getInstanceVariable(Self, GML_sprite_index).ToDouble());
				short imageIndex = static_cast<short>(getInstanceVariable(Self, GML_image_index).ToDouble());
				int afterImageColor = static_cast<int>(getInstanceVariable(Self, GML_afterimage_color).ToDouble());
				RValue afterImageMapIndex = getInstanceVariable(Self, GML_afterImageMapIndex);
				if (afterImageMapIndex.m_Kind == VALUE_UNSET || afterImageMapIndex.m_Kind == VALUE_UNDEFINED)
				{
					short afterImageID = availableVFXIDs.front();
					availableVFXIDs.pop();
					afterImageMapIndex = RValue(static_cast<double>(afterImageID));
					setInstanceVariable(Self, GML_afterImageMapIndex, afterImageMapIndex);
				}

				short afterImageMapIndexVal = static_cast<short>(lround(afterImageMapIndex.ToDouble()));
				if (deathTime == 1)
				{
					// Could technically cause issues, but it would require all the IDs to be used which is unlikely
					availableVFXIDs.push(afterImageMapIndexVal);
					// Hacky way to signal that it should be destroyed
					imageAlpha = -200000;
				}

				sendAllVFXUpdateMessage(vfxData(xPos, yPos, imageXScale, imageYScale, imageAngle, imageAlpha, afterImageColor, spriteIndex, imageIndex, afterImageMapIndexVal, 1));
			}
			*/
		}
		else
		{
			callbackManagerInterfacePtr->CancelOriginalFunction();
		}
	}
}

void AfterImageAlarmBefore(std::tuple<CInstance*, CInstance*, CCode*, int, RValue*>& Args)
{
	if (hasConnected)
	{
		if (isHost)
		{
			// TODO: Reenable once I optimize the amount of data being uploaded
			/*
			CInstance* Self = std::get<0>(Args);
			float imageAlpha = static_cast<float>(getInstanceVariable(Self, GML_image_alpha).ToDouble());
			if (imageAlpha < 0)
			{
				short afterImageMapIndex = static_cast<short>(lround(getInstanceVariable(Self, GML_afterImageMapIndex).ToDouble()));
				// Could technically cause issues, but it would require all the IDs to be used which is unlikely
				availableVFXIDs.push(afterImageMapIndex);
				// Hacky way of sending over a delete message
				sendAllVFXUpdateMessage(vfxData(0, 0, 0, 0, 0, -1, 0, 0, 0, afterImageMapIndex, 1));
			}
			*/
		}
		else
		{
			callbackManagerInterfacePtr->CancelOriginalFunction();
		}
	}
}

std::unordered_map<short, RValue> interactableMap;

void HoloBoxCreateBefore(std::tuple<CInstance*, CInstance*, CCode*, int, RValue*>& Args)
{
	if (hasConnected && isHost)
	{
		CInstance* Self = std::get<0>(Args);
		float xPos = static_cast<float>(getInstanceVariable(Self, GML_x).ToDouble());
		float yPos = static_cast<float>(getInstanceVariable(Self, GML_y).ToDouble());
		RValue interactableMapIndex = getInstanceVariable(Self, GML_interactableMapIndex);
		if (interactableMapIndex.m_Kind == VALUE_UNSET || interactableMapIndex.m_Kind == VALUE_UNDEFINED)
		{
			short interactableID = availableInteractableIDs.front();
			availableInteractableIDs.pop();
			interactableMapIndex = RValue(static_cast<double>(interactableID));
			setInstanceVariable(Self, GML_interactableMapIndex, interactableMapIndex);
		}

		short interactableMapIndexVal = static_cast<short>(lround(interactableMapIndex.ToDouble()));

		sendAllInteractableCreateMessage(interactableData(xPos, yPos, interactableMapIndexVal, -1, 0));
	}
}

void HoloBoxCreateAfter(std::tuple<CInstance*, CInstance*, CCode*, int, RValue*>& Args)
{
	if (hasConnected)
	{
		CInstance* Self = std::get<0>(Args);
		if (isHost)
		{
			setInstanceVariable(Self, GML_followPlayerID, playerMap[0]);
		}
		else
		{
			setInstanceVariable(Self, GML_followPlayerID, playerMap[clientID]);
		}
	}
}

void HoloAnvilCreateBefore(std::tuple<CInstance*, CInstance*, CCode*, int, RValue*>& Args)
{
	if (hasConnected && isHost)
	{
		CInstance* Self = std::get<0>(Args);
		float xPos = static_cast<float>(getInstanceVariable(Self, GML_x).ToDouble());
		float yPos = static_cast<float>(getInstanceVariable(Self, GML_y).ToDouble());
		RValue interactableMapIndex = getInstanceVariable(Self, GML_interactableMapIndex);
		if (interactableMapIndex.m_Kind == VALUE_UNSET || interactableMapIndex.m_Kind == VALUE_UNDEFINED)
		{
			short interactableID = availableInteractableIDs.front();
			availableInteractableIDs.pop();
			interactableMapIndex = RValue(static_cast<double>(interactableID));
			setInstanceVariable(Self, GML_interactableMapIndex, interactableMapIndex);
		}

		short interactableMapIndexVal = static_cast<short>(lround(interactableMapIndex.ToDouble()));

		sendAllInteractableCreateMessage(interactableData(xPos, yPos, interactableMapIndexVal, -1, 1));
	}
}

void HoloAnvilCreateAfter(std::tuple<CInstance*, CInstance*, CCode*, int, RValue*>& Args)
{
	if (hasConnected)
	{
		CInstance* Self = std::get<0>(Args);
		if (isHost)
		{
			setInstanceVariable(Self, GML_followPlayerID, playerMap[0]);
		}
		else
		{
			setInstanceVariable(Self, GML_followPlayerID, playerMap[clientID]);
		}
	}
}

void GoldenAnvilCreateBefore(std::tuple<CInstance*, CInstance*, CCode*, int, RValue*>& Args)
{
	if (hasConnected && isHost)
	{
		CInstance* Self = std::get<0>(Args);
		float xPos = static_cast<float>(getInstanceVariable(Self, GML_x).ToDouble());
		float yPos = static_cast<float>(getInstanceVariable(Self, GML_y).ToDouble());
		RValue interactableMapIndex = getInstanceVariable(Self, GML_interactableMapIndex);
		if (interactableMapIndex.m_Kind == VALUE_UNSET || interactableMapIndex.m_Kind == VALUE_UNDEFINED)
		{
			short interactableID = availableInteractableIDs.front();
			availableInteractableIDs.pop();
			interactableMapIndex = RValue(static_cast<double>(interactableID));
			setInstanceVariable(Self, GML_interactableMapIndex, interactableMapIndex);
		}

		short interactableMapIndexVal = static_cast<short>(lround(interactableMapIndex.ToDouble()));

		sendAllInteractableCreateMessage(interactableData(xPos, yPos, interactableMapIndexVal, -1, 2));
	}
}

void GoldenAnvilCreateAfter(std::tuple<CInstance*, CInstance*, CCode*, int, RValue*>& Args)
{
	if (hasConnected)
	{
		CInstance* Self = std::get<0>(Args);
		if (isHost)
		{
			setInstanceVariable(Self, GML_followPlayerID, playerMap[0]);
		}
		else
		{
			setInstanceVariable(Self, GML_followPlayerID, playerMap[clientID]);
		}
	}
}

void GoldenHammerCreateBefore(std::tuple<CInstance*, CInstance*, CCode*, int, RValue*>& Args)
{
	if (hasConnected && isHost)
	{
		CInstance* Self = std::get<0>(Args);
		float xPos = static_cast<float>(getInstanceVariable(Self, GML_x).ToDouble());
		float yPos = static_cast<float>(getInstanceVariable(Self, GML_y).ToDouble());
		RValue interactableMapIndex = getInstanceVariable(Self, GML_interactableMapIndex);
		if (interactableMapIndex.m_Kind == VALUE_UNSET || interactableMapIndex.m_Kind == VALUE_UNDEFINED)
		{
			short interactableID = availableInteractableIDs.front();
			availableInteractableIDs.pop();
			interactableMapIndex = RValue(static_cast<double>(interactableID));
			setInstanceVariable(Self, GML_interactableMapIndex, interactableMapIndex);
		}

		short interactableMapIndexVal = static_cast<short>(lround(interactableMapIndex.ToDouble()));

		sendAllInteractableCreateMessage(interactableData(xPos, yPos, interactableMapIndexVal, -1, 3));
	}
}

void GoldenHammerCreateAfter(std::tuple<CInstance*, CInstance*, CCode*, int, RValue*>& Args)
{
	if (hasConnected)
	{
		CInstance* Self = std::get<0>(Args);
		if (isHost)
		{
			setInstanceVariable(Self, GML_followPlayerID, playerMap[0]);
		}
		else
		{
			setInstanceVariable(Self, GML_followPlayerID, playerMap[clientID]);
		}
	}
}

void StickerCreateAfter(std::tuple<CInstance*, CInstance*, CCode*, int, RValue*>& Args)
{
	if (hasConnected)
	{
		CInstance* Self = std::get<0>(Args);
		if (isHost)
		{
			setInstanceVariable(Self, GML_followPlayerID, playerMap[0]);
		}
		else
		{
			setInstanceVariable(Self, GML_followPlayerID, playerMap[clientID]);
		}
	}
}

void HoloBoxCollisionPlayerBefore(std::tuple<CInstance*, CInstance*, CCode*, int, RValue*>& Args)
{
	if (hasConnected && isHost)
	{
		if (isAnyInteracting)
		{
			callbackManagerInterfacePtr->CancelOriginalFunction();
			return;
		}
		RValue gotBox = getInstanceVariable(playerManagerInstanceVar, GML_gotBox);
		RValue gotAnvil = getInstanceVariable(playerManagerInstanceVar, GML_gotAnvil);
		RValue gotGoldenAnvil = getInstanceVariable(playerManagerInstanceVar, GML_gotGoldenAnvil);
		RValue leveled = getInstanceVariable(playerManagerInstanceVar, GML_leveled);
		RValue gotSticker = getInstanceVariable(playerManagerInstanceVar, GML_gotSticker);
		RValue gameOvered = getInstanceVariable(playerManagerInstanceVar, GML_gameOvered);
		RValue gameWon = getInstanceVariable(playerManagerInstanceVar, GML_gameWon);
		RValue gameDone = getInstanceVariable(playerManagerInstanceVar, GML_gameDone);
		RValue paused = getInstanceVariable(playerManagerInstanceVar, GML_paused);
		if (!gotBox.ToBoolean() && !gotAnvil.ToBoolean() && !gotGoldenAnvil.ToBoolean() && !gotSticker.ToBoolean() && !gameOvered.ToBoolean() && !gameWon.ToBoolean() && !gameDone.ToBoolean() && !leveled.ToBoolean() && !paused.ToBoolean())
		{
			CInstance* Self = std::get<0>(Args);
			isAnyInteracting = true;
			CInstance* Other = std::get<1>(Args);
			const uint32_t opener = getPlayerID(getInstanceVariable(Other, GML_id).ToInstance());
            const auto loot = TeamLoot::Claim(TeamLoot::Kind::Box, Self, opener);
            if (!loot) {
                isAnyInteracting = false;
                callbackManagerInterfacePtr->CancelOriginalFunction();
                return;
            }
            const uint32_t playerID = loot->recipient;
            const auto networkId = getInstanceVariable(Self, GML_interactableMapIndex);
            if (networkId.m_Kind != VALUE_REAL && networkId.m_Kind != VALUE_INT32) {
                TeamLoot::CancelBeforeReward(loot->id);
                isAnyInteracting = false;
                callbackManagerInterfacePtr->CancelOriginalFunction();
                return;
            }
            const short id = static_cast<short>(networkId.ToInt32());
            const auto attackController = g_ModuleInterface->CallBuiltin("instance_find", {objAttackControllerIndex, 0});
            const auto playerSnapshot = getInstanceVariable(playerManagerInstanceVar, GML_playerSnapshot);
            if (playerID != 0) swapPlayerDataPush(playerManagerInstanceVar, attackController, playerID);
            RValue result;
            origGetBoxScript(playerManagerInstanceVar, nullptr, result, 0, nullptr);
            const bool captured = CaptureOpenBox(id, playerID);
            const auto amount = getInstanceVariable(playerManagerInstanceVar, GML_boxItemAmount);
            TeamLoot::BeginReward(loot->id, captured ? static_cast<unsigned>(amount.ToInt32()) : 1);
            if (playerID != 0) {
                setInstanceVariable(playerManagerInstanceVar, GML_gotBox, false);
                swapPlayerDataPop(playerManagerInstanceVar, attackController);
                setInstanceVariable(playerManagerInstanceVar, GML_playerSnapshot, playerSnapshot);
                hasClientFinishedInteracting = !captured;
            }
            sendAllInteractableDeleteMessage(id, 0);
            g_ModuleInterface->CallBuiltin("instance_destroy", {Self});
            if (playerID != 0 && !captured) unpauseHost();
            callbackManagerInterfacePtr->CancelOriginalFunction();
		}
		else
		{
			callbackManagerInterfacePtr->CancelOriginalFunction();
		}
	}
}

void HoloAnvilCollisionPlayerBefore(std::tuple<CInstance*, CInstance*, CCode*, int, RValue*>& Args)
{
	if (hasConnected && !isHost)
	{
		callbackManagerInterfacePtr->CancelOriginalFunction();
		return;
	}
	if (hasConnected && isHost)
	{
		if (isAnyInteracting)
		{
			callbackManagerInterfacePtr->CancelOriginalFunction();
			return;
		}
		CInstance* Self = std::get<0>(Args);
		RValue canCollide = getInstanceVariable(Self, GML_canCollide);
		RValue gotSticker = getInstanceVariable(playerManagerInstanceVar, GML_gotSticker);
		RValue gotBox = getInstanceVariable(playerManagerInstanceVar, GML_gotBox);
		RValue gotAnvil = getInstanceVariable(playerManagerInstanceVar, GML_gotAnvil);
		RValue gotGoldenAnvil = getInstanceVariable(playerManagerInstanceVar, GML_gotGoldenAnvil);
		RValue leveled = getInstanceVariable(playerManagerInstanceVar, GML_leveled);
		RValue gameOvered = getInstanceVariable(playerManagerInstanceVar, GML_gameOvered);
		RValue gameWon = getInstanceVariable(playerManagerInstanceVar, GML_gameWon);
		RValue gameDone = getInstanceVariable(playerManagerInstanceVar, GML_gameDone);
		RValue paused = getInstanceVariable(playerManagerInstanceVar, GML_paused);
		if (!gotSticker.ToBoolean() && !gotBox.ToBoolean() && !gotAnvil.ToBoolean() && !gotGoldenAnvil.ToBoolean() && !gameOvered.ToBoolean() && !gameWon.ToBoolean() && !gameDone.ToBoolean() && !leveled.ToBoolean() && !paused.ToBoolean() && canCollide.ToBoolean())
		{
			isAnyInteracting = true;
			CInstance* Other = std::get<1>(Args);
			const uint32_t opener = getPlayerID(getInstanceVariable(Other, GML_id).ToInstance());
            const auto loot = TeamLoot::Claim(TeamLoot::Kind::Anvil, Self, opener);
            if (!loot) {
                isAnyInteracting = false;
                callbackManagerInterfacePtr->CancelOriginalFunction();
                return;
            }
            const uint32_t playerID = loot->recipient;
            const short networkId = static_cast<short>(getInstanceVariable(Self, GML_interactableMapIndex).ToInt32());
            RememberLootObject(networkId);
            TeamLoot::BeginReward(loot->id, 1);
			if (playerID != 100000 && playerID != 0)
			{
				hasClientFinishedInteracting = false;
				setInstanceVariable(playerManagerInstanceVar, GML_paused, RValue(true));
				RValue returnVal;
				origPauseScript(playerManagerInstanceVar, nullptr, returnVal, 0, nullptr);
				sendAllHostHasPausedMessage();

				sendAllInteractablePlayerInteractedMessage(playerID, networkId, 1);
				setInstanceVariable(Self, GML_canCollide, RValue(false));
				setInstanceVariable(playerManagerInstanceVar, GML_anvilID, getInstanceVariable(Self, GML_id));
				RValue alarmTime = 60;
				g_ModuleInterface->SetBuiltin("alarm", Self, 0, alarmTime);
				callbackManagerInterfacePtr->CancelOriginalFunction();
			}
		}
		else
		{
			callbackManagerInterfacePtr->CancelOriginalFunction();
		}
	}
}

void GoldenAnvilCollisionPlayerBefore(std::tuple<CInstance*, CInstance*, CCode*, int, RValue*>& Args)
{
	if (hasConnected && !isHost)
	{
		callbackManagerInterfacePtr->CancelOriginalFunction();
		return;
	}
	if (hasConnected && isHost)
	{
		if (isAnyInteracting)
		{
			callbackManagerInterfacePtr->CancelOriginalFunction();
			return;
		}
		CInstance* Self = std::get<0>(Args);
		RValue canCollide = getInstanceVariable(Self, GML_canCollide);
		RValue gotSticker = getInstanceVariable(playerManagerInstanceVar, GML_gotSticker);
		RValue gotBox = getInstanceVariable(playerManagerInstanceVar, GML_gotBox);
		RValue gotAnvil = getInstanceVariable(playerManagerInstanceVar, GML_gotAnvil);
		RValue gotGoldenAnvil = getInstanceVariable(playerManagerInstanceVar, GML_gotGoldenAnvil);
		RValue leveled = getInstanceVariable(playerManagerInstanceVar, GML_leveled);
		RValue gameOvered = getInstanceVariable(playerManagerInstanceVar, GML_gameOvered);
		RValue gameWon = getInstanceVariable(playerManagerInstanceVar, GML_gameWon);
		RValue gameDone = getInstanceVariable(playerManagerInstanceVar, GML_gameDone);
		RValue paused = getInstanceVariable(playerManagerInstanceVar, GML_paused);
		if (!gotSticker.ToBoolean() && !gotBox.ToBoolean() && !gotAnvil.ToBoolean() && !gotGoldenAnvil.ToBoolean() && !gameOvered.ToBoolean() && !gameWon.ToBoolean() && !gameDone.ToBoolean() && !leveled.ToBoolean() && !paused.ToBoolean() && canCollide.ToBoolean())
		{
			isAnyInteracting = true;
			CInstance* Other = std::get<1>(Args);
			const uint32_t opener = getPlayerID(getInstanceVariable(Other, GML_id).ToInstance());
            const auto loot = TeamLoot::Claim(TeamLoot::Kind::GoldenAnvil, Self, opener);
            if (!loot) {
                isAnyInteracting = false;
                callbackManagerInterfacePtr->CancelOriginalFunction();
                return;
            }
            const uint32_t playerID = loot->recipient;
            const short networkId = static_cast<short>(getInstanceVariable(Self, GML_interactableMapIndex).ToInt32());
            RememberLootObject(networkId);
            TeamLoot::BeginReward(loot->id, 1);
			if (playerID != 100000 && playerID != 0)
			{
				hasClientFinishedInteracting = false;
				setInstanceVariable(playerManagerInstanceVar, GML_paused, RValue(true));
				RValue returnVal;
				origPauseScript(playerManagerInstanceVar, nullptr, returnVal, 0, nullptr);
				sendAllHostHasPausedMessage();

				sendAllInteractablePlayerInteractedMessage(playerID, networkId, 2);
				setInstanceVariable(Self, GML_canCollide, RValue(false));
				setInstanceVariable(playerManagerInstanceVar, GML_anvilID, getInstanceVariable(Self, GML_id));
				RValue alarmTime = 60;
				g_ModuleInterface->SetBuiltin("alarm", Self, 0, alarmTime);
				callbackManagerInterfacePtr->CancelOriginalFunction();
			}
		}
		else
		{
			callbackManagerInterfacePtr->CancelOriginalFunction();
		}
	}
}

void GoldenHammerCleanUpBefore(std::tuple<CInstance*, CInstance*, CCode*, int, RValue*>& Args)
{
	if (hasConnected && isHost)
	{
		CInstance* Self = std::get<0>(Args);
		short interactableMapIndexVal = static_cast<short>(lround(getInstanceVariable(Self, GML_interactableMapIndex).ToDouble()));
		sendAllInteractableDeleteMessage(interactableMapIndexVal, 3);
	}
}

namespace {
std::optional<short> stickerNetworkId(CInstance* stamp) {
    const auto value=getInstanceVariable(stamp,GML_interactableMapIndex);
    if (value.m_Kind!=VALUE_REAL && value.m_Kind!=VALUE_INT32 && value.m_Kind!=VALUE_INT64) return {};
    const double number=value.ToDouble();
    if (!std::isfinite(number) || number<0 || number>32767 || std::floor(number)!=number) return {};
    return static_cast<short>(number);
}
std::optional<short> registerSticker(CInstance* stamp,bool refresh=false) {
    auto id=stickerNetworkId(stamp);
    if (id && !refresh) return id;
    const auto sprite=getInstanceVariable(stamp,GML_sprite_index);
    if (!g_ModuleInterface->CallBuiltin("sprite_exists",{sprite}).ToBoolean()) return {};
    if (!id) {
        if (availableInteractableIDs.empty()) return {};
        id=static_cast<short>(availableInteractableIDs.front());availableInteractableIDs.pop();
        setInstanceVariable(stamp,GML_interactableMapIndex,RValue(static_cast<double>(*id)));
    }
    sendAllInteractableCreateMessage(interactableData(
        static_cast<float>(getInstanceVariable(stamp,GML_x).ToDouble()),
        static_cast<float>(getInstanceVariable(stamp,GML_y).ToDouble()),
        *id,static_cast<short>(sprite.ToInt32()),4));
    return id;
}
}

void StickerCollisionPlayerBefore(std::tuple<CInstance*, CInstance*, CCode*, int, RValue*>& Args)
{
	if (hasConnected && isHost && !TeamRevives::CanPickup(getPlayerID(std::get<1>(Args)))) { callbackManagerInterfacePtr->CancelOriginalFunction(); return; }
	if (hasConnected && isHost)
	{
		if (isAnyInteracting)
		{
			callbackManagerInterfacePtr->CancelOriginalFunction();
			return;
		}

		CInstance* Self = std::get<0>(Args);
		RValue canCollide = getInstanceVariable(Self, GML_canCollide);
		RValue gotSticker = getInstanceVariable(playerManagerInstanceVar, GML_gotSticker);
		RValue gotBox = getInstanceVariable(playerManagerInstanceVar, GML_gotBox);
		RValue gotAnvil = getInstanceVariable(playerManagerInstanceVar, GML_gotAnvil);
		RValue gotGoldenAnvil = getInstanceVariable(playerManagerInstanceVar, GML_gotGoldenAnvil);
		RValue leveled = getInstanceVariable(playerManagerInstanceVar, GML_leveled);
		RValue gameOvered = getInstanceVariable(playerManagerInstanceVar, GML_gameOvered);
		RValue gameWon = getInstanceVariable(playerManagerInstanceVar, GML_gameWon);
		RValue gameDone = getInstanceVariable(playerManagerInstanceVar, GML_gameDone);
		RValue paused = getInstanceVariable(playerManagerInstanceVar, GML_paused);
		if (!gotSticker.ToBoolean() && !gotBox.ToBoolean() && !gotAnvil.ToBoolean() && !gotGoldenAnvil.ToBoolean() && !gameOvered.ToBoolean() && !gameWon.ToBoolean() && !gameDone.ToBoolean() && !leveled.ToBoolean() && !paused.ToBoolean() && canCollide.ToBoolean())
		{
			isAnyInteracting = true;
			CInstance* Other = std::get<1>(Args);
            const uint32_t playerID = getPlayerID(getInstanceVariable(Other, GML_id).ToInstance());
            const auto data = getInstanceVariable(Self, GML_stickerData);
            const auto networkId = registerSticker(Self);
            const auto stamp = data.m_Kind == VALUE_OBJECT ? getInstanceVariable(data, GML_id) : RValue();
            if (!networkId || stamp.m_Kind != VALUE_STRING || stamp.ToString().empty()) {
                isAnyInteracting = false;
                callbackManagerInterfacePtr->CancelOriginalFunction();
                return;
            }
            const auto loot = TeamLoot::Claim(TeamLoot::Kind::Stamp, Self, playerID);
            if (!loot) {
                isAnyInteracting = false;
                callbackManagerInterfacePtr->CancelOriginalFunction();
                return;
            }
            RememberLootObject(*networkId, stamp.ToString());
            TeamLoot::BeginReward(loot->id, 1);
            if (playerID != 0)
            {
				isClientUsingStamp = true;
				hasClientFinishedInteracting = false;
				setInstanceVariable(playerManagerInstanceVar, GML_paused, RValue(true));
				RValue returnVal;
				origPauseScript(playerManagerInstanceVar, nullptr, returnVal, 0, nullptr);
				sendAllHostHasPausedMessage();

                collidedStickerID = stamp.ToString();
                g_ModuleInterface->CallBuiltin("variable_global_set", {"collectedSticker", data});
                setInstanceVariable(playerManagerInstanceVar, GML_stickerID, RValue(Self));
                sendAllStickerPlayerInteractedMessage(playerID, collidedStickerID, *networkId);
				setInstanceVariable(Self, GML_canCollide, RValue(false));
				RValue alarmTime = 60;
				g_ModuleInterface->SetBuiltin("alarm", Self, 0, alarmTime);
				callbackManagerInterfacePtr->CancelOriginalFunction();
			}
		}
		else
		{
			callbackManagerInterfacePtr->CancelOriginalFunction();
		}
	}
}

void StickerStepBefore(std::tuple<CInstance*, CInstance*, CCode*, int, RValue*>& Args)
{
	if (hasConnected && isHost)
	{
		CInstance* Self = std::get<0>(Args);
		if (getInstanceVariable(Self, GML_used).ToBoolean() || (getInstanceVariable(Self, GML_destroyIfNoneLeft).ToBoolean() && getInstanceVariable(Self, GML_stickerData).m_Kind != VALUE_OBJECT))
		{
            if (const auto id=stickerNetworkId(Self)) sendAllInteractableDeleteMessage(*id,4);
		}
	}
}

void TextControllerCreateAfter(std::tuple<CInstance*, CInstance*, CCode*, int, RValue*>& Args)
{
}

int adapterPageNum = 0;
int prevPageButtonNum = -1;
int nextPageButtonNum = -1;

bool coopMenuIsButtonMouseOver = false;
bool steamLobbyMenuIsButtonMouseOver = false;
bool steamLobbyOptionMenuIsButtonMouseOver = false;

void TitleScreenDrawAfter(std::tuple<CInstance*, CInstance*, CCode*, int, RValue*>&)
{
	TeamRunStats::Draw();
	if (!hasConnected) return;
	std::shared_ptr<menuGridData> menu;
	holoCureMenuInterfacePtr->GetCurrentMenuGrid(MODNAME, menu);
	if (menu != selectingSupportMenuGrid.menuGridPtr) return;
	const auto align = g_ModuleInterface->CallBuiltin("draw_get_halign", {});
	const auto font = g_ModuleInterface->CallBuiltin("draw_get_font", {});
	const auto color = g_ModuleInterface->CallBuiltin("draw_get_color", {});
	g_ModuleInterface->CallBuiltin("draw_set_halign", {1});
	g_ModuleInterface->CallBuiltin("draw_set_font", {-1});
	g_ModuleInterface->CallBuiltin("draw_set_color", {0xFFFFFF});
	g_ModuleInterface->CallBuiltin("draw_text", {320, 77, "Choose Support"});
	g_ModuleInterface->CallBuiltin("draw_set_color", {color});
	g_ModuleInterface->CallBuiltin("draw_set_font", {font});
	g_ModuleInterface->CallBuiltin("draw_set_halign", {align});
}

void TitleScreenDrawBefore(std::tuple<CInstance*, CInstance*, CCode*, int, RValue*>& Args)
{
}

int numTimesFailedToConnect = 0;
int numFramesSinceLastBroadcast = 0;
void TitleScreenStepBefore(std::tuple<CInstance*, CInstance*, CCode*, int, RValue*>& Args)
{
	if (hasJoinedSteamLobby)
	{
		CInstance* Self = std::get<0>(Args);
		setInstanceVariable(Self, GML_canControl, RValue(false));
		hasJoinedSteamLobby = false;
	}
	std::shared_ptr<menuGridData> curMenuGridPtr;
	holoCureMenuInterfacePtr->GetCurrentMenuGrid(MODNAME, curMenuGridPtr);
	if (curMenuGridPtr == lanSessionMenuGrid.menuGridPtr || curMenuGridPtr == lobbyMenuGrid.menuGridPtr || curMenuGridPtr == selectingCharacterMenuGrid.menuGridPtr || curMenuGridPtr == selectingMapMenuGrid.menuGridPtr || curMenuGridPtr == selectingSupportMenuGrid.menuGridPtr)
	{
		CInstance* Self = std::get<0>(Args);
		setInstanceVariable(Self, GML_idletime, RValue(0.0));
		if (curMenuGridPtr == lobbyMenuGrid.menuGridPtr || curMenuGridPtr == selectingCharacterMenuGrid.menuGridPtr || curMenuGridPtr == selectingMapMenuGrid.menuGridPtr || curMenuGridPtr == selectingSupportMenuGrid.menuGridPtr)
		{
			// TODO: replace this code with something better
			if (isHost)
			{
				for (auto& curClientIDMapping : clientIDToSteamIDMap)
				{
					uint32_t clientSocketPlayerID = curClientIDMapping.first;
					for (auto& curPlayerData : lobbyPlayerDataMap)
					{
						uint32_t curPlayerID = curPlayerData.first;
						// Skips sending the client's character data to themself
						if (clientSocketPlayerID == curPlayerID)
						{
							continue;
						}
						sendCharDataMessage(clientSocketPlayerID, curPlayerData.second, curPlayerID);
					}
				}
			}
			else
			{
				if (hasObtainedClientID)
				{
					sendCharDataMessage(0, lobbyPlayerDataMap[clientID], clientID);
				}
			}
		}
		if (curMenuGridPtr == lobbyMenuGrid.menuGridPtr)
		{
			if (isHost)
			{
				struct sockaddr_storage clientAddr;
				socklen_t addrLen = sizeof(clientAddr);
				char buffer[6];
				int numbytes = recvfrom(listenSocket, buffer, sizeof(buffer) - 1, 0, (struct sockaddr*)&clientAddr, &addrLen);
				bool hasSentBroadcast = false;
				while (numbytes > 0)
				{
					buffer[numbytes] = '\0';
					// Received broadcast message from client. Create listening socket and broadcast back to let clients know the host address
					if (!hasSentBroadcast && strncmp("From1", buffer, sizeof(buffer) - 1) == 0)
					{
						// TODO: Probably should set a time limit between how often the host broadcasts back
						const char* message = "From2";
						sendto(broadcastSocket, message, 5, 0, broadcastSocketAddr, static_cast<int>(broadcastSocketLen));
						hasSentBroadcast = true;
					}
					numbytes = recvfrom(listenSocket, buffer, sizeof(buffer) - 1, 0, (struct sockaddr*)&clientAddr, &addrLen);
				}
				// TODO: Seems like this has some issues sometimes where if the host is set up after the client, it has trouble connecting?
				fd_set readFDSet;
				FD_ZERO(&readFDSet);
				FD_SET(connectClientSocket, &readFDSet);
				timeval timeout{};
				timeout.tv_sec = 0;
				timeout.tv_usec = 100;
				int result = select(0, &readFDSet, NULL, NULL, &timeout);
				if (result > 0 && FD_ISSET(connectClientSocket, &readFDSet))
				{
					SOCKET clientSocket = accept(connectClientSocket, NULL, NULL);
					if (clientSocket == INVALID_SOCKET)
					{
						DbgPrintEx(LOG_SEVERITY_ERROR, "COULDN'T ACCEPT SOCKET %d\n", WSAGetLastError());
					}
					u_long mode = 1;
					ioctlsocket(clientSocket, FIONBIO, &mode);
					if (clientSocket != INVALID_SOCKET)
					{
						printf("client socket obtained\n");
						uint32_t newClientID = curUnusedPlayerID;
						curUnusedPlayerID++;
						// TODO: Handle if the message isn't sent
						// Workaround to get the code to recognize the client
						clientIDToSteamIDMap[newClientID] = 0;
						clientSocketMap[newClientID] = clientSocket;
						playerPingMap[newClientID] = 0;
						hasClientPlayerDisconnected[newClientID] = false;
						lobbyPlayerDataMap[newClientID] = lobbyPlayerData();
						sendClientIDMessage(newClientID);
						if (!hasConnected)
						{
							// Just to make sure that the thread has ended before trying to create a new thread
							if (messageHandlerThread.joinable())
							{
								messageHandlerThread.join();
							}
							hasConnected = true;
							messageHandlerThread = std::thread(hostReceiveMessageHandler);
						}
					}
				}
			}
			else if (!hasConnected)
			{
				if (serverSocket == INVALID_SOCKET)
				{
					if (numFramesSinceLastBroadcast > 60)
					{
						const char* message = "From1";
						sendto(broadcastSocket, message, 5, 0, broadcastSocketAddr, static_cast<int>(broadcastSocketLen));
						numFramesSinceLastBroadcast = 0;
					}
					numFramesSinceLastBroadcast++;
				}

				struct sockaddr_storage receivedAddr;
				socklen_t addrLen = sizeof(receivedAddr);
				char buffer[6];
				int numbytes = recvfrom(listenSocket, buffer, sizeof(buffer) - 1, 0, (struct sockaddr*)&receivedAddr, &addrLen);
				while (numbytes > 0)
				{
					buffer[numbytes] = '\0';
					// Received broadcast message from host. Try connecting to the host with the received address
					if (serverSocket == INVALID_SOCKET && strncmp("From2", buffer, sizeof(buffer) - 1) == 0)
					{
						auto sinAddr = ((struct sockaddr_in*)&receivedAddr)->sin_addr;
						char strBuffer[16] = { 0 };
						PCSTR hostAddress = inet_ntop(receivedAddr.ss_family, &(sinAddr), strBuffer, 16);
						ULONG addr = sinAddr.S_un.S_addr;

						struct addrinfo* result = NULL, * ptr = NULL, hints;
						ZeroMemory(&hints, sizeof(hints));
						hints.ai_family = AF_INET;
						hints.ai_socktype = SOCK_STREAM;
						hints.ai_protocol = IPPROTO_TCP;
						int iResult = getaddrinfo(hostAddress, GAME_PORT, &hints, &result);

						if (iResult != 0)
						{
							DbgPrintEx(LOG_SEVERITY_ERROR, "Failed to get address info: %d\n", iResult);
							return;
						}

						serverSocket = INVALID_SOCKET;

						for (ptr = result; ptr != NULL; ptr = ptr->ai_next)
						{
							serverSocket = socket(ptr->ai_family, ptr->ai_socktype, ptr->ai_protocol);
							if (serverSocket == INVALID_SOCKET)
							{
								printf("INVALID SOCKET\n");
								continue;
							}
							u_long mode = 1;
							ioctlsocket(serverSocket, FIONBIO, &mode);
							iResult = connect(serverSocket, ptr->ai_addr, (int)ptr->ai_addrlen);
							if (iResult == SOCKET_ERROR)
							{
								if (WSAGetLastError() == WSAEWOULDBLOCK)
								{
									return;
								}
								DbgPrintEx(LOG_SEVERITY_ERROR, "Couldn't connect %d\n", WSAGetLastError());
								closesocket(serverSocket);
								serverSocket = INVALID_SOCKET;
								continue;
							}
							break;
						}
						if (serverSocket != INVALID_SOCKET)
						{
							printf("Connected to host\n");

							// Just to make sure that the thread has ended before trying to create a new thread
							if (messageHandlerThread.joinable())
							{
								messageHandlerThread.join();
							}

							numTimesFailedToConnect = 0;
							hasConnected = true;
							messageHandlerThread = std::thread(clientReceiveMessageHandler);
						}
						freeaddrinfo(result);
					}
					numbytes = recvfrom(listenSocket, buffer, sizeof(buffer) - 1, 0, (struct sockaddr*)&receivedAddr, &addrLen);
				}
				// Check on ongoing connection to see if it has succeeded yet
				if (serverSocket != INVALID_SOCKET)
				{
					if (numTimesFailedToConnect >= 50)
					{
						// Didn't manage to connect, so close the socket and try again
						DbgPrintEx(LOG_SEVERITY_ERROR, "Failed to connect to host");
						closesocket(serverSocket);
						serverSocket = INVALID_SOCKET;
						numTimesFailedToConnect = 0;
						return;
					}
					numTimesFailedToConnect++;
					fd_set writeFDSet;
					FD_ZERO(&writeFDSet);
					FD_SET(serverSocket, &writeFDSet);
					timeval timeout{};
					timeout.tv_sec = 0;
					timeout.tv_usec = 100;
					int result = select(0, NULL, &writeFDSet, NULL, &timeout);
					if (result > 0 && FD_ISSET(serverSocket, &writeFDSet))
					{
						printf("Connected to host\n");

						// Just to make sure that the thread has ended before trying to create a new thread
						if (messageHandlerThread.joinable())
						{
							messageHandlerThread.join();
						}

						numTimesFailedToConnect = 0;
						hasConnected = true;
						messageHandlerThread = std::thread(clientReceiveMessageHandler);
						return;
					}
				}
			}
		}
	}
}

void TitleCharacterDrawBefore(std::tuple<CInstance*, CInstance*, CCode*, int, RValue*>& Args)
{
}

void TitleScreenCreateAfter(std::tuple<CInstance*, CInstance*, CCode*, int, RValue*>& Args)
{
	CInstance* Self = std::get<0>(Args);
	std::shared_ptr<menuGridData> curMenuGridPtr;
	holoCureMenuInterfacePtr->GetCurrentMenuGrid(MODNAME, curMenuGridPtr);
	if (curMenuGridPtr == lobbyMenuGrid.menuGridPtr)
	{
		// Should only happen after the host retries the game when it ends
		setInstanceVariable(Self, GML_canControl, RValue(false));
		RValue disableAlarmVal = -1;
		g_ModuleInterface->SetBuiltin("alarm", Self, 0, disableAlarmVal);
	}
	g_ModuleInterface->CallBuiltin("instance_create_depth", { 0, 0, 0, objCharacterDataIndex });
	RValue strVersion = getInstanceVariable(Self, GML_version);
	callbackManagerInterfacePtr->LogToFile(MODNAME, "HoloCure version %s", strVersion.ToString().data());
	RValue newStrVersion = g_ModuleInterface->CallBuiltin("string_concat", { strVersion, " ", MODNAME });
	setInstanceVariable(Self, GML_version, newStrVersion);
	if (curMenuGridPtr == nullptr)
	{
		hasConnected = false;
	}
}

void TitleScreenMouse53Before(std::tuple<CInstance*, CInstance*, CCode*, int, RValue*>& Args)
{
}

void SummonCreateBefore(std::tuple<CInstance*, CInstance*, CCode*, int, RValue*>& Args)
{
	if (hasConnected && !isHost)
	{
		callbackManagerInterfacePtr->CancelOriginalFunction();
	}
}

void SummonStepBefore(std::tuple<CInstance*, CInstance*, CCode*, int, RValue*>& Args)
{
	if (hasConnected)
	{
		if (isHost)
		{
			// TODO: Use UDP in order to send these messages
			CInstance* Self = std::get<0>(Args);
			RValue varPlayerID = getInstanceVariable(Self, GML_playerID);
			RValue attackController = g_ModuleInterface->CallBuiltin("instance_find", { objAttackControllerIndex, 0 });
			swapPlayerDataPush(playerManagerInstanceVar, attackController, varPlayerID.m_i32);
			instanceSendMessage(Self);
		}
		else
		{
			CInstance* Self = std::get<0>(Args);
			callbackManagerInterfacePtr->CancelOriginalFunction();
			g_ModuleInterface->CallBuiltin("instance_destroy", { RValue(Self) });
		}
	}
}

void SummonStepAfter(std::tuple<CInstance*, CInstance*, CCode*, int, RValue*>& Args)
{
	if (hasConnected)
	{
		if (isHost)
		{
			RValue attackController = g_ModuleInterface->CallBuiltin("instance_find", { objAttackControllerIndex, 0 });
			swapPlayerDataPop(playerManagerInstanceVar, attackController);
		}
	}
}

void OreDepositStepBefore(std::tuple<CInstance*, CInstance*, CCode*, int, RValue*>& Args)
{
	if (hasConnected)
	{
		if (isHost)
		{
			// TODO: Use UDP in order to send these messages
			CInstance* Self = std::get<0>(Args);

			RValue HP = getInstanceVariable(Self, GML_HP);
			RValue rarest = getInstanceVariable(Self, GML_rarest);
			if (HP.ToDouble() < 1 && !rarest.ToBoolean())
			{
				RValue oreType = getInstanceVariable(Self, GML_oreType);
				for (auto& player : playerMap)
				{
					if (player.first == 0)
					{
						continue;
					}
					RValue scripts = getInstanceVariable(player.second, GML_scripts);
					RValue materialGrind = getInstanceVariable(scripts, GML_MaterialGrind);
					if (materialGrind.m_Kind == VALUE_UNDEFINED || materialGrind.m_Kind == VALUE_UNSET)
					{
						continue;
					}
					char oreTypeChar = static_cast<char>(lround(oreType.ToDouble()));
					RValue config = getInstanceVariable(materialGrind, GML_config);
					RValue newOreA = RValue(getInstanceVariable(config, GML_oreA).ToDouble() + (oreTypeChar == 0 ? 1 : 0));
					RValue newOreB = RValue(getInstanceVariable(config, GML_oreB).ToDouble() + (oreTypeChar == 1 ? 1 : 0));
					RValue newOreC = RValue(getInstanceVariable(config, GML_oreC).ToDouble() + (oreTypeChar == 2 ? 1 : 0));
					sendKaelaOreAmountMessage(player.first, static_cast<short>(newOreA.ToDouble()), static_cast<short>(newOreB.ToDouble()), static_cast<short>(newOreC.ToDouble()));
					setInstanceVariable(config, GML_oreA, newOreA);
					setInstanceVariable(config, GML_oreB, newOreB);
					setInstanceVariable(config, GML_oreC, newOreC);
					RValue playerX = getInstanceVariable(player.second, GML_x);
					RValue playerY = getInstanceVariable(player.second, GML_y);
					RValue depth = getInstanceVariable(player.second, GML_depth);
					RValue mineral = g_ModuleInterface->CallBuiltin("instance_create_depth", { playerX, playerY.ToDouble() - 16, depth.ToDouble() - 10, objGetFishIndex });
					setInstanceVariable(mineral, GML_sprite_index, sprKaelaMinerals);
					setInstanceVariable(mineral, GML_image_index, RValue(oreType.ToDouble() + 1));
					setInstanceVariable(mineral, GML_image_speed, 0);
					setInstanceVariable(mineral, GML_waitTime, 30);
					setInstanceVariable(mineral, GML_image_xscale, 2);
					setInstanceVariable(mineral, GML_image_yscale, 2);
				}
				auto mapInstance = instanceToIDMap.find(Self);
				if (mapInstance != instanceToIDMap.end())
				{
					uint16_t instanceID = mapInstance->second.instanceID;
					instanceToIDMap.erase(Self);

					instancesDeleteMessage.addInstance(instanceID);
					if (instancesDeleteMessage.numInstances >= instanceDeleteDataLen)
					{
						sendAllInstanceDeleteMessage();
					}
					availableInstanceIDs.push(instanceID);
				}
				
				g_ModuleInterface->CallBuiltin("instance_destroy", { Self });
				callbackManagerInterfacePtr->CancelOriginalFunction();
			}
			else
			{
				instanceSendMessage(Self);
			}
		}
		else
		{
			callbackManagerInterfacePtr->CancelOriginalFunction();
		}
	}
}

void GetFishAlarm0Before(std::tuple<CInstance*, CInstance*, CCode*, int, RValue*>& Args)
{
	if (hasConnected)
	{
		if (isHost)
		{
			CInstance* Self = std::get<0>(Args);
			auto mapInstance = instanceToIDMap.find(Self);
			instanceSendMessage(Self);
		}
	}
}

void GetFishAlarm1Before(std::tuple<CInstance*, CInstance*, CCode*, int, RValue*>& Args)
{
	if (hasConnected)
	{
		if (isHost)
		{
			CInstance* Self = std::get<0>(Args);
			auto mapInstance = instanceToIDMap.find(Self);
			if (mapInstance != instanceToIDMap.end())
			{
				uint16_t instanceID = mapInstance->second.instanceID;
				instanceToIDMap.erase(Self);

				instancesDeleteMessage.addInstance(instanceID);
				if (instancesDeleteMessage.numInstances >= instanceDeleteDataLen)
				{
					sendAllInstanceDeleteMessage();
				}
				availableInstanceIDs.push(instanceID);
			}

			g_ModuleInterface->CallBuiltin("instance_destroy", { Self });
		}
	}
}

void ShionPortalCollisionPlayerBefore(std::tuple<CInstance*, CInstance*, CCode*, int, RValue*>& Args)
{
	if (hasConnected)
	{
		if (isHost)
		{
			CInstance* Other = std::get<1>(Args);
			uint32_t otherPlayerID = getPlayerID(getInstanceVariable(Other, GML_id).ToInstance());
			if (lobbyPlayerDataMap[otherPlayerID].charName.compare("shion") != 0)
			{
				callbackManagerInterfacePtr->CancelOriginalFunction();
			}
		}
	}
}

void AcerolaJuiceCollisionPlayerBefore(std::tuple<CInstance*, CInstance*, CCode*, int, RValue*>& Args)
{
	if (hasConnected)
	{
		if (isHost)
		{
			CInstance* Other = std::get<1>(Args);
			uint32_t otherPlayerID = getPlayerID(getInstanceVariable(Other, GML_id).ToInstance());
			if (lobbyPlayerDataMap[otherPlayerID].charName.compare("mel") != 0)
			{
				callbackManagerInterfacePtr->CancelOriginalFunction();
			}
		}
	}
}

void SaplingCollisionPlayerBefore(std::tuple<CInstance*, CInstance*, CCode*, int, RValue*>& Args)
{
	if (hasConnected)
	{
		if (isHost)
		{
			CInstance* Other = std::get<1>(Args);
			uint32_t otherPlayerID = getPlayerID(getInstanceVariable(Other, GML_id).ToInstance());
			if (lobbyPlayerDataMap[otherPlayerID].charName.compare("fauna") != 0)
			{
				callbackManagerInterfacePtr->CancelOriginalFunction();
			}
		}
	}
}

void LangOrbCollisionPlayerBefore(std::tuple<CInstance*, CInstance*, CCode*, int, RValue*>& Args)
{
	if (hasConnected)
	{
		if (isHost)
		{
			CInstance* Other = std::get<1>(Args);
			uint32_t otherPlayerID = getPlayerID(getInstanceVariable(Other, GML_id).ToInstance());
			if (lobbyPlayerDataMap[otherPlayerID].charName.compare("iofi") != 0)
			{
				callbackManagerInterfacePtr->CancelOriginalFunction();
			}
		}
	}
}

namespace {
std::vector<bool> merchCollisionSwaps;
#if defined(COOP_TEST_BRIDGE) && COOP_TEST_BRIDGE
uint64_t merchCollisionChecks = 0, merchCollisionBlocked = 0, merchCollisionEligible = 0;
uint32_t merchLastCollector = 100000;
const char* merchLastReason = "none";
const char* merchSkillState = "none";
#endif

void blockMerchCollision(const char* reason)
{
#if defined(COOP_TEST_BRIDGE) && COOP_TEST_BRIDGE
    ++merchCollisionBlocked;
    merchLastReason = reason;
#else
    (void)reason;
#endif
    callbackManagerInterfacePtr->CancelOriginalFunction();
}

bool hasNativeMerchSkill(CInstance* player)
{
#if defined(COOP_TEST_BRIDGE) && COOP_TEST_BRIDGE
    merchSkillState = "scripts_missing_or_not_struct";
#endif
    const auto scripts = getInstanceVariable(player, GML_scripts);
    if (!g_ModuleInterface->CallBuiltin("is_struct", {scripts}).ToBoolean() ||
        !g_ModuleInterface->CallBuiltin("variable_struct_exists", {scripts, "SimpOfAllTime"}).ToBoolean())
        return false;
#if defined(COOP_TEST_BRIDGE) && COOP_TEST_BRIDGE
    merchSkillState = "skill_missing_or_not_struct";
#endif
    const auto skill = g_ModuleInterface->CallBuiltin("variable_struct_get", {scripts, "SimpOfAllTime"});
    if (!g_ModuleInterface->CallBuiltin("is_struct", {skill}).ToBoolean() ||
        !g_ModuleInterface->CallBuiltin("variable_struct_exists", {skill, "config"}).ToBoolean())
        return false;
#if defined(COOP_TEST_BRIDGE) && COOP_TEST_BRIDGE
    merchSkillState = "config_missing_or_not_struct";
#endif
    const auto config = g_ModuleInterface->CallBuiltin("variable_struct_get", {skill, "config"});
    if (!g_ModuleInterface->CallBuiltin("is_struct", {config}).ToBoolean() ||
        !g_ModuleInterface->CallBuiltin("variable_struct_exists", {config, "healArray"}).ToBoolean())
        return false;
#if defined(COOP_TEST_BRIDGE) && COOP_TEST_BRIDGE
    merchSkillState = "heal_array_type_check";
#endif
    return g_ModuleInterface->CallBuiltin("is_array", {
        g_ModuleInterface->CallBuiltin("variable_struct_get", {config, "healArray"})}).ToBoolean();
}
}

void HololiveMerchCollisionPlayerBefore(std::tuple<CInstance*, CInstance*, CCode*, int, RValue*>& Args)
{
    merchCollisionSwaps.push_back(false);
    if (!hasConnected) return;
#if defined(COOP_TEST_BRIDGE) && COOP_TEST_BRIDGE
    ++merchCollisionChecks;
#endif
    if (!isHost) {
        blockMerchCollision("guest_replica");
        return;
    }
    CInstance* collector = std::get<1>(Args);
    if (!collector) {
        blockMerchCollision("collector_unavailable");
        return;
    }
    const auto playerID = getPlayerID(getInstanceVariable(collector, GML_id).ToInstance());
#if defined(COOP_TEST_BRIDGE) && COOP_TEST_BRIDGE
    merchLastCollector = playerID;
#endif
    const auto lobby = lobbyPlayerDataMap.find(playerID);
    // An Ollie without this skill can touch another Ollie's merch. Native
    // collision code reads the collector's scripts.SimpOfAllTime directly.
    if (lobby == lobbyPlayerDataMap.end() || lobby->second.charName != "ollie" ||
        !TeamRevives::CanPickup(playerID) || !hasNativeMerchSkill(collector)) {
        blockMerchCollision("ineligible_collector");
        return;
    }
    const auto controller = g_ModuleInterface->CallBuiltin("instance_find", {objAttackControllerIndex, 0});
    if (!playerManagerInstanceVar || !g_ModuleInterface->CallBuiltin("instance_exists", {controller}).ToBoolean()) {
        blockMerchCollision("manager_or_controller_unavailable");
        return;
    }
    swapPlayerDataPush(playerManagerInstanceVar, controller, playerID);
    merchCollisionSwaps.back() = true;
#if defined(COOP_TEST_BRIDGE) && COOP_TEST_BRIDGE
    ++merchCollisionEligible;
    merchLastReason = "eligible";
#endif
}

void HololiveMerchCollisionPlayerAfter(std::tuple<CInstance*, CInstance*, CCode*, int, RValue*>&)
{
    if (merchCollisionSwaps.empty()) return;
    const bool swapped = merchCollisionSwaps.back();
    merchCollisionSwaps.pop_back();
    if (swapped && hasConnected && isHost && playerManagerInstanceVar)
        swapPlayerDataPop(playerManagerInstanceVar,
            g_ModuleInterface->CallBuiltin("instance_find", {objAttackControllerIndex, 0}));
}

#if defined(COOP_TEST_BRIDGE) && COOP_TEST_BRIDGE
nlohmann::json TestMerchCollisionSnapshot()
{
    return {{"checks", merchCollisionChecks}, {"blocked", merchCollisionBlocked},
        {"eligible", merchCollisionEligible}, {"last_reason", merchLastReason},
        {"last_collector", merchLastCollector}, {"skill_check", merchSkillState},
        {"context_depth", merchCollisionSwaps.size()}};
}
#endif

void CoronetCollisionPlayerBefore(std::tuple<CInstance*, CInstance*, CCode*, int, RValue*>& Args)
{
	if (hasConnected)
	{
		if (isHost)
		{
			CInstance* Other = std::get<1>(Args);
			uint32_t otherPlayerID = getPlayerID(getInstanceVariable(Other, GML_id).ToInstance());
			if (lobbyPlayerDataMap[otherPlayerID].charName.compare("korone") != 0)
			{
				callbackManagerInterfacePtr->CancelOriginalFunction();
			}
		}
	}
}

bool isInPlayerManagerOther23 = false;
void PlayerManagerOther23Before(std::tuple<CInstance*, CInstance*, CCode*, int, RValue*>& Args)
{
	if (hasConnected)
	{
		isInPlayerManagerOther23 = true;
	}
}

void PlayerManagerOther23After(std::tuple<CInstance*, CInstance*, CCode*, int, RValue*>& Args)
{
	if (hasConnected)
	{
		isInPlayerManagerOther23 = false;
	}
}

void StickerAlarm1After(std::tuple<CInstance*, CInstance*, CCode*, int, RValue*>& Args)
{
    if (hasConnected && isHost) {
        CInstance* self=std::get<0>(Args);
        if (!getInstanceVariable(self,GML_destroyIfNoneLeft).ToBoolean()) registerSticker(self,true);
    }
}

void CocoWeaponStepBefore(std::tuple<CInstance*, CInstance*, CCode*, int, RValue*>& Args)
{
	if (hasConnected)
	{
		if (!isHost)
		{
			callbackManagerInterfacePtr->CancelOriginalFunction();
		}
	}
}

void CocoWeaponStepAfter(std::tuple<CInstance*, CInstance*, CCode*, int, RValue*>& Args)
{
	if (hasConnected)
	{
		if (isHost)
		{
			CInstance* Self = std::get<0>(Args);
			instanceSendMessage(Self);
		}
	}
}

void CocoWeaponCollisionPlayerBefore(std::tuple<CInstance*, CInstance*, CCode*, int, RValue*>& Args)
{
	if (hasConnected)
	{
		if (isHost)
		{
			CInstance* Other = std::get<1>(Args);
			uint32_t otherPlayerID = getPlayerID(getInstanceVariable(Other, GML_id).ToInstance());
			if (lobbyPlayerDataMap[otherPlayerID].charName.compare("coco") != 0)
			{
				callbackManagerInterfacePtr->CancelOriginalFunction();
			}
		}
		else
		{
			callbackManagerInterfacePtr->CancelOriginalFunction();
		}
	}
}
