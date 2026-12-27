#include "server/component_routing_guard.h"
#include "server/dbmgr/pending_dbid_creations.h"

#include <cstdlib>
#include <iostream>
#include <limits>

namespace
{
struct FakeComponentInfos
{
	KBEngine::Network::Channel* pChannel;
	KBEngine::COMPONENT_TYPE componentType;
	KBEngine::COMPONENT_ID cid;
};

bool require(bool condition, const char* message)
{
	if (!condition)
		std::cerr << message << std::endl;
	return condition;
}

bool testMutatedTargetsFailClosed()
{
	char channelStorage = 0;
	auto* channel = reinterpret_cast<KBEngine::Network::Channel*>(&channelStorage);
	FakeComponentInfos online{channel, KBEngine::BASEAPP_TYPE, 42};
	FakeComponentInfos offline{NULL, KBEngine::BASEAPP_TYPE, 42};

	return require(KBEngine::Security::concreteComponentChannel(0, &online) == NULL,
		"component ID 0 retained discovery wildcard behavior in packet routing") &&
		require(KBEngine::Security::concreteComponentChannel(
			std::numeric_limits<KBEngine::COMPONENT_ID>::max(),
			static_cast<FakeComponentInfos*>(NULL)) == NULL,
			"unknown mutated component ID did not fail closed") &&
		require(KBEngine::Security::concreteComponentChannel(42, &offline) == NULL,
			"offline component was accepted as a route target") &&
		require(KBEngine::Security::concreteComponentChannel(42, &online) == channel,
			"valid component route was rejected");
}

bool testPayloadSenderMustMatchChannel()
{
	char sourceStorage = 0;
	char attackerStorage = 0;
	auto* source = reinterpret_cast<KBEngine::Network::Channel*>(&sourceStorage);
	auto* attacker = reinterpret_cast<KBEngine::Network::Channel*>(&attackerStorage);
	FakeComponentInfos registered{source, KBEngine::BASEAPP_TYPE, 7};

	return require(KBEngine::Security::isBoundComponentSource(7, &registered, source),
		"registered component source was rejected") &&
		require(!KBEngine::Security::isBoundComponentSource(7, &registered, attacker),
			"payload sender ID was trusted over the actual Channel") &&
		require(!KBEngine::Security::isBoundComponentSource(0, &registered, source),
			"zero sender ID inherited discovery wildcard behavior") &&
		require(!KBEngine::Security::isBoundComponentSource(7, &registered, NULL),
			"null source Channel was accepted") &&
		require(KBEngine::Security::isExpectedComponentSource(
			KBEngine::BASEAPP_TYPE, &registered, source),
			"registered source component type was rejected") &&
		require(!KBEngine::Security::isExpectedComponentSource(
			KBEngine::CELLAPP_TYPE, &registered, source),
			"wrong source component type was accepted");
}

bool testLocallyBoundReverseChannelIsAccepted()
{
	char registeredStorage = 0;
	char reverseStorage = 0;
	auto* registered = reinterpret_cast<KBEngine::Network::Channel*>(&registeredStorage);
	auto* reverse = reinterpret_cast<KBEngine::Network::Channel*>(&reverseStorage);
	FakeComponentInfos component{registered, KBEngine::BASEAPP_TYPE, 7};

	return require(KBEngine::Security::isBoundBidirectionalComponentSource(
			7, &component, registered, 0),
		"registered inbound Channel was rejected by the dual-connection guard") &&
		require(KBEngine::Security::isBoundBidirectionalComponentSource(
			7, &component, reverse, 7),
		"locally bound reverse Channel was rejected") &&
		require(!KBEngine::Security::isBoundBidirectionalComponentSource(
			7, &component, reverse, 8),
		"reverse Channel bound to another component was accepted") &&
		require(!KBEngine::Security::isBoundBidirectionalComponentSource(
			7, &component, reverse, 0),
		"unbound reverse Channel was accepted");
}

bool testManagerPairHasExactlyOneConnectionInitiator()
{
	const bool baseInitiates = KBEngine::Security::shouldInitiateSingleRoute(
		KBEngine::BASEAPPMGR_TYPE, KBEngine::CELLAPPMGR_TYPE);
	const bool cellInitiates = KBEngine::Security::shouldInitiateSingleRoute(
		KBEngine::CELLAPPMGR_TYPE, KBEngine::BASEAPPMGR_TYPE);

	return require(KBEngine::Security::isSingleRouteManagerPair(
			KBEngine::BASEAPPMGR_TYPE, KBEngine::CELLAPPMGR_TYPE),
		"BaseAppMgr/CellAppMgr pair was not recognized as a single route") &&
		require(baseInitiates != cellInitiates,
			"manager pair did not select exactly one connection initiator") &&
		require(!KBEngine::Security::isSingleRouteManagerPair(
			KBEngine::BASEAPP_TYPE, KBEngine::CELLAPP_TYPE),
			"EntityApp dual-route topology was changed by manager arbitration") &&
		require(KBEngine::Security::shouldInitiateSingleRoute(
			KBEngine::BASEAPP_TYPE, KBEngine::CELLAPP_TYPE),
			"non-manager connection was unexpectedly suppressed");
}

bool testMalformedMetricsFailClosed()
{
	return require(KBEngine::Security::isValidComponentMetric(0.f),
		"zero component metric was rejected") &&
		require(KBEngine::Security::isValidComponentMetric(1.f),
			"valid component metric was rejected") &&
		require(!KBEngine::Security::isValidComponentMetric(-1.f),
			"negative component metric was accepted") &&
		require(!KBEngine::Security::isValidComponentMetric(
			std::numeric_limits<float>::quiet_NaN()),
			"NaN component metric was accepted") &&
		require(!KBEngine::Security::isValidComponentMetric(
			std::numeric_limits<float>::infinity()),
			"infinite component metric was accepted");
}

bool testDBIDCreationReceipts()
{
	KBEngine::PendingDBIDCreations pending;
	const KBEngine::DBIDCreation remote{42, 123, 5, 2, 7, 11, 8, 12, 100};
	if (!require(pending.add(remote) && !pending.add(remote), "duplicate DBID registration replaced the original") ||
		!require(!pending.take(42, 124, 8, 12, false) && !pending.take(43, 123, 8, 12, false) &&
			!pending.take(42, 123, 9, 12, false) && !pending.take(42, 123, 8, 13, false) &&
			!pending.take(42, 123, 7, 12, false) && !pending.take(42, 123, 7, 11, true),
			"wrong DBID, entity, session or non-owner success consumed the registration"))
		return false;

	const auto failure = pending.take(42, 123, 7, 11, false);
	if (!require(failure && failure->owner == 8 && failure->entityID == 42 &&
			failure->dbInterfaceIndex == 2 && failure->scriptID == 5 && failure->dbid == 123 &&
			!pending.take(42, 123, 8, 12, false), "forwarding failure did not release the exact registration once"))
		return false;

	auto local = remote;
	local.owner = local.requester;
	local.ownerSession = local.requesterSession;
	return require(pending.add(local) && pending.take(42, 123, 7, 11, false),
			"local construction failure was ignored") &&
		require(pending.add(remote) && pending.take(42, 123, 8, 12, false),
			"target construction failure was ignored") &&
		require(pending.add(remote) && pending.take(42, 123, 8, 12, true) &&
			!pending.take(42, 123, 7, 11, false), "late failure could undo a successful creation") &&
		require(pending.add(remote) && pending.expire(99) == 0 && pending.expire(100) == 1 &&
			!pending.take(42, 123, 8, 12, false), "stale receipt matched an expired registration");
}

bool testMalformedDatabaseRequestsFailClosed()
{
	return require(KBEngine::Security::isValidPersistentEntityID(1),
		"valid persistent entity ID was rejected") &&
		require(!KBEngine::Security::isValidPersistentEntityID(0),
			"zero persistent entity ID was accepted") &&
		require(KBEngine::Security::isValidDatabaseQueryRoute(0, 7, 7) &&
			!KBEngine::Security::isValidDatabaseQueryRoute(0, 7, 8),
			"local DBID creation must stay on the requester") &&
		require(KBEngine::Security::isValidDatabaseQueryRoute(1, 7, 8) &&
			KBEngine::Security::isValidDatabaseQueryRoute(2, 7, 8) &&
			!KBEngine::Security::isValidDatabaseQueryRoute(1, 0, 8) &&
			!KBEngine::Security::isValidDatabaseQueryRoute(2, 7, 0) &&
			!KBEngine::Security::isValidDatabaseQueryRoute(3, 7, 8),
			"remote DBID creation requires a concrete requester and target") &&
		require(KBEngine::Security::isValidDBIDCreationForward(7, 7, true, 42, false) &&
			!KBEngine::Security::isValidDBIDCreationForward(8, 7, true, 42, false) &&
			!KBEngine::Security::isValidDBIDCreationForward(0, 0, true, 42, false) &&
			!KBEngine::Security::isValidDBIDCreationForward(7, 7, false, 42, false) &&
			!KBEngine::Security::isValidDBIDCreationForward(7, 7, true, 0, false) &&
			!KBEngine::Security::isValidDBIDCreationForward(7, 7, true, 42, true),
			"only a new entity may be forwarded to its registered owner") &&
		require(KBEngine::Security::isValidDatabaseQueryMode(0) &&
			KBEngine::Security::isValidDatabaseQueryMode(1) &&
			KBEngine::Security::isValidDatabaseQueryMode(2),
			"defined database query mode was rejected") &&
		require(!KBEngine::Security::isValidDatabaseQueryMode(-1) &&
			!KBEngine::Security::isValidDatabaseQueryMode(3),
			"undefined database query mode was accepted");
}
}

int main()
{
	if (!testMutatedTargetsFailClosed() ||
		!testPayloadSenderMustMatchChannel() ||
		!testLocallyBoundReverseChannelIsAccepted() ||
		!testManagerPairHasExactlyOneConnectionInitiator() ||
		!testMalformedMetricsFailClosed() ||
		!testDBIDCreationReceipts() ||
		!testMalformedDatabaseRequestsFailClosed())
		return EXIT_FAILURE;

	std::cout << "SECURITY_COMPONENT_ROUTING_GUARD_TEST_PASS" << std::endl;
	return EXIT_SUCCESS;
}
