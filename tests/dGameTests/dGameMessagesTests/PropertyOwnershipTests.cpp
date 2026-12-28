#include "GameDependencies.h"

#include "BitStream.h"
#include "CDClientDatabase.h"
#include "CDClientManager.h"
#include "CDComponentsRegistryTable.h"
#include "CDItemComponentTable.h"
#include "Character.h"
#include "Entity.h"
#include "GameMessages.h"
#include "InventoryComponent.h"
#include "Item.h"
#include "PlayerManager.h"
#include "PropertyManagementComponent.h"
#include "User.h"
#include "UserManager.h"

#include <gtest/gtest.h>

namespace {
	class ConnectedServerMock final : public dServerMock {
	public:
		bool IsConnected(const SystemAddress& sysAddr) override {
			return true;
		}
	};

	class RecordingPropertyDatabase final : public TestSQLDatabase {
	public:
		int32_t moderationUpdates{};
		int32_t detailsUpdates{};
		int32_t lastSaveUpdates{};
		IProperty::Info lastModerationInfo{};
		IProperty::Info lastDetailsInfo{};
		std::optional<IProperty::Info> seededPropertyInfo{};

		std::optional<IProperty::Info> GetPropertyInfo(const LWOMAPID mapId, const LWOCLONEID cloneId) override {
			return seededPropertyInfo;
		}

		void UpdatePropertyModerationInfo(const IProperty::Info& info) override {
			moderationUpdates++;
			lastModerationInfo = info;
		}

		void UpdatePropertyDetails(const IProperty::Info& info) override {
			detailsUpdates++;
			lastDetailsInfo = info;
		}

		void UpdateLastSave(const IProperty::Info& info) override {
			lastSaveUpdates++;
		}

		void ResetCounts() {
			moderationUpdates = 0;
			detailsUpdates = 0;
			lastSaveUpdates = 0;
			lastModerationInfo = {};
			lastDetailsInfo = {};
		}
	};

	SystemAddress MakeAddress(const uint32_t ip, const uint16_t port) {
		SystemAddress addr{};
		addr.binaryAddress = ip;
		addr.port = port;
		return addr;
	}

	void WriteSetPropertyAccessStream(RakNet::BitStream& stream, const PropertyPrivacyOption option) {
		stream.Write(true);
		stream.Write(static_cast<uint8_t>(option));
		stream.Write(false);
	}

	void WriteUpdatePropertyDetailsStream(RakNet::BitStream& stream, const std::u16string& name, const std::u16string& description, const bool isProperty = true) {
		stream.Write(isProperty);
		stream.Write<LWOOBJID>(1001);
		stream.Write<LWOOBJID>(2001);
		stream.Write<LWOOBJID>(1);

		stream.Write(static_cast<uint32_t>(description.size()));
		for (const char16_t ch : description) {
			stream.Write(static_cast<uint16_t>(ch));
		}

		stream.Write(static_cast<uint32_t>(name.size()));
		for (const char16_t ch : name) {
			stream.Write(static_cast<uint16_t>(ch));
		}
	}

	void WritePlaceModelStream(RakNet::BitStream& stream, const LWOOBJID modelItemId) {
		stream.Write(modelItemId);
	}

	void WriteUpdateModelStream(RakNet::BitStream& stream, const LWOOBJID modelItemId, const NiPoint3& position, const NiQuaternion& rotation) {
		stream.Write(modelItemId);
		stream.Write(position);
		stream.Write(true);
		stream.Write(rotation);
	}

	void WriteDeleteModelStream(RakNet::BitStream& stream, const LWOOBJID modelEntityId, const int32_t deleteReason) {
		stream.Write(true);
		stream.Write(modelEntityId);
		stream.Write(true);
		stream.Write(deleteReason);
	}
}

class PropertyOwnershipTests : public GameDependenciesTest {
protected:
	RecordingPropertyDatabase* db = nullptr;
	Entity* propertyEntity = nullptr;
	PropertyManagementComponent* propMgmt = nullptr;
	Entity* ownerEntity = nullptr;
	Entity* visitorEntity = nullptr;
	SystemAddress ownerAddr = MakeAddress(0x0100007F, 10001);
	SystemAddress visitorAddr = MakeAddress(0x0200007F, 10002);
	SystemAddress unknownAddr = MakeAddress(0x0300007F, 10003);

	void SetUp() override {
		SetUpDependencies();

		delete Game::server;
		Game::server = new ConnectedServerMock();

		db = new RecordingPropertyDatabase();
		IProperty::Info seeded{};
		seeded.id = 90001;
		seeded.ownerId = 1001;
		seeded.cloneId = 0;
		seeded.name = "Owner Castle";
		seeded.description = "Original description";
		seeded.privacyOption = static_cast<uint32_t>(PropertyPrivacyOption::Friends);
		seeded.modApproved = 1;
		db->seededPropertyInfo = seeded;
		Database::_setDatabase(db);

		CDClientDatabase::Connect(":memory:");
		CDClientDatabase::ExecuteDML("CREATE TABLE PropertyTemplate (id INTEGER, mapID INTEGER, path TEXT);");
		CDClientDatabase::ExecuteDML("INSERT INTO PropertyTemplate (id, mapID, path) VALUES (1, 1, '');");
		CDClientDatabase::ExecuteDML("CREATE TABLE ComponentsRegistry (id INTEGER, component_type INTEGER, component_id INTEGER);");
		CDClientDatabase::ExecuteDML("INSERT INTO ComponentsRegistry (id, component_type, component_id) VALUES (6662, 11, 6662);");
		CDClientDatabase::ExecuteDML("CREATE TABLE Factions (faction INTEGER, enemyList TEXT);");

		auto& registry = CDClientManager::GetEntriesMutable<CDComponentsRegistryTable>();
		registry.insert_or_assign(static_cast<uint64_t>(info.lot), 0);
		registry.insert_or_assign(static_cast<uint64_t>(14), 0);
		CDItemComponent modelItem{};
		modelItem.id = 6662;
		modelItem.stackSize = 10;
		CDClientManager::GetEntriesMutable<CDItemComponentTable>().insert_or_assign(6662, modelItem);

		ownerEntity = CreatePlayerEntity(1001, "owner", ownerAddr);
		visitorEntity = CreatePlayerEntity(2002, "visitor", visitorAddr);

		EntityInfo propInfo = info;
		propertyEntity = Game::entityManager->CreateEntity(propInfo);
		propMgmt = propertyEntity->AddComponent<PropertyManagementComponent>(-1);
		propMgmt->SetOwner(ownerEntity);
		db->ResetCounts();
	}

	void TearDown() override {
		if (ownerEntity) PlayerManager::RemovePlayer(ownerEntity);
		if (visitorEntity) PlayerManager::RemovePlayer(visitorEntity);

		UserManager::Instance()->DeleteUser(ownerAddr);
		UserManager::Instance()->DeleteUser(visitorAddr);
		UserManager::Instance()->DeletePendingRemovals();

		TearDownDependencies();
	}

	Entity* CreatePlayerEntity(const LWOOBJID charId, const std::string& username, const SystemAddress& sysAddr) {
		EntityInfo playerInfo = info;
		auto* const entity = Game::entityManager->CreateEntity(playerInfo);

		auto* const user = UserManager::Instance()->CreateUser(sysAddr, username, u"session");
		EXPECT_NE(user, nullptr);

		auto* const character = new Character(charId, user);
		character->SetEntity(entity);
		user->GetCharacters().push_back(character);
		user->SetLoggedInChar(entity->GetObjectID());
		entity->SetCharacter(character);

		PlayerManager::AddPlayer(entity);
		return entity;
	}

	LWOOBJID AddUgcModelItemToOwner(const LWOOBJID spawnerId) {
		auto* inventoryComponent = ownerEntity->GetComponent<InventoryComponent>();
		if (!inventoryComponent) {
			inventoryComponent = ownerEntity->AddComponent<InventoryComponent>(-1);
		}

		LwoNameValue config;
		config.Insert(u"blueprintid", static_cast<LWOOBJID>(777));
		inventoryComponent->AddItem(6662, 1, eLootSourceType::NONE, eInventoryType::MODELS, config, LWOOBJID_EMPTY, false, false, spawnerId);
		auto* const item = inventoryComponent->FindItemBySubKey(spawnerId);
		EXPECT_NE(item, nullptr);
		return item ? item->GetId() : LWOOBJID_EMPTY;
	}
};

TEST_F(PropertyOwnershipTests, IsOwnerValidatesInstanceOwnerAndSender) {
	EXPECT_TRUE(PropertyManagementComponent::IsOwner(ownerAddr));
	EXPECT_FALSE(PropertyManagementComponent::IsOwner(visitorAddr));
	EXPECT_FALSE(PropertyManagementComponent::IsOwner(unknownAddr));

	propMgmt->SetOwnerId(LWOOBJID_EMPTY);
	EXPECT_FALSE(PropertyManagementComponent::IsOwner(ownerAddr));
	EXPECT_FALSE(PropertyManagementComponent::IsOwner(visitorAddr));

	Game::entityManager->DestroyEntity(propertyEntity);
	Game::entityManager->UpdateEntities(0.0f);
	propertyEntity = nullptr;
	propMgmt = nullptr;
	EXPECT_EQ(PropertyManagementComponent::Instance(), nullptr);
	EXPECT_FALSE(PropertyManagementComponent::IsOwner(ownerAddr));
}

TEST_F(PropertyOwnershipTests, HandleSetPropertyAccessRejectsVisitorAndAllowsOwner) {
	ASSERT_EQ(propMgmt->GetPrivacyOption(), PropertyPrivacyOption::Friends);

	RakNet::BitStream visitorStream;
	WriteSetPropertyAccessStream(visitorStream, PropertyPrivacyOption::Public);
	GameMessages::HandleSetPropertyAccess(visitorStream, propertyEntity, visitorAddr);

	EXPECT_EQ(visitorStream.GetReadOffset(), 0u);
	EXPECT_EQ(propMgmt->GetPrivacyOption(), PropertyPrivacyOption::Friends);
	EXPECT_EQ(db->moderationUpdates, 0);

	RakNet::BitStream ownerStream;
	WriteSetPropertyAccessStream(ownerStream, PropertyPrivacyOption::Public);
	GameMessages::HandleSetPropertyAccess(ownerStream, propertyEntity, ownerAddr);

	EXPECT_GT(ownerStream.GetReadOffset(), 0u);
	EXPECT_EQ(propMgmt->GetPrivacyOption(), PropertyPrivacyOption::Public);
	EXPECT_EQ(db->moderationUpdates, 1);
	EXPECT_EQ(db->lastModerationInfo.privacyOption, static_cast<uint32_t>(PropertyPrivacyOption::Public));
}

TEST_F(PropertyOwnershipTests, HandleUpdatePropertyOrModelForFilterCheckRejectsVisitorAndAllowsOwner) {
	ASSERT_EQ(propMgmt->GetPropertyName(), "Owner Castle");
	ASSERT_EQ(propMgmt->GetPropertyDescription(), "Original description");

	RakNet::BitStream visitorStream;
	WriteUpdatePropertyDetailsStream(visitorStream, u"Hacked Name", u"Hacked Description");
	GameMessages::HandleUpdatePropertyOrModelForFilterCheck(visitorStream, propertyEntity, visitorAddr);

	EXPECT_EQ(visitorStream.GetReadOffset(), 0u);
	EXPECT_EQ(propMgmt->GetPropertyName(), "Owner Castle");
	EXPECT_EQ(propMgmt->GetPropertyDescription(), "Original description");
	EXPECT_EQ(db->detailsUpdates, 0);
	EXPECT_EQ(db->lastSaveUpdates, 0);

	RakNet::BitStream ownerStream;
	WriteUpdatePropertyDetailsStream(ownerStream, u"Updated Castle", u"Updated description");
	GameMessages::HandleUpdatePropertyOrModelForFilterCheck(ownerStream, propertyEntity, ownerAddr);

	EXPECT_GT(ownerStream.GetReadOffset(), 0u);
	EXPECT_EQ(propMgmt->GetPropertyName(), "Updated Castle");
	EXPECT_EQ(propMgmt->GetPropertyDescription(), "Updated description");
	EXPECT_EQ(db->detailsUpdates, 1);
	EXPECT_EQ(db->lastSaveUpdates, 1);
	EXPECT_EQ(db->lastDetailsInfo.name, "Updated Castle");
	EXPECT_EQ(db->lastDetailsInfo.description, "Updated description");
}

TEST_F(PropertyOwnershipTests, HandlePropertyEditorBeginAndEndRejectVisitorAndAllowOwner) {
	ASSERT_EQ(propMgmt->GetPrivacyOption(), PropertyPrivacyOption::Friends);

	RakNet::BitStream emptyStream;
	GameMessages::HandlePropertyEditorBegin(emptyStream, propertyEntity, visitorAddr);
	EXPECT_EQ(propMgmt->GetPrivacyOption(), PropertyPrivacyOption::Friends);
	EXPECT_EQ(db->moderationUpdates, 0);

	GameMessages::HandlePropertyEditorEnd(emptyStream, propertyEntity, visitorAddr);
	EXPECT_EQ(propMgmt->GetPrivacyOption(), PropertyPrivacyOption::Friends);
	EXPECT_EQ(db->moderationUpdates, 0);
	EXPECT_EQ(db->lastSaveUpdates, 0);

	GameMessages::HandlePropertyEditorBegin(emptyStream, propertyEntity, ownerAddr);
	EXPECT_EQ(propMgmt->GetPrivacyOption(), PropertyPrivacyOption::Private);
	EXPECT_EQ(db->moderationUpdates, 1);

	GameMessages::HandlePropertyEditorEnd(emptyStream, propertyEntity, ownerAddr);
	EXPECT_EQ(propMgmt->GetPrivacyOption(), PropertyPrivacyOption::Friends);
	EXPECT_EQ(db->moderationUpdates, 3);
	EXPECT_EQ(db->lastSaveUpdates, 1);
}

TEST_F(PropertyOwnershipTests, HandlePlacePropertyModelRejectsVisitorAndAllowsOwner) {
	const LWOOBJID itemId = AddUgcModelItemToOwner(50001);
	ASSERT_NE(itemId, LWOOBJID_EMPTY);
	ASSERT_TRUE(propMgmt->GetModels().empty());

	RakNet::BitStream visitorStream;
	WritePlaceModelStream(visitorStream, itemId);
	GameMessages::HandlePlacePropertyModel(visitorStream, propertyEntity, visitorAddr);

	EXPECT_EQ(visitorStream.GetReadOffset(), 0u);
	EXPECT_TRUE(propMgmt->GetModels().empty());

	RakNet::BitStream ownerStream;
	WritePlaceModelStream(ownerStream, itemId);
	GameMessages::HandlePlacePropertyModel(ownerStream, propertyEntity, ownerAddr);

	EXPECT_GT(ownerStream.GetReadOffset(), 0u);
	EXPECT_EQ(propMgmt->GetModels().size(), 1u);
}

TEST_F(PropertyOwnershipTests, HandleUpdatePropertyModelRejectsVisitorAndAllowsOwner) {
	const LWOOBJID itemId = AddUgcModelItemToOwner(50002);
	ASSERT_NE(itemId, LWOOBJID_EMPTY);
	ASSERT_TRUE(propMgmt->GetModels().empty());

	RakNet::BitStream visitorStream;
	WriteUpdateModelStream(visitorStream, itemId, NiPoint3(1.0f, 2.0f, 3.0f), QuatUtils::IDENTITY);
	GameMessages::HandleUpdatePropertyModel(visitorStream, propertyEntity, visitorAddr);

	EXPECT_EQ(visitorStream.GetReadOffset(), 0u);
	EXPECT_TRUE(propMgmt->GetModels().empty());

	RakNet::BitStream ownerStream;
	WriteUpdateModelStream(ownerStream, itemId, NiPoint3(1.0f, 2.0f, 3.0f), QuatUtils::IDENTITY);
	GameMessages::HandleUpdatePropertyModel(ownerStream, propertyEntity, ownerAddr);

	EXPECT_GT(ownerStream.GetReadOffset(), 0u);
	EXPECT_EQ(propMgmt->GetModels().size(), 1u);
}

TEST_F(PropertyOwnershipTests, HandleDeletePropertyModelRejectsVisitorAndAllowsOwner) {
	ownerEntity->AddComponent<InventoryComponent>(-1);

	EntityInfo modelInfo = info;
	modelInfo.lot = 14;
	modelInfo.settings.Insert<LWOOBJID>(u"blueprintid", 888);
	modelInfo.settings.Insert<LWOOBJID>(u"userModelID", 60001);
	auto* const placedModel = Game::entityManager->CreateEntity(modelInfo);
	propMgmt->AddModel(placedModel->GetObjectID(), 60001);
	ASSERT_EQ(propMgmt->GetModels().size(), 1u);

	RakNet::BitStream visitorStream;
	WriteDeleteModelStream(visitorStream, placedModel->GetObjectID(), 1);
	GameMessages::HandleDeletePropertyModel(visitorStream, propertyEntity, visitorAddr);

	EXPECT_EQ(visitorStream.GetReadOffset(), 0u);
	EXPECT_EQ(propMgmt->GetModels().size(), 1u);
	EXPECT_TRUE(propMgmt->GetModels().contains(placedModel->GetObjectID()));

	RakNet::BitStream ownerStream;
	WriteDeleteModelStream(ownerStream, placedModel->GetObjectID(), 1);
	GameMessages::HandleDeletePropertyModel(ownerStream, propertyEntity, ownerAddr);

	EXPECT_GT(ownerStream.GetReadOffset(), 0u);
	EXPECT_TRUE(propMgmt->GetModels().empty());
}

TEST_F(PropertyOwnershipTests, RefactoredHandlersRejectVisitorBeforeReadingStream) {
	RakNet::BitStream behaviorsStream;
	behaviorsStream.Write<uint32_t>(12345);
	GameMessages::HandleControlBehaviors(behaviorsStream, propertyEntity, visitorAddr);
	EXPECT_EQ(behaviorsStream.GetReadOffset(), 0u);

	RakNet::BitStream bbbStream;
	bbbStream.Write<LWOOBJID>(12345);
	bbbStream.Write<uint32_t>(16);
	GameMessages::HandleBBBSaveRequest(bbbStream, propertyEntity, visitorAddr);
	EXPECT_EQ(bbbStream.GetReadOffset(), 0u);
}
