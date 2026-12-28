#include <algorithm>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "BitStream.h"
#include "RakNetTypes.h"

#include "BitStreamUtils.h"
#include "Database.h"
#include "Game.h"
#include "GameDatabase/TestSQL/TestSQLDatabase.h"
#include "Logger.h"
#include "MessageType/Chat.h"
#include "MessageType/Client.h"
#include "MessageType/Game.h"
#include "PlayerContainer.h"
#include "ServiceType.h"
#include "TeamContainer.h"
#include "dConfig.h"
#include "dEnums/eGameMasterLevel.h"
#include "dServer.h"

namespace {
	struct CapturedPacket {
		std::vector<uint8_t> data;
		SystemAddress sysAddr{};
		bool broadcast = false;
	};

	class MockChatServer final : public dServer {
	public:
		MockChatServer() = default;
		~MockChatServer() = default;

		void Send(RakNet::BitStream& bitStream, const SystemAddress& sysAddr, bool broadcast) override {
			CapturedPacket captured{};
			const auto byteCount = bitStream.GetNumberOfBytesUsed();
			captured.data.assign(bitStream.GetData(), bitStream.GetData() + byteCount);
			captured.sysAddr = sysAddr;
			captured.broadcast = broadcast;
			m_SentPackets.push_back(std::move(captured));
		}

		void Clear() {
			m_SentPackets.clear();
		}

		const std::vector<CapturedPacket>& GetSentPackets() const {
			return m_SentPackets;
		}

	private:
		std::vector<CapturedPacket> m_SentPackets;
	};

	Packet MakePacket(RakNet::BitStream& bitStream) {
		Packet packet{};
		packet.data = bitStream.GetData();
		packet.length = bitStream.GetNumberOfBytesUsed();
		packet.bitSize = bitStream.GetNumberOfBitsUsed();
		packet.systemAddress = UNASSIGNED_SYSTEM_ADDRESS;
		return packet;
	}

	void InsertTestPlayer(LWOOBJID playerID, const std::string& name) {
		RakNet::BitStream bs;
		BitStreamUtils::WriteHeader(bs, ServiceType::CHAT, MessageType::Chat::LOGIN_SESSION_NOTIFY);
		bs.Write(playerID);
		bs.Write(static_cast<uint32_t>(name.size()));
		bs.WriteAlignedBytes(reinterpret_cast<const unsigned char*>(name.data()), name.size());
		bs.Write(LWOZONEID(1100, 0, 0));
		bs.Write(static_cast<time_t>(0));
		bs.Write(eGameMasterLevel::CIVILIAN);

		Packet packet = MakePacket(bs);
		Game::playerContainer.InsertPlayer(&packet);
	}

	void SendInvitePacket(LWOOBJID inviterID, const std::string& targetName) {
		RakNet::BitStream bs;
		BitStreamUtils::WriteHeader(bs, ServiceType::CHAT, MessageType::Chat::TEAM_INVITE);
		bs.Write(inviterID);
		bs.Write(static_cast<uint32_t>(0));
		bs.Write(LUWString(targetName.c_str()));

		Packet packet = MakePacket(bs);
		TeamContainer::HandleTeamInvite(&packet);
	}

	void SendInviteResponsePacket(LWOOBJID responderID, LWOOBJID leaderID, bool declined) {
		RakNet::BitStream bs;
		BitStreamUtils::WriteHeader(bs, ServiceType::CHAT, MessageType::Chat::TEAM_INVITE_RESPONSE);
		bs.Write(responderID);
		bs.Write(static_cast<uint32_t>(0));
		bs.Write(static_cast<char>(declined ? 1 : 0));
		bs.Write(leaderID);

		Packet packet = MakePacket(bs);
		TeamContainer::HandleTeamInviteResponse(&packet);
	}

	void SendPromotePacket(LWOOBJID promoterID, const std::string& targetName) {
		RakNet::BitStream bs;
		BitStreamUtils::WriteHeader(bs, ServiceType::CHAT, MessageType::Chat::TEAM_SET_LEADER);
		bs.Write(promoterID);
		bs.Write(static_cast<uint32_t>(0));
		bs.Write(LUWString(targetName.c_str()));

		Packet packet = MakePacket(bs);
		TeamContainer::HandleTeamPromote(&packet);
	}

	void SendLeavePacket(LWOOBJID playerID) {
		RakNet::BitStream bs;
		BitStreamUtils::WriteHeader(bs, ServiceType::CHAT, MessageType::Chat::TEAM_LEAVE);
		bs.Write(playerID);
		bs.Write(static_cast<uint32_t>(0));

		Packet packet = MakePacket(bs);
		TeamContainer::HandleTeamLeave(&packet);
	}

	bool HasRoutedClientMessage(const std::vector<CapturedPacket>& packets, LWOOBJID expectedTarget, MessageType::Client expectedMsg, bool* outInitialResponseFailed = nullptr) {
		for (const auto& captured : packets) {
			RakNet::BitStream inStream(const_cast<unsigned char*>(captured.data.data()), static_cast<unsigned int>(captured.data.size()), false);
			if (inStream.GetNumberOfUnreadBits() < BYTES_TO_BITS(HEADER_SIZE)) continue;
			inStream.IgnoreBytes(1);
			ServiceType outerService{};
			MessageType::Chat outerMsg{};
			inStream.Read(outerService);
			inStream.Read(outerMsg);
			inStream.IgnoreBytes(1);

			if (outerService != ServiceType::CHAT || outerMsg != MessageType::Chat::WORLD_ROUTE_PACKET) continue;

			LWOOBJID targetID = LWOOBJID_EMPTY;
			if (!inStream.Read(targetID) || targetID != expectedTarget) continue;

			if (inStream.GetNumberOfUnreadBits() < BYTES_TO_BITS(HEADER_SIZE)) continue;
			inStream.IgnoreBytes(1);
			ServiceType innerService{};
			MessageType::Client innerMsg{};
			inStream.Read(innerService);
			inStream.Read(innerMsg);
			inStream.IgnoreBytes(1);

			if (innerService == ServiceType::CLIENT && innerMsg == expectedMsg) {
				if (outInitialResponseFailed != nullptr && expectedMsg == MessageType::Client::TEAM_INVITE_INITIAL_RESPONSE) {
					uint8_t failed = 0;
					inStream.Read(failed);
					*outInitialResponseFailed = (failed != 0);
				}
				return true;
			}
		}
		return false;
	}

	bool HasRoutedGameMessage(const std::vector<CapturedPacket>& packets, MessageType::Game expectedGameMsg) {
		for (const auto& captured : packets) {
			RakNet::BitStream inStream(const_cast<unsigned char*>(captured.data.data()), static_cast<unsigned int>(captured.data.size()), false);
			if (inStream.GetNumberOfUnreadBits() < BYTES_TO_BITS(HEADER_SIZE)) continue;
			inStream.IgnoreBytes(1);
			ServiceType outerService{};
			MessageType::Chat outerMsg{};
			inStream.Read(outerService);
			inStream.Read(outerMsg);
			inStream.IgnoreBytes(1);

			if (outerService != ServiceType::CHAT || outerMsg != MessageType::Chat::WORLD_ROUTE_PACKET) continue;

			LWOOBJID targetID = LWOOBJID_EMPTY;
			if (!inStream.Read(targetID)) continue;

			if (inStream.GetNumberOfUnreadBits() < BYTES_TO_BITS(HEADER_SIZE)) continue;
			inStream.IgnoreBytes(1);
			ServiceType innerService{};
			MessageType::Client innerMsg{};
			inStream.Read(innerService);
			inStream.Read(innerMsg);
			inStream.IgnoreBytes(1);

			if (innerService != ServiceType::CLIENT || innerMsg != MessageType::Client::GAME_MSG) continue;

			LWOOBJID gameTarget = LWOOBJID_EMPTY;
			MessageType::Game gameMsg{};
			if (!inStream.Read(gameTarget) || !inStream.Read(gameMsg)) continue;

			if (gameMsg == expectedGameMsg) {
				return true;
			}
		}
		return false;
	}

	class TeamContainerTest : public ::testing::Test {
	protected:
		void SetUp() override {
			Game::logger = new Logger("./chat_testing.log", true, true);
			m_MockServer = new MockChatServer();
			Game::server = m_MockServer;
			Game::config = new dConfig("chatconfig.ini");
			Database::_setDatabase(new TestSQLDatabase());
		}

		void TearDown() override {
			TeamContainer::Shutdown();
			Game::playerContainer.Shutdown();
			delete Game::server;
			Game::server = nullptr;
			m_MockServer = nullptr;
			delete Game::config;
			Game::config = nullptr;
			if (Game::logger) {
				Game::logger->Flush();
				delete Game::logger;
				Game::logger = nullptr;
			}
		}

		MockChatServer* m_MockServer = nullptr;
	};
}

TEST_F(TeamContainerTest, RejectsUninvitedTeamInviteResponse) {
	constexpr LWOOBJID leaderID = 1001;
	constexpr LWOOBJID memberID = 1002;
	constexpr LWOOBJID intruderID = 1003;

	InsertTestPlayer(leaderID, "Leader");
	InsertTestPlayer(memberID, "Member");
	InsertTestPlayer(intruderID, "Intruder");

	auto* team = TeamContainer::CreateTeam(leaderID);
	TeamContainer::AddMember(team, memberID);
	m_MockServer->Clear();

	SendInviteResponsePacket(intruderID, leaderID, false);

	EXPECT_EQ(TeamContainer::GetTeam(intruderID), nullptr);
	EXPECT_EQ(team->memberIDs.size(), 2u);
	EXPECT_FALSE(HasRoutedGameMessage(m_MockServer->GetSentPackets(), MessageType::Game::TEAM_ADD_PLAYER));
}

TEST_F(TeamContainerTest, ValidInviteIsSingleUse) {
	constexpr LWOOBJID leaderID = 2001;
	constexpr LWOOBJID inviteeID = 2002;
	constexpr LWOOBJID thirdID = 2003;

	InsertTestPlayer(leaderID, "Leader");
	InsertTestPlayer(inviteeID, "Invitee");
	InsertTestPlayer(thirdID, "Third");

	auto* team = TeamContainer::CreateTeam(leaderID);
	TeamContainer::AddMember(team, thirdID);

	SendInvitePacket(leaderID, "Invitee");
	EXPECT_TRUE(team->pendingInvites.contains(inviteeID));

	SendInviteResponsePacket(inviteeID, leaderID, false);
	EXPECT_EQ(TeamContainer::GetTeam(inviteeID), team);
	EXPECT_FALSE(team->pendingInvites.contains(inviteeID));
	EXPECT_EQ(team->memberIDs.size(), 3u);

	SendLeavePacket(inviteeID);
	EXPECT_EQ(TeamContainer::GetTeam(inviteeID), nullptr);
	EXPECT_EQ(team->memberIDs.size(), 2u);

	// Replaying the previously accepted invite must be rejected
	SendInviteResponsePacket(inviteeID, leaderID, false);
	EXPECT_EQ(TeamContainer::GetTeam(inviteeID), nullptr);
	EXPECT_EQ(team->memberIDs.size(), 2u);
}

TEST_F(TeamContainerTest, DecliningInviteClearsPendingAndDisbandsSoloTeam) {
	constexpr LWOOBJID leaderID = 3001;
	constexpr LWOOBJID inviteeID = 3002;

	InsertTestPlayer(leaderID, "Leader");
	InsertTestPlayer(inviteeID, "Invitee");

	SendInvitePacket(leaderID, "Invitee");
	auto* team = TeamContainer::GetTeam(leaderID);
	ASSERT_NE(team, nullptr);
	EXPECT_TRUE(team->pendingInvites.contains(inviteeID));

	SendInviteResponsePacket(inviteeID, leaderID, true);

	EXPECT_EQ(TeamContainer::GetTeam(leaderID), nullptr);
	EXPECT_EQ(TeamContainer::GetTeam(inviteeID), nullptr);
	EXPECT_TRUE(TeamContainer::GetTeams().empty());

	// Attempting to accept after declining must not add the player
	SendInviteResponsePacket(inviteeID, leaderID, false);
	EXPECT_EQ(TeamContainer::GetTeam(inviteeID), nullptr);
}

TEST_F(TeamContainerTest, IgnoredTargetDoesNotReceiveInviteOrPendingEntry) {
	constexpr LWOOBJID inviterID = 4001;
	constexpr LWOOBJID targetID = 4002;

	InsertTestPlayer(inviterID, "Inviter");
	InsertTestPlayer(targetID, "Target");

	auto& targetData = Game::playerContainer.GetPlayerDataMutable(targetID);
	targetData.ignoredPlayers.emplace_back("Inviter", inviterID);
	m_MockServer->Clear();

	SendInvitePacket(inviterID, "Target");

	EXPECT_FALSE(HasRoutedClientMessage(m_MockServer->GetSentPackets(), targetID, MessageType::Client::TEAM_INVITE));

	bool inviteFailed = false;
	EXPECT_TRUE(HasRoutedClientMessage(m_MockServer->GetSentPackets(), inviterID, MessageType::Client::TEAM_INVITE_INITIAL_RESPONSE, &inviteFailed));
	EXPECT_TRUE(inviteFailed);
	EXPECT_EQ(TeamContainer::GetTeam(inviterID), nullptr);
}

TEST_F(TeamContainerTest, RejectsInviteResponseForLocalTeamAndAlreadyTeamedPlayer) {
	constexpr LWOOBJID localLeaderID = 5001;
	constexpr LWOOBJID localMemberID = 5002;
	constexpr LWOOBJID outsiderID = 5003;
	constexpr LWOOBJID otherLeaderID = 5004;
	constexpr LWOOBJID otherMemberID = 5005;

	InsertTestPlayer(localLeaderID, "LocalLeader");
	InsertTestPlayer(localMemberID, "LocalMember");
	InsertTestPlayer(outsiderID, "Outsider");
	InsertTestPlayer(otherLeaderID, "OtherLeader");
	InsertTestPlayer(otherMemberID, "OtherMember");

	auto* localTeam = TeamContainer::CreateLocalTeam({ localLeaderID, localMemberID });
	ASSERT_NE(localTeam, nullptr);
	localTeam->pendingInvites.insert(outsiderID);

	SendInviteResponsePacket(outsiderID, localLeaderID, false);
	EXPECT_EQ(TeamContainer::GetTeam(outsiderID), nullptr);
	EXPECT_EQ(localTeam->memberIDs.size(), 2u);

	auto* normalTeam = TeamContainer::CreateTeam(otherLeaderID);
	TeamContainer::AddMember(normalTeam, otherMemberID);
	SendInvitePacket(otherLeaderID, "Outsider");
	ASSERT_TRUE(normalTeam->pendingInvites.contains(outsiderID));

	// Outsider joins another team before accepting normalTeam's invite
	auto* outsiderTeam = TeamContainer::CreateTeam(outsiderID);
	ASSERT_NE(outsiderTeam, nullptr);

	SendInviteResponsePacket(outsiderID, otherLeaderID, false);
	EXPECT_EQ(TeamContainer::GetTeam(outsiderID), outsiderTeam);
	EXPECT_EQ(normalTeam->memberIDs.size(), 2u);
	EXPECT_FALSE(normalTeam->pendingInvites.contains(outsiderID));
}

TEST_F(TeamContainerTest, DisconnectClearsPendingInvitesAndDisbandsSoloTeam) {
	constexpr LWOOBJID inviterID = 6001;
	constexpr LWOOBJID inviteeID = 6002;

	InsertTestPlayer(inviterID, "Inviter");
	InsertTestPlayer(inviteeID, "Invitee");

	SendInvitePacket(inviterID, "Invitee");
	auto* team = TeamContainer::GetTeam(inviterID);
	ASSERT_NE(team, nullptr);
	EXPECT_TRUE(team->pendingInvites.contains(inviteeID));

	Game::playerContainer.RemovePlayer(inviteeID);

	EXPECT_EQ(TeamContainer::GetTeam(inviterID), nullptr);
	EXPECT_TRUE(TeamContainer::GetTeams().empty());
}

TEST_F(TeamContainerTest, RejectsPromotingNonMemberAndAllowsPromotingMember) {
	constexpr LWOOBJID leaderID = 7001;
	constexpr LWOOBJID memberID = 7002;
	constexpr LWOOBJID outsiderID = 7003;

	InsertTestPlayer(leaderID, "Leader");
	InsertTestPlayer(memberID, "Member");
	InsertTestPlayer(outsiderID, "Outsider");

	auto* team = TeamContainer::CreateTeam(leaderID);
	TeamContainer::AddMember(team, memberID);
	m_MockServer->Clear();

	SendPromotePacket(leaderID, "Outsider");
	EXPECT_EQ(team->leaderID, leaderID);
	EXPECT_FALSE(HasRoutedGameMessage(m_MockServer->GetSentPackets(), MessageType::Game::TEAM_SET_LEADER));

	SendPromotePacket(leaderID, "Member");
	EXPECT_EQ(team->leaderID, memberID);
	EXPECT_TRUE(HasRoutedGameMessage(m_MockServer->GetSentPackets(), MessageType::Game::TEAM_SET_LEADER));
}
