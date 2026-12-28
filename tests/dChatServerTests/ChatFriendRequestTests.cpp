#include <gtest/gtest.h>

#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "BitStream.h"
#include "BitStreamUtils.h"
#include "ChatPacketHandler.h"
#include "Database.h"
#include "Game.h"
#include "GameDatabase/TestSQL/TestSQLDatabase.h"
#include "Logger.h"
#include "MessageType/Chat.h"
#include "MessageType/Client.h"
#include "PlayerContainer.h"
#include "ServiceType.h"
#include "dConfig.h"
#include "dServer.h"
#include "eAddFriendResponseCode.h"
#include "eAddFriendResponseType.h"
#include "eGameMasterLevel.h"

namespace Game {
	Logger* logger = nullptr;
	dServer* server = nullptr;
	dConfig* config = nullptr;
	dChatFilter* chatFilter = nullptr;
	AssetManager* assetManager = nullptr;
	Game::signal_t lastSignal = 0;
	std::mt19937 randomEngine;
	PlayerContainer playerContainer;
}

namespace {

struct SentPacket {
	SystemAddress sysAddr{};
	std::unique_ptr<RakNet::BitStream> stream;
};

struct DecodedFriendResponse {
	LWOOBJID routedTargetID{ LWOOBJID_EMPTY };
	eAddFriendResponseType responseType{};
	uint8_t flag{};
	std::string otherPlayerName;
};

class RecordingServer final : public dServer {
public:
	void Send(RakNet::BitStream& bitStream, const SystemAddress& sysAddr, bool broadcast) override {
		auto copy = std::make_unique<RakNet::BitStream>(bitStream.GetData(), bitStream.GetNumberOfBytesUsed(), true);
		copy->SetWriteOffset(bitStream.GetNumberOfBitsUsed());
		m_SentPackets.push_back(SentPacket{ sysAddr, std::move(copy) });
	}

	void Clear() {
		m_SentPackets.clear();
	}

	[[nodiscard]] const std::vector<SentPacket>& GetSentPackets() const {
		return m_SentPackets;
	}

	[[nodiscard]] std::vector<DecodedFriendResponse> GetFriendResponses() const {
		std::vector<DecodedFriendResponse> responses;
		for (const auto& sent : m_SentPackets) {
			RakNet::BitStream reader(sent.stream->GetData(), sent.stream->GetNumberOfBytesUsed(), false);
			MessageID msgId{};
			ServiceType outerService{};
			uint32_t outerType{};
			uint8_t outerPad{};
			LWOOBJID routedTargetID{ LWOOBJID_EMPTY };
			MessageID innerMsgId{};
			ServiceType innerService{};
			uint32_t innerType{};
			uint8_t innerPad{};

			if (!reader.Read(msgId) || !reader.Read(outerService) || !reader.Read(outerType) || !reader.Read(outerPad)) {
				continue;
			}
			if (outerService != ServiceType::CHAT || outerType != static_cast<uint32_t>(MessageType::Chat::WORLD_ROUTE_PACKET)) {
				continue;
			}
			if (!reader.Read(routedTargetID)) {
				continue;
			}
			if (!reader.Read(innerMsgId) || !reader.Read(innerService) || !reader.Read(innerType) || !reader.Read(innerPad)) {
				continue;
			}
			if (innerService != ServiceType::CLIENT || innerType != static_cast<uint32_t>(MessageType::Client::ADD_FRIEND_RESPONSE)) {
				continue;
			}

			DecodedFriendResponse decoded{};
			decoded.routedTargetID = routedTargetID;
			LUWString otherName{};
			if (!reader.Read(decoded.responseType) || !reader.Read(decoded.flag) || !reader.Read(otherName)) {
				continue;
			}
			decoded.otherPlayerName = otherName.GetAsString();
			responses.push_back(std::move(decoded));
		}
		return responses;
	}

private:
	std::vector<SentPacket> m_SentPackets;
};

class RecordingDatabase final : public TestSQLDatabase {
public:
	void AddFriend(const LWOOBJID playerAccountId, const LWOOBJID friendAccountId) override {
		m_AddedFriends.emplace_back(playerAccountId, friendAccountId);
	}

	[[nodiscard]] const std::vector<std::pair<LWOOBJID, LWOOBJID>>& GetAddedFriends() const {
		return m_AddedFriends;
	}

	void ClearAddedFriends() {
		m_AddedFriends.clear();
	}

private:
	std::vector<std::pair<LWOOBJID, LWOOBJID>> m_AddedFriends;
};

Packet MakePacket(RakNet::BitStream& bitStream, const SystemAddress& sysAddr = SystemAddress(0x7F000001, 2001)) {
	Packet packet{};
	packet.systemAddress = sysAddr;
	packet.data = bitStream.GetData();
	packet.length = bitStream.GetNumberOfBytesUsed();
	packet.bitSize = bitStream.GetNumberOfBitsUsed();
	return packet;
}

void BuildInsertPlayerStream(
	RakNet::BitStream& stream,
	const LWOOBJID playerID,
	const std::string& playerName,
	const eGameMasterLevel gmLevel = eGameMasterLevel::CIVILIAN,
	const LWOZONEID zoneID = LWOZONEID(1100, 0, 0)) {
	BitStreamUtils::WriteHeader(stream, ServiceType::CHAT, MessageType::Chat::LOGIN_SESSION_NOTIFY);
	stream.Write(playerID);
	stream.Write<uint32_t>(static_cast<uint32_t>(playerName.size()));
	stream.WriteAlignedBytes(reinterpret_cast<const unsigned char*>(playerName.data()), static_cast<unsigned int>(playerName.size()));
	stream.Write(zoneID);
	stream.Write<time_t>(0);
	stream.Write(gmLevel);
}

void BuildScheduleRemovePlayerStream(RakNet::BitStream& stream, const LWOOBJID playerID) {
	BitStreamUtils::WriteHeader(stream, ServiceType::CHAT, MessageType::Chat::UNEXPECTED_DISCONNECT);
	stream.Write(playerID);
}

void BuildFriendRequestStream(RakNet::BitStream& stream, const LWOOBJID requestorID, const std::string& targetName, const char isBestFriend = 0) {
	BitStreamUtils::WriteHeader(stream, ServiceType::CHAT, MessageType::Chat::ADD_FRIEND_REQUEST);
	stream.Write(requestorID);
	stream.Write<uint32_t>(0);
	stream.Write(LUWString(targetName));
	stream.Write(isBestFriend);
}

void BuildFriendResponseStream(RakNet::BitStream& stream, const LWOOBJID responderID, const eAddFriendResponseCode responseCode, const std::string& originalSenderName) {
	BitStreamUtils::WriteHeader(stream, ServiceType::CHAT, MessageType::Chat::ADD_FRIEND_RESPONSE);
	stream.Write(responderID);
	stream.Write<uint32_t>(0);
	stream.Write(responseCode);
	stream.Write(LUWString(originalSenderName));
}

class ChatFriendRequestTest : public ::testing::Test {
protected:
	static constexpr LWOOBJID kAliceID = 1001;
	static constexpr LWOOBJID kBobID = 1002;
	static constexpr LWOOBJID kCharlieID = 1003;

	void SetUp() override {
		Game::logger = new Logger("./chat_testing.log", true, true);
		m_Server = new RecordingServer();
		Game::server = m_Server;
		Game::config = new dConfig("chatconfig.ini");
		m_Database = new RecordingDatabase();
		Database::_setDatabase(m_Database);
		Game::playerContainer.Initialize();
	}

	void TearDown() override {
		Game::playerContainer.Shutdown();
		delete Game::server;
		Game::server = nullptr;
		m_Server = nullptr;
		if (Game::logger) {
			Game::logger->Flush();
			delete Game::logger;
			Game::logger = nullptr;
		}
		delete Game::config;
		Game::config = nullptr;
		m_Database = nullptr;
	}

	void InsertPlayer(const LWOOBJID playerID, const std::string& name, const eGameMasterLevel gmLevel = eGameMasterLevel::CIVILIAN) {
		RakNet::BitStream stream;
		BuildInsertPlayerStream(stream, playerID, name, gmLevel);
		Packet packet = MakePacket(stream);
		Game::playerContainer.InsertPlayer(&packet);
	}

	void SendFriendRequest(const LWOOBJID requestorID, const std::string& targetName) {
		RakNet::BitStream stream;
		BuildFriendRequestStream(stream, requestorID, targetName);
		Packet packet = MakePacket(stream);
		ChatPacketHandler::HandleFriendRequest(&packet);
	}

	void SendFriendResponse(const LWOOBJID responderID, const eAddFriendResponseCode code, const std::string& originalSenderName) {
		RakNet::BitStream stream;
		BuildFriendResponseStream(stream, responderID, code, originalSenderName);
		Packet packet = MakePacket(stream);
		ChatPacketHandler::HandleFriendResponse(&packet);
	}

	RecordingServer* m_Server = nullptr;
	RecordingDatabase* m_Database = nullptr;
};

TEST_F(ChatFriendRequestTest, NormalRequestThenAcceptCreatesFriendship) {
	InsertPlayer(kAliceID, "Alice");
	InsertPlayer(kBobID, "Bob");
	m_Server->Clear();

	SendFriendRequest(kAliceID, "Bob");
	EXPECT_TRUE(Game::playerContainer.HasPendingFriendRequest(kAliceID, kBobID));
	EXPECT_EQ(m_Server->GetSentPackets().size(), 1U);

	m_Server->Clear();
	SendFriendResponse(kBobID, eAddFriendResponseCode::ACCEPTED, "Alice");

	EXPECT_FALSE(Game::playerContainer.HasPendingFriendRequest(kAliceID, kBobID));
	EXPECT_EQ(Game::playerContainer.GetPlayerData(kAliceID).friends.size(), 1U);
	EXPECT_EQ(Game::playerContainer.GetPlayerData(kBobID).friends.size(), 1U);
	ASSERT_EQ(m_Database->GetAddedFriends().size(), 1U);
	EXPECT_EQ(m_Database->GetAddedFriends()[0], std::make_pair(kBobID, kAliceID));

	const auto responses = m_Server->GetFriendResponses();
	ASSERT_EQ(responses.size(), 2U);
	EXPECT_EQ(responses[0].routedTargetID, kBobID);
	EXPECT_EQ(responses[0].responseType, eAddFriendResponseType::ACCEPTED);
	EXPECT_EQ(responses[1].routedTargetID, kAliceID);
	EXPECT_EQ(responses[1].responseType, eAddFriendResponseType::ACCEPTED);
}

TEST_F(ChatFriendRequestTest, RequestThenDeclineConsumesRequestWithoutPersisting) {
	InsertPlayer(kAliceID, "Alice");
	InsertPlayer(kBobID, "Bob");

	SendFriendRequest(kAliceID, "Bob");
	ASSERT_TRUE(Game::playerContainer.HasPendingFriendRequest(kAliceID, kBobID));
	m_Server->Clear();

	SendFriendResponse(kBobID, eAddFriendResponseCode::REJECTED, "Alice");

	EXPECT_FALSE(Game::playerContainer.HasPendingFriendRequest(kAliceID, kBobID));
	EXPECT_TRUE(Game::playerContainer.GetPlayerData(kAliceID).friends.empty());
	EXPECT_TRUE(Game::playerContainer.GetPlayerData(kBobID).friends.empty());
	EXPECT_TRUE(m_Database->GetAddedFriends().empty());

	const auto responses = m_Server->GetFriendResponses();
	ASSERT_EQ(responses.size(), 1U);
	EXPECT_EQ(responses[0].routedTargetID, kAliceID);
	EXPECT_EQ(responses[0].responseType, eAddFriendResponseType::DECLINED);
}

TEST_F(ChatFriendRequestTest, RequestThenBusyOrCancelledConsumesRequest) {
	InsertPlayer(kAliceID, "Alice");
	InsertPlayer(kBobID, "Bob");

	SendFriendRequest(kAliceID, "Bob");
	ASSERT_TRUE(Game::playerContainer.HasPendingFriendRequest(kAliceID, kBobID));
	m_Server->Clear();

	SendFriendResponse(kBobID, eAddFriendResponseCode::BUSY, "Alice");
	EXPECT_FALSE(Game::playerContainer.HasPendingFriendRequest(kAliceID, kBobID));
	EXPECT_TRUE(m_Database->GetAddedFriends().empty());
	auto responses = m_Server->GetFriendResponses();
	ASSERT_EQ(responses.size(), 2U);
	EXPECT_EQ(responses[0].responseType, eAddFriendResponseType::BUSY);
	EXPECT_EQ(responses[1].responseType, eAddFriendResponseType::BUSY);

	SendFriendRequest(kAliceID, "Bob");
	ASSERT_TRUE(Game::playerContainer.HasPendingFriendRequest(kAliceID, kBobID));
	m_Server->Clear();

	SendFriendResponse(kBobID, eAddFriendResponseCode::CANCELLED, "Alice");
	EXPECT_FALSE(Game::playerContainer.HasPendingFriendRequest(kAliceID, kBobID));
	EXPECT_TRUE(m_Database->GetAddedFriends().empty());
	responses = m_Server->GetFriendResponses();
	ASSERT_EQ(responses.size(), 2U);
	EXPECT_EQ(responses[0].responseType, eAddFriendResponseType::CANCELLED);
	EXPECT_EQ(responses[1].responseType, eAddFriendResponseType::CANCELLED);
}

TEST_F(ChatFriendRequestTest, UnsolicitedFriendResponseIsRejected) {
	InsertPlayer(kAliceID, "Alice");
	InsertPlayer(kBobID, "Bob");
	m_Server->Clear();

	SendFriendResponse(kBobID, eAddFriendResponseCode::ACCEPTED, "Alice");

	EXPECT_TRUE(Game::playerContainer.GetPlayerData(kAliceID).friends.empty());
	EXPECT_TRUE(Game::playerContainer.GetPlayerData(kBobID).friends.empty());
	EXPECT_TRUE(m_Database->GetAddedFriends().empty());
	EXPECT_TRUE(m_Server->GetSentPackets().empty());
}

TEST_F(ChatFriendRequestTest, ReplayOfConsumedRequestIsRejected) {
	InsertPlayer(kAliceID, "Alice");
	InsertPlayer(kBobID, "Bob");

	SendFriendRequest(kAliceID, "Bob");
	SendFriendResponse(kBobID, eAddFriendResponseCode::REJECTED, "Alice");
	ASSERT_FALSE(Game::playerContainer.HasPendingFriendRequest(kAliceID, kBobID));

	m_Server->Clear();
	m_Database->ClearAddedFriends();

	SendFriendResponse(kBobID, eAddFriendResponseCode::ACCEPTED, "Alice");

	EXPECT_TRUE(Game::playerContainer.GetPlayerData(kAliceID).friends.empty());
	EXPECT_TRUE(Game::playerContainer.GetPlayerData(kBobID).friends.empty());
	EXPECT_TRUE(m_Database->GetAddedFriends().empty());
	EXPECT_TRUE(m_Server->GetSentPackets().empty());
}

TEST_F(ChatFriendRequestTest, MutualRequestsConsumedWhenEitherIsAccepted) {
	InsertPlayer(kAliceID, "Alice");
	InsertPlayer(kBobID, "Bob");

	SendFriendRequest(kAliceID, "Bob");
	SendFriendRequest(kBobID, "Alice");
	ASSERT_TRUE(Game::playerContainer.HasPendingFriendRequest(kAliceID, kBobID));
	ASSERT_TRUE(Game::playerContainer.HasPendingFriendRequest(kBobID, kAliceID));

	SendFriendResponse(kBobID, eAddFriendResponseCode::ACCEPTED, "Alice");

	EXPECT_FALSE(Game::playerContainer.HasPendingFriendRequest(kAliceID, kBobID));
	EXPECT_FALSE(Game::playerContainer.HasPendingFriendRequest(kBobID, kAliceID));
	EXPECT_EQ(m_Database->GetAddedFriends().size(), 1U);
}

TEST_F(ChatFriendRequestTest, AlreadyFriendsRequestDoesNotRecordPendingEntry) {
	InsertPlayer(kAliceID, "Alice");
	InsertPlayer(kBobID, "Bob");

	SendFriendRequest(kAliceID, "Bob");
	SendFriendResponse(kBobID, eAddFriendResponseCode::ACCEPTED, "Alice");
	m_Server->Clear();

	SendFriendRequest(kAliceID, "Bob");

	EXPECT_FALSE(Game::playerContainer.HasPendingFriendRequest(kAliceID, kBobID));
	const auto responses = m_Server->GetFriendResponses();
	ASSERT_EQ(responses.size(), 1U);
	EXPECT_EQ(responses[0].routedTargetID, kAliceID);
	EXPECT_EQ(responses[0].responseType, eAddFriendResponseType::ALREADYFRIEND);
}

TEST_F(ChatFriendRequestTest, PendingRequestExpiresAfterTTL) {
	InsertPlayer(kAliceID, "Alice");
	InsertPlayer(kBobID, "Bob");

	SendFriendRequest(kAliceID, "Bob");
	ASSERT_TRUE(Game::playerContainer.HasPendingFriendRequest(kAliceID, kBobID));

	Game::playerContainer.Update(PlayerContainer::PendingFriendRequestTTL - 1.0f);
	EXPECT_TRUE(Game::playerContainer.HasPendingFriendRequest(kAliceID, kBobID));

	// Duplicate request refreshes TTL rather than expiring immediately.
	SendFriendRequest(kAliceID, "Bob");
	Game::playerContainer.Update(10.0f);
	EXPECT_TRUE(Game::playerContainer.HasPendingFriendRequest(kAliceID, kBobID));

	Game::playerContainer.Update(PlayerContainer::PendingFriendRequestTTL);
	EXPECT_FALSE(Game::playerContainer.HasPendingFriendRequest(kAliceID, kBobID));

	m_Server->Clear();
	SendFriendResponse(kBobID, eAddFriendResponseCode::ACCEPTED, "Alice");
	EXPECT_TRUE(m_Database->GetAddedFriends().empty());
	EXPECT_TRUE(m_Server->GetSentPackets().empty());
}

TEST_F(ChatFriendRequestTest, PendingRequestSurvivesZoneTransferAndClearsOnRemovePlayer) {
	InsertPlayer(kAliceID, "Alice");
	InsertPlayer(kBobID, "Bob");
	InsertPlayer(kCharlieID, "Charlie");

	SendFriendRequest(kAliceID, "Bob");
	SendFriendRequest(kCharlieID, "Alice");

	// ScheduleRemovePlayer simulates a zone transfer start (120s grace period).
	RakNet::BitStream scheduleStream;
	BuildScheduleRemovePlayerStream(scheduleStream, kAliceID);
	Packet schedulePacket = MakePacket(scheduleStream);
	Game::playerContainer.ScheduleRemovePlayer(&schedulePacket);
	Game::playerContainer.Update(5.0f);

	EXPECT_TRUE(Game::playerContainer.HasPendingFriendRequest(kAliceID, kBobID));
	EXPECT_TRUE(Game::playerContainer.HasPendingFriendRequest(kCharlieID, kAliceID));

	// Player arrives in the new zone before timeout.
	InsertPlayer(kAliceID, "Alice");
	EXPECT_TRUE(Game::playerContainer.HasPendingFriendRequest(kAliceID, kBobID));
	EXPECT_TRUE(Game::playerContainer.HasPendingFriendRequest(kCharlieID, kAliceID));

	// Actual logout clears all pending requests involving Alice.
	Game::playerContainer.RemovePlayer(kAliceID);
	EXPECT_FALSE(Game::playerContainer.HasPendingFriendRequest(kAliceID, kBobID));
	EXPECT_FALSE(Game::playerContainer.HasPendingFriendRequest(kCharlieID, kAliceID));
}

TEST_F(ChatFriendRequestTest, InvalidClientResponseCodeIsRejectedWithoutConsumingRequest) {
	InsertPlayer(kAliceID, "Alice");
	InsertPlayer(kBobID, "Bob");

	SendFriendRequest(kAliceID, "Bob");
	ASSERT_TRUE(Game::playerContainer.HasPendingFriendRequest(kAliceID, kBobID));
	m_Server->Clear();

	SendFriendResponse(kBobID, static_cast<eAddFriendResponseCode>(99), "Alice");

	EXPECT_TRUE(Game::playerContainer.HasPendingFriendRequest(kAliceID, kBobID));
	EXPECT_TRUE(Game::playerContainer.GetPlayerData(kAliceID).friends.empty());
	EXPECT_TRUE(Game::playerContainer.GetPlayerData(kBobID).friends.empty());
	EXPECT_TRUE(m_Database->GetAddedFriends().empty());
	EXPECT_TRUE(m_Server->GetSentPackets().empty());
}

TEST_F(ChatFriendRequestTest, SelfFriendResponseIsRejected) {
	InsertPlayer(kAliceID, "Alice");
	Game::playerContainer.AddPendingFriendRequest(kAliceID, kAliceID);
	EXPECT_FALSE(Game::playerContainer.HasPendingFriendRequest(kAliceID, kAliceID));

	m_Server->Clear();
	SendFriendResponse(kAliceID, eAddFriendResponseCode::ACCEPTED, "Alice");

	EXPECT_TRUE(Game::playerContainer.GetPlayerData(kAliceID).friends.empty());
	EXPECT_TRUE(m_Database->GetAddedFriends().empty());
	EXPECT_TRUE(m_Server->GetSentPackets().empty());
}

TEST_F(ChatFriendRequestTest, CivilianCannotBypassGMRestrictionOnAcceptance) {
	InsertPlayer(kAliceID, "Alice", eGameMasterLevel::CIVILIAN);
	InsertPlayer(kBobID, "Bob", eGameMasterLevel::CIVILIAN);

	SendFriendRequest(kAliceID, "Bob");
	ASSERT_TRUE(Game::playerContainer.HasPendingFriendRequest(kAliceID, kBobID));

	// Bob becomes a GM before accepting Alice's request.
	Game::playerContainer.GetPlayerDataMutable(kBobID).gmLevel = eGameMasterLevel::MODERATOR;
	m_Server->Clear();

	SendFriendResponse(kBobID, eAddFriendResponseCode::ACCEPTED, "Alice");

	EXPECT_FALSE(Game::playerContainer.HasPendingFriendRequest(kAliceID, kBobID));
	EXPECT_TRUE(Game::playerContainer.GetPlayerData(kAliceID).friends.empty());
	EXPECT_TRUE(Game::playerContainer.GetPlayerData(kBobID).friends.empty());
	EXPECT_TRUE(m_Database->GetAddedFriends().empty());

	const auto responses = m_Server->GetFriendResponses();
	ASSERT_EQ(responses.size(), 1U);
	EXPECT_EQ(responses[0].routedTargetID, kAliceID);
	EXPECT_EQ(responses[0].responseType, eAddFriendResponseType::MYTHRAN);
}

TEST_F(ChatFriendRequestTest, GMInitiatedRequestToCivilianCanBeAccepted) {
	InsertPlayer(kAliceID, "Alice", eGameMasterLevel::MODERATOR);
	InsertPlayer(kBobID, "Bob", eGameMasterLevel::CIVILIAN);

	SendFriendRequest(kAliceID, "Bob");
	ASSERT_TRUE(Game::playerContainer.HasPendingFriendRequest(kAliceID, kBobID));
	m_Server->Clear();

	SendFriendResponse(kBobID, eAddFriendResponseCode::ACCEPTED, "Alice");

	EXPECT_EQ(Game::playerContainer.GetPlayerData(kAliceID).friends.size(), 1U);
	EXPECT_EQ(Game::playerContainer.GetPlayerData(kBobID).friends.size(), 1U);
	EXPECT_EQ(m_Database->GetAddedFriends().size(), 1U);
}

TEST_F(ChatFriendRequestTest, FriendListCapacityIsEnforcedOnAcceptance) {
	InsertPlayer(kAliceID, "Alice");
	InsertPlayer(kBobID, "Bob");

	SendFriendRequest(kAliceID, "Bob");
	ASSERT_TRUE(Game::playerContainer.HasPendingFriendRequest(kAliceID, kBobID));

	// Fill Bob's friend list to capacity before he accepts.
	auto& bob = Game::playerContainer.GetPlayerDataMutable(kBobID);
	const uint32_t maxFriends = Game::playerContainer.GetMaxNumberOfFriends();
	bob.friends.resize(maxFriends);
	for (uint32_t i = 0; i < maxFriends; ++i) {
		bob.friends[i].friendID = 5000 + i;
	}
	m_Server->Clear();

	SendFriendResponse(kBobID, eAddFriendResponseCode::ACCEPTED, "Alice");

	EXPECT_EQ(Game::playerContainer.GetPlayerData(kBobID).friends.size(), maxFriends);
	EXPECT_TRUE(Game::playerContainer.GetPlayerData(kAliceID).friends.empty());
	EXPECT_TRUE(m_Database->GetAddedFriends().empty());

	const auto responses = m_Server->GetFriendResponses();
	ASSERT_EQ(responses.size(), 2U);
	EXPECT_EQ(responses[0].routedTargetID, kBobID);
	EXPECT_EQ(responses[0].responseType, eAddFriendResponseType::YOURFRIENDSLISTFULL);
	EXPECT_EQ(responses[1].routedTargetID, kAliceID);
	EXPECT_EQ(responses[1].responseType, eAddFriendResponseType::THEIRFRIENDLISTFULL);
}

TEST_F(ChatFriendRequestTest, RequesteeFriendListCapacityIsEnforcedOnAcceptance) {
	InsertPlayer(kAliceID, "Alice");
	InsertPlayer(kBobID, "Bob");

	SendFriendRequest(kAliceID, "Bob");
	ASSERT_TRUE(Game::playerContainer.HasPendingFriendRequest(kAliceID, kBobID));

	// Fill Alice's (original sender's) friend list to capacity before Bob accepts.
	auto& alice = Game::playerContainer.GetPlayerDataMutable(kAliceID);
	const uint32_t maxFriends = Game::playerContainer.GetMaxNumberOfFriends();
	alice.friends.resize(maxFriends);
	for (uint32_t i = 0; i < maxFriends; ++i) {
		alice.friends[i].friendID = 6000 + i;
	}
	m_Server->Clear();

	SendFriendResponse(kBobID, eAddFriendResponseCode::ACCEPTED, "Alice");

	EXPECT_EQ(Game::playerContainer.GetPlayerData(kAliceID).friends.size(), maxFriends);
	EXPECT_TRUE(Game::playerContainer.GetPlayerData(kBobID).friends.empty());
	EXPECT_TRUE(m_Database->GetAddedFriends().empty());

	const auto responses = m_Server->GetFriendResponses();
	ASSERT_EQ(responses.size(), 2U);
	EXPECT_EQ(responses[0].routedTargetID, kBobID);
	EXPECT_EQ(responses[0].responseType, eAddFriendResponseType::THEIRFRIENDLISTFULL);
	EXPECT_EQ(responses[1].routedTargetID, kAliceID);
	EXPECT_EQ(responses[1].responseType, eAddFriendResponseType::YOURFRIENDSLISTFULL);
}

} // namespace
