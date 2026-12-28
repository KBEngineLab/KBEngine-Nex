#include "server/space_layout.h"
#include "server/space_balance.h"
#include "server/cell_handoff.h"
#include "server/cell_recovery.h"
#include "server/cell_backup.h"
#include "server/teleport_status.h"

#include <cstdio>
#include <limits>

namespace {
unsigned checks = 0;
bool check(bool condition, const char* name)
{
	++checks;
	if (!condition)
		std::fprintf(stderr, "SPACE_LAYOUT_TEST_FAIL check=%s\n", name);
	return condition;
}
}

static bool checkDefaultLayoutChange()
{
	using namespace KBEngine::SpaceLayout;
	Transaction current;
	current.layout.owner = 8001;
	current.layout.nodes = {{LEAF, 0.f, 1, 8001}};
	current.version = 1;
	current.state = ACTIVE;
	current.activated = true;
	Packet request;
	request.operation = REQUEST;
	request.sender = request.layout.owner = 8001;
	request.version = 2;
	if (!check(!current.canReplaceDefault(request), "explicit_single_cell_is_fixed"))
		return false;
	current.defaultLayout = true;
	if (!check(current.canReplaceDefault(request), "default_single_cell_can_be_promoted"))
		return false;
	current.split.emplace();
	if (!check(!current.canReplaceDefault(request), "cannot_overwrite_pending_split"))
		return false;
	current.split.reset();
	request.sender = 8002;
	if (!check(!current.canReplaceDefault(request), "cannot_replace_another_owner"))
		return false;
	request.sender = 8001;
	request.version = 1;
	if (!check(!current.canReplaceDefault(request), "cannot_replay_old_layout"))
		return false;
	request.version = 2;
	current.boundaryRevision = 2;
	return check(!current.canReplaceDefault(request), "merged_single_cell_is_not_default");
}

static bool checkAutomaticEnrollmentRetry()
{
	using namespace KBEngine;
	using namespace KBEngine::SpaceLayout;
	constexpr COMPONENT_ID owner = 8001, peer = 8002;
	constexpr uint64 firstVersion = 1, retryVersion = firstVersion + 1;

	Transaction enrollment;
	enrollment.autoBalance = true;
	enrollment.layout.owner = owner;
	enrollment.layout.nodes = {{LEAF, 0.f, 1, owner}};
	enrollment.version = firstVersion;
	if (!check(SpaceBalance::canStartEnrollment(nullptr, owner), "automatic_enrollment_first_probe") ||
		!check(!SpaceBalance::canStartEnrollment(&enrollment, owner), "automatic_enrollment_pending"))
		return false;

	// 首次 PREPARE 被拒绝后管理器保留旧记录，但同一个 Space 必须仍能重新纳管。
	enrollment.advance(FAILED, 2);
	if (!check(SpaceBalance::canStartEnrollment(&enrollment, owner), "automatic_enrollment_failed_retry") ||
		!check(!SpaceBalance::canStartEnrollment(&enrollment, peer), "automatic_enrollment_different_owner") ||
		!check(!enrollment.canRestart(firstVersion) && enrollment.canRestart(retryVersion),
			"automatic_enrollment_requires_newer_version") ||
		!check(!SpaceBalance::canSplitAutomatically(enrollment, owner, 2),
			"automatic_enrollment_cannot_split_failed_layout"))
		return false;

	for (bool Transaction::* flag : {&Transaction::activated, &Transaction::suspended, &Transaction::shutdownRequested})
	{
		enrollment.*flag = true;
		if (!check(!SpaceBalance::canStartEnrollment(&enrollment, owner), "automatic_enrollment_cannot_replace"))
			return false;
		enrollment.*flag = false;
	}
	enrollment.autoBalance = false;
	if (!check(!SpaceBalance::canStartEnrollment(&enrollment, owner), "automatic_enrollment_keeps_manual_layout"))
		return false;
	enrollment.autoBalance = true;
	enrollment.version = std::numeric_limits<uint64>::max();
	if (!check(!SpaceBalance::canStartEnrollment(&enrollment, owner), "automatic_enrollment_version_exhausted"))
		return false;
	enrollment.version = firstVersion;

	Transaction retry;
	retry.autoBalance = true;
	retry.layout = enrollment.layout;
	retry.version = retryVersion;
	if (!check(!retry.confirm(owner, firstVersion, PREPARING), "automatic_enrollment_ignores_stale_confirmation") ||
		!check(retry.confirm(owner, retryVersion, PREPARING), "automatic_enrollment_retry_prepared"))
		return false;
	retry.advance(COMMITTING, 3);
	if (!check(retry.confirm(owner, retryVersion, COMMITTING), "automatic_enrollment_retry_committed"))
		return false;
	retry.advance(ACTIVE, 4);
	retry.activated = true;
	Layout expanded = retry.layout;
	return check(!SpaceBalance::canStartEnrollment(&retry, owner) &&
		SpaceBalance::canSplitAutomatically(retry, owner, 4) &&
		expanded.splitCell(1, X, 0.f, peer) && expanded.cellForApp(peer),
		"automatic_enrollment_retry_can_expand");
}

int main()
{
	using namespace KBEngine;
	using namespace KBEngine::SpaceLayout;
	if (!checkDefaultLayoutChange() || !checkAutomaticEnrollmentRetry())
		return 1;

	SpaceBalance::LoadWindow pressure;
	pressure.observe(10, 1, 0.9f, 0.65f);
	pressure.observe(13, 1, 0.9f, 0.65f);
	if (!check(!pressure.sustained(15, 1), "automatic_split_ignores_short_pressure") ||
		!check(pressure.sustained(16, 1), "automatic_split_sustained_pressure") ||
		!check(!pressure.sustained(19, 1), "automatic_split_stale_pressure"))
		return 1;
	pressure.observe(17, 1, 0.5f, 0.65f);
	pressure.observe(18, 1, 0.9f, 0.65f);
	if (!check(!pressure.sustained(20, 1), "automatic_split_pressure_hysteresis"))
		return 1;
	std::vector<float> xs(10, 0.f), zs{-30.f, -30.f, -30.f, 30.f, 30.f, 30.f, 30.f, 30.f, 30.f, 30.f};
	const auto cut = SpaceBalance::chooseCut(xs, zs, Bounds{}, 2.f);
	Bounds narrow;
	narrow.minZ = 1.f;
	if (!check(cut.axis == Z && cut.position == 0.f && cut.useful == 3, "automatic_split_balanced_cut") ||
		!check(SpaceBalance::chooseCut(xs, zs, Bounds{}, 31.f).axis == LEAF, "automatic_split_no_gain_in_margin") ||
		!check(SpaceBalance::chooseCut(xs, zs, narrow, 2.f).axis == LEAF, "automatic_split_rejects_cut_outside_cell"))
		return 1;

	Packet balance;
	balance.sender = 8001;
	balance.spaceID = 7;
	balance.balanceProbe = 10;
	auto readBalance = [&](Operation op, bool valid)
	{
		balance.operation = op;
		MemoryStream stream;
		balance.write(stream);
		Packet decoded;
		return decoded.read(stream) == valid && (!valid || (decoded.operation == op &&
			decoded.balanceProbe == balance.balanceProbe && decoded.version == balance.version &&
			decoded.revision == balance.revision));
	};
	if (!check(readBalance(BALANCE_PROBE, true), "automatic_split_unmanaged_probe") ||
		!check(readBalance(BALANCE_PLAN, false), "automatic_split_plan_requires_version"))
		return 1;
	balance.version = 1;
	balance.revision = 1;
	balance.balanceAxis = Z;
	balance.boundaryPosition = cut.position;
	balance.layout.owner = 8001;
	balance.layout.nodes = {{LEAF, 0.f, 1, 8001}};
	balance.resources.scriptModule = "Space";
	if (!check(readBalance(BALANCE_PLAN, true), "automatic_split_versioned_plan") ||
		!check(readBalance(BALANCE_ENROLL, true), "automatic_split_single_cell_enrollment"))
		return 1;
	balance.layout.nodes.front().cellID = 2;
	if (!check(readBalance(BALANCE_ENROLL, false), "automatic_split_enrollment_requires_initial_cell"))
		return 1;

	if (!check(SpaceBalance::shouldAutoBalance(DEFAULT_LAYOUT_REQUEST, true), "default_layout_can_balance") ||
		!check(!SpaceBalance::shouldAutoBalance(DEFAULT_LAYOUT_REQUEST, false), "default_layout_dynamic_disabled") ||
		!check(!SpaceBalance::shouldAutoBalance(REQUEST, true), "manual_layout_stays_fixed") ||
		!check(SpaceBalance::shouldAutoBalance(BALANCE_ENROLL, true), "probe_enrollment_can_balance"))
		return 1;

	balance.balanceProbe = 0;
	if (!check(readBalance(DEFAULT_LAYOUT_REQUEST, false), "default_layout_requires_initial_cell"))
		return 1;
	balance.layout.nodes.front().cellID = 1;
	if (!check(readBalance(DEFAULT_LAYOUT_REQUEST, true), "default_layout_without_probe") ||
		!check(readBalance(REQUEST, true), "manual_single_cell_layout") ||
		!check(readBalance(BALANCE_ENROLL, false), "automatic_enrollment_requires_probe"))
		return 1;
	balance.revision = 2;
	if (!check(readBalance(DEFAULT_LAYOUT_REQUEST, false), "default_layout_requires_initial_revision"))
		return 1;
	balance.revision = 1;
	balance.sender = 8002;
	if (!check(readBalance(DEFAULT_LAYOUT_REQUEST, false), "default_layout_requires_owner"))
		return 1;
	balance.sender = 8001;

	Layout layout;
	layout.owner = 8001;
	layout.nodes = {
		{X, 10.f, 0, 0},
		{Z, 20.f, 0, 0}, {LEAF, 0.f, 1, 8001}, {LEAF, 0.f, 2, 8002},
		{Z, 20.f, 0, 0}, {LEAF, 0.f, 3, 8003}, {LEAF, 0.f, 4, 8004}
	};
	balance.layout = layout;
	if (!check(readBalance(DEFAULT_LAYOUT_REQUEST, false), "default_layout_requires_single_cell") ||
		!check(readBalance(REQUEST, true), "manual_multi_cell_layout") ||
		!check(layout.validate(), "four_cells") ||
		!check(layout.cellAt(9.f, 19.f)->cellappID == 8001, "left_bottom") ||
		!check(layout.cellAt(9.f, 20.f)->cellappID == 8002, "z_boundary") ||
		!check(layout.cellAt(10.f, 19.f)->cellappID == 8003, "x_boundary") ||
		!check(layout.cellAt(10.f, 20.f)->cellappID == 8004, "intersection") ||
		!check(layout.cellAt(std::numeric_limits<float>::quiet_NaN(), 0) == NULL, "nan_position") ||
		!check(layout.cellAt(0, std::numeric_limits<float>::infinity()) == NULL, "infinite_position"))
		return 1;
	Bounds bounds;
	if (!check(layout.boundsForApp(8002, bounds) && bounds.maxX == 10.f &&
		bounds.minZ == 20.f && std::isinf(bounds.minX) && std::isinf(bounds.maxZ), "cell_bounds") ||
		!check(!layout.boundsForApp(9999, bounds), "unknown_cell"))
		return 1;
	if (!check(layout.boundsForApp(8002, bounds), "handoff_bounds") ||
		!check(!bounds.crossedBy(10.f, 20.f, 2.f), "inside_handoff_margin_x") ||
		!check(!bounds.crossedBy(9.f, 19.f, 2.f), "inside_handoff_margin_z") ||
		!check(bounds.crossedBy(12.f, 21.f, 2.f), "handoff_margin_x") ||
		!check(bounds.crossedBy(9.f, 18.f, 2.f), "handoff_margin_z") ||
		!check(bounds.crossedBy(10.f, 20.f, 0.f), "right_owns_x_boundary") ||
		!check(!bounds.crossedBy(9.f, 20.f, 0.f), "upper_owns_z_boundary") ||
		!check(!bounds.crossedBy(-std::numeric_limits<float>::infinity(), 20.f, 0.f), "non_finite_handoff_position"))
		return 1;
	Layout invalid = layout;
	invalid.nodes[3].cellappID = 8001;
	if (!check(!invalid.validate(), "one_cell_per_app"))
		return 1;
	invalid = layout;
	invalid.nodes[3].cellID = 1;
	if (!check(!invalid.validate(), "duplicate_cell_id"))
		return 1;
	invalid = layout;
	invalid.nodes[4].axis = X;
	invalid.nodes[4].position = 9.f;
	if (!check(!invalid.validate(), "boundary_outside_parent"))
		return 1;
	invalid = layout;
	invalid.nodes.pop_back();
	if (!check(!invalid.validate(), "missing_subtree"))
		return 1;
	invalid = layout;
	invalid.nodes.push_back(Node{LEAF, 0.f, 5, 8005});
	if (!check(!invalid.validate(), "extra_subtree"))
		return 1;
	invalid = layout;
	invalid.owner = 9999;
	if (!check(!invalid.validate(), "missing_owner"))
		return 1;
	for (float position : {std::numeric_limits<float>::infinity(),
		-std::numeric_limits<float>::infinity(), std::numeric_limits<float>::quiet_NaN()})
	{
		invalid = layout;
		invalid.nodes[0].position = position;
		if (!check(!invalid.validate(), "non_finite_boundary"))
			return 1;
	}
	Layout moved = layout;
	if (!check(moved.moveBoundary(0, 12.f), "move_root_boundary") ||
		!check(moved.cellAt(11.f, 19.f)->cellID == 1 && moved.cellAt(12.f, 20.f)->cellID == 4 &&
			moved.owner == layout.owner && moved.participants() == layout.participants(), "move_preserves_cells") ||
		!check(moved.boundsForApp(8002, bounds) && bounds.maxX == 12.f, "updated_cell_bounds") ||
		!check(!moved.moveBoundary(2, 30.f) && !moved.moveBoundary(7, 30.f) &&
			!moved.moveBoundary(0, 12.f) && !moved.moveBoundary(0, std::numeric_limits<float>::infinity()),
			"reject_invalid_boundary_move"))
		return 1;
	Layout nested = layout;
	nested.nodes[1].axis = X;
	nested.nodes[1].position = 5.f;
	if (!check(nested.validate() && !nested.moveBoundary(0, 5.f) && !nested.moveBoundary(1, 11.f) &&
		nested.cellAt(6.f, 0.f)->cellID == 2, "reject_crossing_child_boundary"))
		return 1;
	Layout split = layout;
	if (!check(!split.splitCell(1, X, 10.f, 8005) && !split.splitCell(1, Z, 20.f, 8005) &&
		!split.splitCell(1, X, 5.f, 8003) && !split.splitCell(9, X, 5.f, 8005) &&
		split.cellAt(5.f, 19.f)->cellID == 1, "reject_split_without_changing_tree") ||
		!check(split.splitCell(1, X, 5.f, 8005) &&
			split.owner == 8001 && split.cellAt(4.f, 19.f)->cellID == 1 &&
			split.cellAt(5.f, 19.f)->cellID == 5 && split.cellAt(5.f, 20.f)->cellID == 2 &&
			split.cellAt(10.f, 19.f)->cellID == 3, "split_nested_cell_preserves_other_regions"))
		return 1;
	Layout merged = split;
	COMPONENT_ID retiring = 0;
	if (!check(!merged.mergeCells(1, 5, retiring) && !merged.mergeCells(5, 2, retiring) &&
		!merged.mergeCells(5, 5, retiring) && !merged.mergeCells(9, 1, retiring) &&
		!retiring && merged.participants() == split.participants(), "reject_invalid_merge_without_changing_tree") ||
		!check(merged.mergeCells(5, 1, retiring) && retiring == 8005 && merged.owner == 8001 &&
			merged.cellAt(9.f, 19.f)->cellID == 1 && merged.cellAt(5.f, 20.f)->cellID == 2 &&
			merged.cellAt(10.f, 19.f)->cellID == 3 && merged.participants() == layout.participants(),
			"merge_siblings_preserves_owner_and_remaining_cells") ||
		!check(merged.mergeCells(3, 4, retiring) && retiring == 8003 &&
			merged.cellAt(10.f, 19.f)->cellID == 4, "merge_can_keep_right_cell") ||
		!check(merged.splitCell(1, X, 5.f, 8005, 5) && merged.cellAt(5.f, 19.f)->cellID == 6,
			"split_does_not_reuse_retired_cell_number"))
		return 1;
	Layout two;
	two.owner = 8001;
	two.nodes = {{X, 0.f, 0, 0}, {LEAF, 0.f, 1, 8001}, {LEAF, 0.f, 2, 8002}};
	if (!check(two.validate() && two.mergeCells(2, 1, retiring) && retiring == 8002 &&
		two.nodes.size() == 1 && two.cellAt(500.f, 800.f)->cellID == 1, "merge_root_keeps_space"))
		return 1;

	Layout three;
	three.owner = 8001;
	three.nodes = {{X, 0.f}, {LEAF, 0.f, 1, 8001}, {Z, 10.f}, {LEAF, 0.f, 2, 8002}, {LEAF, 0.f, 3, 8003}};
	auto shrinkOwner = three;
	auto shrinkPeer = three;
	if (!check(!shrinkOwner.removeFailedCell(8999) && shrinkOwner.removeFailedCell(8001) &&
		shrinkOwner.owner == 8002 && shrinkOwner.nodes.size() == 3 &&
		shrinkOwner.cellAt(-100.f, 9.f)->cellID == 2 && shrinkOwner.cellAt(-100.f, 10.f)->cellID == 3 &&
		shrinkOwner.cellAt(100.f, 9.f)->cellID == 2 && !shrinkOwner.cellForApp(8001),
		"fault_shrink_promotes_neighbor_subtree_and_transfers_owner") ||
		!check(shrinkPeer.removeFailedCell(8003) && shrinkPeer.owner == 8001 &&
			shrinkPeer.cellAt(1.f, 20.f)->cellID == 2 && shrinkPeer.cellAt(-1.f, 20.f)->cellID == 1 &&
			shrinkPeer.removeFailedCell(8002) && shrinkPeer.cellAt(100.f, 100.f)->cellID == 1 &&
			!shrinkPeer.removeFailedCell(8001), "fault_shrink_keeps_surviving_owner_and_last_cell"))
		return 1;

	Packet request;
	request.sender = 8001;
	request.operation = REQUEST;
	request.spaceID = 100;
	request.version = 9;
	request.revision = 1;
	request.layout = layout;
	request.resources.scriptModule = "Space";
	request.resources.geometryPath = "spaces/test";
	request.resources.loadGeometry = true;
	request.resources.geometryRevision = 1;
	request.resources.geometryParams[0] = "world.navmesh";
	request.resources.data["_mapping"] = request.resources.geometryPath;
	request.resources.data["weather"] = "\xe9\x9b\xa8";
	for (uint8 operation : {BOUNDARY_REQUEST, BOUNDARY_APPLY, BOUNDARY_APPLIED, BOUNDARY_RESULT})
	{
		Packet update;
		update.sender = request.sender;
		update.operation = operation;
		update.spaceID = request.spaceID;
		update.version = request.version;
		update.revision = operation == BOUNDARY_REQUEST ? 0 : 1;
		update.boundaryIndex = 4;
		update.boundaryPosition = -12.f;
		if (operation == BOUNDARY_RESULT)
		{
			update.success = false;
			update.error = "Space is closing";
		}
		MemoryStream stream;
		update.write(stream);
		Packet received;
		if (!check(received.read(stream) && received.operation == operation &&
			received.version == update.version && received.revision == update.revision &&
			received.success == update.success && received.error == update.error &&
			((operation != BOUNDARY_REQUEST && operation != BOUNDARY_APPLY) ||
				(received.boundaryIndex == update.boundaryIndex && received.boundaryPosition == update.boundaryPosition)),
			"boundary_packet_roundtrip"))
			return 1;
		stream << uint8(0);
		if (!check(!received.read(stream), "boundary_packet_trailing"))
			return 1;
	}
	Packet badMove = request;
	badMove.operation = BOUNDARY_APPLY;
	badMove.boundaryIndex = static_cast<uint16>(MAX_NODES);
	MemoryStream invalidIndex;
	badMove.write(invalidIndex);
	Packet badResult;
	if (!check(!badResult.read(invalidIndex), "boundary_packet_invalid_index"))
		return 1;
	MemoryStream encoded;
	request.write(encoded);
	Packet decoded;
	if (!check(decoded.read(encoded) && decoded.layout.validate() &&
		decoded.resources.data == request.resources.data &&
		decoded.resources.geometryParams == request.resources.geometryParams &&
		decoded.resources.geometryRevision == request.resources.geometryRevision, "resource_roundtrip"))
		return 1;
	// 截断每一个字节位置，确保未完成的布局和资源消息都在读取前被拒绝。
	for (size_t count = 0; count < encoded.length(); ++count)
	{
		MemoryStream truncated;
		truncated.append(encoded.data(), count);
		Packet partial;
		if (!check(!partial.read(truncated), "truncated_packet"))
			return 1;
	}
	encoded << uint8(0);
	Packet trailing;
	if (!check(!trailing.read(encoded), "trailing_bytes"))
		return 1;
	Packet excessive = request;
	excessive.resources.data["large"] = std::string(MAX_VALUE_BYTES + 1, 'x');
	MemoryStream large;
	excessive.write(large);
	Packet refused;
	if (!check(!refused.read(large), "oversized_value"))
		return 1;
	excessive = request;
	excessive.resources.data["_mapping"] = "spaces/other";
	MemoryStream inconsistent;
	excessive.write(inconsistent);
	Packet mismatched;
	if (!check(!mismatched.read(inconsistent), "inconsistent_mapping"))
		return 1;
	CellPeerRoute peerRoute;
	peerRoute.internalIP = 0x7f000001;
	peerRoute.internalPort = 20013;
	peerRoute.groupOrder = 2;
	peerRoute.username = "cell";
	for (uint8 operation : {SPLIT_PREPARE, SPLIT_STAGE, SPLIT_READY, SPLIT_APPLY, SPLIT_APPLIED,
		SPLIT_COMPLETE, SPLIT_CANCEL, SPLIT_DRAINED, SPLIT_DISCARDED, SPLIT_CHECK_TARGET})
	{
		Packet update = request;
		update.operation = operation;
		update.splitAttempt = 5;
		update.splitSource = 8001;
		update.splitTarget = 8005;
		update.layout = split;
		for (const auto cid : update.layout.participants())
			update.cellPeerRoutes.emplace(cid, peerRoute);
		MemoryStream stream;
		update.write(stream);
		Packet received;
		if (!check(received.read(stream) && received.operation == operation &&
			received.splitAttempt == update.splitAttempt && received.revision == update.revision &&
			(operation != SPLIT_CANCEL || received.splitTarget == update.splitTarget), "split_packet_roundtrip"))
			return 1;
		MemoryStream truncated;
		truncated.append(stream.data(), stream.length() - 1);
		if (!check(!received.read(truncated), "truncated_split_packet"))
			return 1;
	}
	Packet invalidSplitCheck = request;
	invalidSplitCheck.operation = SPLIT_CHECK_TARGET;
	invalidSplitCheck.splitAttempt = 0;
	MemoryStream missingAttempt;
	invalidSplitCheck.write(missingAttempt);
	Packet invalidSplitPacket;
	if (!check(!invalidSplitPacket.read(missingAttempt), "split_check_requires_attempt"))
		return 1;
	for (uint8 operation : {MERGE_PREPARE, MERGE_READY, MERGE_DRAIN, MERGE_DRAINED, MERGE_CHECK,
		MERGE_APPLY, MERGE_APPLIED, MERGE_REMOVED, MERGE_CANCEL, MERGE_BLOCKED, MERGE_CANCELLED, MERGE_RESUME})
	{
		Packet update = request;
		update.operation = operation;
		update.mergeAttempt = 7;
		update.mergeRetiring = 5;
		update.mergeKeeping = 1;
		update.success = operation != MERGE_READY;
		if (operation == MERGE_BLOCKED)
			update.error = "entity 42: target Ghost snapshot exceeds 256 KiB";
		MemoryStream stream;
		update.write(stream);
		Packet received;
		if (!check(received.read(stream) && received.mergeAttempt == update.mergeAttempt &&
			received.operation == update.operation && received.revision == update.revision &&
			received.success == update.success && received.error == update.error && (operation != MERGE_PREPARE ||
				(received.mergeRetiring == 5 && received.mergeKeeping == 1)), "merge_packet_roundtrip"))
			return 1;
		MemoryStream truncated;
		truncated.append(stream.data(), stream.length() - 1);
		stream << uint8(0);
		if (!check(!received.read(truncated) && !received.read(stream), "reject_invalid_merge_packet"))
			return 1;
	}
	for (uint8 operation = REQUEST; operation <= RESOURCES; ++operation)
	{
		Packet packet = request;
		packet.operation = operation;
		packet.error = "preparation failed";
		packet.key = "weather";
		packet.value = "rain";
		if (operation == COMPLETE)
			packet.cellPeerRoutes.emplace(8002, peerRoute);
		MemoryStream stream;
		packet.write(stream);
		Packet result;
		if (!check(result.read(stream) && result.operation == operation, "operation_roundtrip"))
			return 1;
		if (operation == COMPLETE)
		{
			const auto peer = result.cellPeerRoutes.find(8002);
			if (!check(peer != result.cellPeerRoutes.end() &&
				peer->second.internalIP == peerRoute.internalIP &&
				peer->second.internalPort == peerRoute.internalPort &&
				peer->second.groupOrder == peerRoute.groupOrder &&
				peer->second.username == peerRoute.username, "complete_peer_route_roundtrip"))
				return 1;
			MemoryStream truncated;
			truncated.append(stream.data(), stream.length() - 1);
			Packet partial;
			if (!check(!partial.read(truncated), "truncated_peer_route"))
				return 1;
		}
	}
	MemoryStream duplicatePeers;
	duplicatePeers << COMPONENT_ID(8001) << uint8(COMPLETE) << SPACE_ID(100) << uint64(9)
		<< uint64(1) << uint16(2);
	for (int i = 0; i < 2; ++i)
	{
		duplicatePeers << COMPONENT_ID(8002);
		peerRoute.write(duplicatePeers);
	}
	Packet invalidPeers;
	if (!check(!invalidPeers.read(duplicatePeers), "duplicate_peer_route"))
		return 1;
	Packet invalidPeer = request;
	invalidPeer.operation = COMPLETE;
	peerRoute.internalPort = 0;
	invalidPeer.cellPeerRoutes.emplace(8002, peerRoute);
	MemoryStream zeroPort;
	invalidPeer.write(zeroPort);
	if (!check(!invalidPeers.read(zeroPort), "zero_peer_port"))
		return 1;
	for (uint8 operation : {SET_DATA, DELETE_DATA, RESOURCES})
	{
		Packet rejected;
		rejected.sender = 5001;
		rejected.operation = UPDATE_REJECTED;
		rejected.rejectedOperation = operation;
		rejected.spaceID = request.spaceID;
		rejected.version = request.version;
		rejected.revision = 4;
		rejected.key = operation == RESOURCES ? "" : "weather";
		rejected.error = "resource limit exceeded";
		MemoryStream stream;
		rejected.write(stream);
		Packet result;
		if (!check(result.read(stream) && result.operation == UPDATE_REJECTED &&
			result.sender == rejected.sender && result.rejectedOperation == operation &&
			result.spaceID == rejected.spaceID && result.version == rejected.version &&
			result.revision == rejected.revision && result.key == rejected.key &&
			result.error == rejected.error, "resource_rejection_roundtrip"))
			return 1;
		MemoryStream truncated;
		truncated.append(stream.data(), stream.length() - 1);
		Packet partial;
		if (!check(!partial.read(truncated), "truncated_resource_rejection"))
			return 1;
	}
	Packet invalidRejection = request;
	invalidRejection.operation = UPDATE_REJECTED;
	invalidRejection.rejectedOperation = SUSPEND;
	invalidRejection.error = "resource limit exceeded";
	MemoryStream wrongOperation;
	invalidRejection.write(wrongOperation);
	Packet wrongRejection;
	if (!check(!wrongRejection.read(wrongOperation), "invalid_rejected_operation"))
		return 1;
	Transaction transaction;
	transaction.layout = layout;
	transaction.version = 9;
	if (!check(!transaction.confirm(8001, 8, PREPARING), "stale_confirmation") ||
		!check(!transaction.confirm(9999, 9, PREPARING), "unknown_confirmation") ||
		!check(!transaction.confirm(8001, 9, COMMITTING), "wrong_phase") ||
		!check(!transaction.confirm(8001, 9, PREPARING), "first_confirmation") ||
		!check(!transaction.confirm(8001, 9, PREPARING), "duplicate_confirmation") ||
		!check(!transaction.confirm(8002, 9, PREPARING), "second_confirmation") ||
		!check(!transaction.confirm(8003, 9, PREPARING), "third_confirmation") ||
		!check(transaction.confirm(8004, 9, PREPARING), "all_prepared"))
		return 1;
	transaction.advance(COMMITTING, 100);
	if (!check(transaction.acknowledged.empty() && transaction.started == 100, "advance_phase") ||
		!check(!transaction.confirm(8001, 9, PREPARING), "late_preparation") ||
		!check(!transaction.confirm(8001, 9, COMMITTING), "first_commit") ||
		!check(!transaction.confirm(8002, 9, COMMITTING), "second_commit") ||
		!check(!transaction.confirm(8003, 9, COMMITTING), "third_commit") ||
		!check(transaction.confirm(8004, 9, COMMITTING), "all_committed"))
		return 1;

	using Removal = Transaction::Removal;
	transaction.advance(ACTIVE, 101);
	transaction.boundaryRevision = 2;
	using Migration = Transaction::SplitMigration;
	transaction.splitAttempt = 3;
	transaction.splitMigrationSource = 8001;
	transaction.splitMigrationTarget = 8002;
	transaction.splitMigration = Migration::CheckingSource;
	Packet drained = request;
	drained.operation = SPLIT_DRAINED;
	drained.sender = 8001;
	drained.version = 9;
	drained.revision = 2;
	drained.splitAttempt = 3;
	if (!check(transaction.canConfirmSplitMigration(drained), "split_accept_source"))
		return 1;
	drained.sender = 8002;
	if (!check(!transaction.canConfirmSplitMigration(drained), "split_ignore_target_before_source"))
		return 1;
	transaction.splitMigration = Migration::CheckingTarget;
	Packet staleDrained = drained;
	--staleDrained.splitAttempt;
	if (!check(!transaction.canConfirmSplitMigration(staleDrained), "split_ignore_old_attempt"))
		return 1;
	staleDrained = drained;
	--staleDrained.revision;
	if (!check(!transaction.canConfirmSplitMigration(staleDrained), "split_ignore_old_revision"))
		return 1;
	staleDrained = drained;
	--staleDrained.version;
	if (!check(!transaction.canConfirmSplitMigration(staleDrained), "split_ignore_old_layout"))
		return 1;
	staleDrained = drained;
	staleDrained.sender = 8001;
	if (!check(!transaction.canConfirmSplitMigration(staleDrained) &&
		transaction.canConfirmSplitMigration(drained), "split_accept_only_target_after_source"))
		return 1;
	transaction.interruptSplitMigration();
	if (!check(transaction.splitMigration == Migration::Interrupted &&
		!transaction.canConfirmSplitMigration(drained), "split_ignore_drained_after_interruption"))
		return 1;

	transaction.boundaryConfirmation = Transaction::BoundaryConfirmation{101, {}};
	if (!check(!transaction.confirmBoundary(8001, 8, 2) &&
		!transaction.confirmBoundary(8001, 9, 1) &&
		!transaction.confirmBoundary(9999, 9, 2) &&
		transaction.boundaryConfirmation->acknowledged.empty(), "ignore_stale_boundary_confirmations") ||
		!check(!transaction.confirmBoundary(8001, 9, 2) &&
			!transaction.confirmBoundary(8001, 9, 2) &&
			!transaction.confirmBoundary(8002, 9, 2) &&
			!transaction.confirmBoundary(8003, 9, 2) &&
			transaction.confirmBoundary(8004, 9, 2), "confirm_boundary_on_all_cells"))
		return 1;
	if (!check(transaction.recordRemoval(8002, 8) == Removal::Ignore, "old_replica_removal") ||
		!check(transaction.recordRemoval(9999, 9) == Removal::Ignore, "nonparticipant_removal") ||
		!check(transaction.recordRemoval(8002, 9) == Removal::Fail, "active_participant_removal"))
		return 1;
	transaction.advance(RELEASING, 102);
	if (!check(transaction.recordRemoval(8001, 8) == Removal::Ignore &&
		transaction.acknowledged.empty(), "old_removal_not_acknowledged") ||
		!check(transaction.recordRemoval(8001, 9) == Removal::Ignore, "first_removal") ||
		!check(transaction.recordRemoval(8001, 9) == Removal::Ignore, "duplicate_removal") ||
		!check(transaction.recordRemoval(8002, 9) == Removal::Ignore, "second_removal") ||
		!check(transaction.recordRemoval(8003, 9) == Removal::Ignore, "third_removal") ||
		!check(transaction.recordRemoval(8004, 9) == Removal::Erase, "all_removed"))
		return 1;
	transaction.advance(FAILED, 103);
	if (!check(transaction.recordRemoval(8002, 9) == Removal::Ignore, "failed_replica_removed") ||
		!check(transaction.recordRemoval(8001, 8) == Removal::Ignore, "old_failed_owner_removal") ||
		!check(transaction.recordRemoval(8001, 9) == Removal::Erase, "failed_owner_removal"))
		return 1;
	transaction.suspended = true;
	if (!check(transaction.recordRemoval(8001, 9) == Removal::Ignore, "suspended_layout_retained"))
		return 1;

	Resources next = request.resources;
	next.setGeometry(next.geometryPath, true, {{0, std::string(4097, 'x')}});
	if (!check(!next.validate() && request.resources.validate(), "invalid_geometry_candidate"))
		return 1;
	next.setGeometry("spaces/second", true, {{0, "alternate.bin"}});
	if (!check(next.validate() && next.data.at("_mapping") == "spaces/second" &&
		next.data.at("weather") == request.resources.data.at("weather"), "mapping_update_keeps_spacedata"))
		return 1;

	MemoryStream recoveryScope;
	const CellRecovery::LegacyRestoreSource firstFailure{8002, 230};
	const CellRecovery::LegacyRestoreSource secondFailure{8002, 231};
	MemoryStream restoreSource;
	secondFailure.write(restoreSource);
	BoundedStreamReader restoreReader(restoreSource);
	CellRecovery::LegacyRestoreSource decodedSource;
	if (!check(firstFailure.isSameConnection(19, 19, 0) && firstFailure.isSameConnection(19, 20, 230) &&
		!firstFailure.isSameConnection(19, 20, 231) && !firstFailure.isSameConnection(19, 0, 230),
		"legacy_restore_ignores_replacement_connection") ||
		!check(decodedSource.read(restoreReader) && restoreReader.empty() && decodedSource == secondFailure &&
			!(decodedSource == firstFailure), "legacy_restore_separates_consecutive_failures"))
		return 1;

	recoveryScope << COMPONENT_ID(8002) << uint64(19) << uint16(2) << uint64(230) << SPACE_ID(10) << SPACE_ID(20);
	BoundedStreamReader scopeRequest(recoveryScope);
	CellRecovery::Query query;
	if (!check(query.read(scopeRequest) && query.lost == 8002 && query.session == 19 && query.process == 230 &&
		query.spaces == std::vector<SPACE_ID>{10, 20}, "recovery_scope_query") ||
		!check(!query.read(scopeRequest), "empty_recovery_scope_query"))
		return 1;
	MemoryStream repeatedSpace;
	repeatedSpace << COMPONENT_ID(8002) << uint64(19) << uint16(2) << uint64(230) << SPACE_ID(10) << SPACE_ID(10);
	BoundedStreamReader repeatedScope(repeatedSpace);
	MemoryStream tooManySpaces;
	tooManySpaces << COMPONENT_ID(8002) << uint64(19) << uint16(CellRecovery::MAX_SPACES_PER_QUERY + 1);
	BoundedStreamReader tooManyScopes(tooManySpaces);
	if (!check(!query.read(repeatedScope), "duplicate_recovery_scope") ||
		!check(!query.read(tooManyScopes), "oversized_recovery_scope_query"))
		return 1;

	MemoryStream scopedExit;
	scopedExit << COMPONENT_ID(8002) << uint64(19) << uint16(1);
	CellRecovery::ScopeResult{10, CellRecovery::Scope::CONFIRMED_EXIT, 7, 230, 8005, 9}.write(scopedExit);
	BoundedStreamReader scopedExitReader(scopedExit);
	CellRecovery::Reply reply;
	MemoryStream invalidExit;
	invalidExit << COMPONENT_ID(8002) << uint64(19) << uint16(1);
	CellRecovery::ScopeResult{10, CellRecovery::Scope::CONFIRMED_EXIT, 0, 230}.write(invalidExit);
	BoundedStreamReader invalidExitReader(invalidExit);
	MemoryStream missingProcess;
	CellRecovery::ScopeResult{10, CellRecovery::Scope::CONFIRMED_EXIT, 7}.write(missingProcess);
	BoundedStreamReader missingProcessReader(missingProcess);
	MemoryStream invalidReplacement;
	invalidReplacement << COMPONENT_ID(8002) << uint64(19) << uint16(1);
	CellRecovery::ScopeResult{10, CellRecovery::Scope::CONFIRMED_EXIT, 7, 230, 8005, 7}.write(invalidReplacement);
	BoundedStreamReader invalidReplacementReader(invalidReplacement);
	MemoryStream committedScope;
	CellRecovery::ScopeResult{10, CellRecovery::Scope::CONFIRMED_EXIT, 7, 230, 8005, 9, true, 231}.write(committedScope);
	BoundedStreamReader committedScopeReader(committedScope);
	CellRecovery::ScopeResult committedResult;
	MemoryStream targetExit;
	CellRecovery::ScopeResult{10, CellRecovery::Scope::CONFIRMED_EXIT, 7, 230, 0, 0, false, 0, true}.write(targetExit);
	BoundedStreamReader targetExitReader(targetExit);
	CellRecovery::ScopeResult targetExitResult;
	MemoryStream closingScope;
	closingScope << COMPONENT_ID(8002) << uint64(19) << uint16(2);
	CellRecovery::ScopeResult{10, CellRecovery::Scope::CLOSING}.write(closingScope);
	CellRecovery::ScopeResult{11, CellRecovery::Scope::REMOVED}.write(closingScope);
	BoundedStreamReader closingReader(closingScope);
	CellRecovery::Reply closingReply;
	const CellHandoff::Route route{8001, 8002, 2, 101, 102, 10, 7, 123, 231};
	auto staleRoute = route;
	--staleRoute.layoutVersion;
	auto replacementProcess = route;
	++replacementProcess.targetProcess;
	MemoryStream handoff;
	route.write(handoff);
	BoundedStreamReader handoffReader(handoff);
	CellHandoff::Route restoredRoute;
	CellRecovery::ScopeResult missingProcessResult;
	if (!check(reply.read(scopedExitReader) && reply.scopes.front().layoutVersion == 7 &&
		reply.scopes.front().sourceProcess == 230 &&
		reply.scopes.front().replacement == 8005 && reply.scopes.front().replacementVersion == 9,
		"versioned_cell_exit_with_ready_replacement") ||
		!check(!reply.read(invalidExitReader), "reject_unversioned_cell_exit") ||
		!check(!missingProcessResult.read(missingProcessReader), "reject_cell_exit_without_source_process") ||
		!check(!reply.read(invalidReplacementReader), "reject_nonadvancing_replacement_version") ||
		!check(committedResult.read(committedScopeReader) && committedScopeReader.empty() &&
			committedResult.committed && committedResult.replacementProcess == 231 &&
			committedResult.replacementVersion == 9, "committed_recovery_scope") ||
		!check(targetExitResult.read(targetExitReader) && targetExitReader.empty() &&
			targetExitResult.replacementExited && !targetExitResult.replacement, "confirmed_replacement_exit") ||
		!check(closingReply.read(closingReader) && closingReply.scopes[0].scope == CellRecovery::Scope::CLOSING &&
			closingReply.scopes[1].scope == CellRecovery::Scope::REMOVED, "closing_scope_is_not_removed") ||
		!check(restoredRoute.read(handoffReader) && handoffReader.empty() && restoredRoute.hasProcesses() &&
			restoredRoute == route, "versioned_cell_handoff") ||
		!check(!route.sameAttempt(replacementProcess), "reject_handoff_from_replacement_process") ||
		!check(!route.sameAttempt(staleRoute), "reject_stale_handoff_layout"))
		return 1;

	MemoryStream dispatchStream;
	TeleportStatus::Dispatch{8002, 10, 4, 231, 123}.write(dispatchStream);
	BoundedStreamReader dispatchReader(dispatchStream);
	TeleportStatus::Dispatch dispatch;
	MemoryStream incompleteDispatch;
	incompleteDispatch << COMPONENT_ID(8002) << SPACE_ID(10) << uint64(4);
	BoundedStreamReader incompleteDispatchReader(incompleteDispatch);
	MemoryStream unknownProcess;
	TeleportStatus::Dispatch{8002, 10, 4, 0, 123}.write(unknownProcess);
	BoundedStreamReader unknownProcessReader(unknownProcess);
	MemoryStream unknownSource;
	TeleportStatus::Dispatch{8002, 10, 4, 231, 0}.write(unknownSource);
	BoundedStreamReader unknownSourceReader(unknownSource);
	if (!check(dispatch.read(dispatchReader) && dispatchReader.empty() && dispatch.target == 8002 &&
		dispatch.origin == 10 && dispatch.epoch == 4 && dispatch.targetProcess == 231 && dispatch.sourceProcess == 123,
		"teleport_dispatch_reservation") ||
		!check(!dispatch.read(incompleteDispatchReader), "reject_truncated_teleport_reservation") ||
		!check(!dispatch.read(unknownProcessReader), "reject_teleport_reservation_without_target_process") ||
		!check(!dispatch.read(unknownSourceReader), "reject_teleport_reservation_without_source_process"))
		return 1;

	TeleportStatus::SourceExit scopeFirst;
	scopeFirst.legacySpace = true;
	TeleportStatus::SourceExit exitFirst;
	exitFirst.confirmed = true;
	if (!check(!scopeFirst.canRecoverLegacy() && !exitFirst.canRecoverLegacy(), "source_exit_requires_both_evidence"))
		return 1;
	scopeFirst.confirmed = true;
	exitFirst.legacySpace = true;
	if (!check(scopeFirst.canRecoverLegacy() && exitFirst.canRecoverLegacy(), "source_exit_evidence_can_arrive_out_of_order"))
		return 1;

	MemoryStream notInstalled;
	TeleportStatus::Prepared{8001, 8002, 4, TeleportStatus::NOT_INSTALLED, 0, 231}.write(notInstalled);
	BoundedStreamReader notInstalledReader(notInstalled);
	MemoryStream notInstalledWithoutProcess;
	TeleportStatus::Prepared{8001, 8002, 4, TeleportStatus::NOT_INSTALLED}.write(notInstalledWithoutProcess);
	BoundedStreamReader notInstalledMissingProcess(notInstalledWithoutProcess);
	BoundedStreamReader legacyNotInstalled(notInstalledWithoutProcess);
	TeleportStatus::Prepared absent;
	if (!check(absent.read(notInstalledReader, true) && absent.process == 231 &&
		!absent.read(notInstalledMissingProcess, true) && absent.read(legacyNotInstalled, false),
		"partitioned_teleport_not_installed_requires_process"))
		return 1;

	MemoryStream completionStream, legacyCompletion;
	TeleportStatus::Completion{12, 8001, 8002, 4, 1, 123}.write(completionStream, true);
	TeleportStatus::Completion{12, 8001, 8002, 4, 0}.write(legacyCompletion, false);
	BoundedStreamReader completionReader(completionStream);
	BoundedStreamReader legacyCompletionReader(legacyCompletion);
	BoundedStreamReader missingCompletionProcess(legacyCompletion);
	TeleportStatus::Completion completion;
	if (!check(completion.read(completionReader, true) && completion.matchesReceiver(8001, 123, true) &&
		!completion.matchesReceiver(8001, 124, true) && !completion.matchesReceiver(8002, 123, true),
		"teleport_rollback_requires_original_source_process") ||
		!check(!completion.read(missingCompletionProcess, true) && completion.read(legacyCompletionReader, false) &&
			completion.matchesReceiver(8002, 0, false), "legacy_teleport_completion_format"))
		return 1;
	MemoryStream releaseStream, activateStream;
	TeleportStatus::Completion{12, 8001, 8002, 4, TeleportStatus::RELEASE_SOURCE, 123}.write(releaseStream, true);
	TeleportStatus::Completion{12, 8001, 8002, 4, TeleportStatus::FINISH_TARGET, 231}.write(activateStream, true);
	BoundedStreamReader releaseReader(releaseStream), activateReader(activateStream);
	if (!check(completion.read(releaseReader, true) && completion.matchesReceiver(8001, 123, true) &&
			!completion.matchesReceiver(8002, 123, true), "teleport_release_only_reaches_source_process") ||
		!check(completion.read(activateReader, true) && completion.matchesReceiver(8002, 231, true) &&
			!completion.matchesReceiver(8002, 230, true) && !completion.matchesReceiver(8001, 231, true),
			"teleport_activation_only_reaches_destination_process"))
		return 1;

	using PrepareAction = TeleportStatus::PrepareAction;
	const auto readPrepare = [](PrepareAction action, uint64 targetProcess, uint64 sourceProcess, bool partitioning)
	{
		MemoryStream stream;
		TeleportStatus::PrepareRequest{12, 8001, 8002, 4, action, targetProcess, sourceProcess}.write(stream, partitioning);
		BoundedStreamReader reader(stream);
		TeleportStatus::PrepareRequest request;
		return request.read(reader, partitioning) && request.entity == 12 &&
			request.source == 8001 && request.target == 8002 && request.epoch == 4 &&
			request.action == action && request.targetProcess == targetProcess && request.sourceProcess == sourceProcess;
	};
	if (!check(readPrepare(PrepareAction::Validate, 0, 0, false), "legacy_teleport_prepare_format") ||
		!check(readPrepare(PrepareAction::CheckAfterSourceExit, 231, 130, true) &&
			!readPrepare(PrepareAction::CheckAfterSourceExit, 231, 0, true), "source_exit_check_requires_source_process") ||
		!check(readPrepare(PrepareAction::DiscardTarget, 231, 130, true) &&
			!readPrepare(PrepareAction::DiscardTarget, 0, 130, true), "target_discard_requires_target_process"))
		return 1;

	MemoryStream completedLocalTeleport;
	TeleportStatus::LocalRoute{10, 20, 32, 231}.write(completedLocalTeleport);
	BoundedStreamReader localReader(completedLocalTeleport);
	TeleportStatus::LocalRoute localRoute;
	MemoryStream readyWithoutSnapshot;
	TeleportStatus::Prepared{8001, 8002, 4, TeleportStatus::READY, 20}.write(readyWithoutSnapshot);
	BoundedStreamReader readyMissingSnapshot(readyWithoutSnapshot);
	MemoryStream readyWithSnapshot;
	TeleportStatus::Prepared{8001, 8002, 4, TeleportStatus::READY, 20}.write(readyWithSnapshot);
	readyWithSnapshot << uint64(231);
	const CellRecovery::BackupDigest targetDigest{1, 2, 3, 4, 5};
	CellRecovery::writeBackupDigest(readyWithSnapshot, targetDigest);
	readyWithSnapshot << uint8(1);
	BoundedStreamReader readyReader(readyWithSnapshot);
	MemoryStream rejected;
	TeleportStatus::Prepared{8001, 8002, 4, TeleportStatus::REJECTED, 0, 231}.write(rejected);
	BoundedStreamReader rejectedReader(rejected);
	MemoryStream rejectedWithoutProcess;
	TeleportStatus::Prepared{8001, 8002, 4, TeleportStatus::REJECTED}.write(rejectedWithoutProcess);
	BoundedStreamReader rejectedMissingProcess(rejectedWithoutProcess);
	BoundedStreamReader legacyRejection(rejectedWithoutProcess);
	TeleportStatus::Prepared ready;
	TeleportStatus::Prepared rejection;
	uint64 targetProcess = 0;
	CellRecovery::BackupDigest decodedTargetDigest{};
	const TeleportStatus::LocalReceipt applied{231, 32, true};
	const TeleportStatus::LocalReceipt failed{231, 32, false};
	if (!check(localRoute.read(localReader) && localRoute.origin == 10 && localRoute.space == 20 &&
			localRoute.sequence == 32 && localRoute.process == 231 &&
			localReader.empty(), "local_teleport_result_roundtrip") ||
		!check(applied.matches(localRoute) && applied.committed && !applied.isNew(localRoute) &&
			!applied.isNew({10, 20, 31, 231}) && applied.isNew({20, 10, 33, 231}) &&
			!applied.matches({10, 20, 32, 232}), "local_teleport_ack_retry_is_idempotent") ||
		!check(failed.matches(localRoute) && !failed.committed && !failed.isNew(localRoute),
			"local_teleport_replays_the_rejection_without_reapplying") ||
		!check(!ready.read(readyMissingSnapshot, true), "managed_teleport_ready_requires_snapshot") ||
		!check(ready.read(readyReader, true) && ready.space == 20 &&
			CellRecovery::readBackupSnapshotHeader(readyReader, targetProcess, decodedTargetDigest) &&
			targetProcess == 231 && decodedTargetDigest == targetDigest && readyReader.remaining() == 1,
			"managed_teleport_ready_binds_snapshot_to_destination") ||
		!check(rejection.read(rejectedReader, true) && rejection.process == 231 && rejectedReader.empty() &&
			!rejection.read(rejectedMissingProcess, true) && rejection.read(legacyRejection, false),
			"managed_teleport_rejection_identifies_target_process_after_reconnect"))
		return 1;

	CellRecovery::CellBackup backup;
	backup.bindRoute(8002, 19, 230, 10, 4);
	if (!check(backup.snapshotProcess(8002, 10, 4) == 0, "empty_backup_cannot_identify_disconnected_process"))
		return 1;
	backup.beginRequest(19, 31, 99);
	MemoryStream backupStream;
	backup.stamp().write(backupStream);
	BoundedStreamReader backupReader(backupStream);
	CellRecovery::BackupStamp backupReply;
	if (!check(backupReply.read(backupReader) && backupReader.empty(), "cell_backup_stamp_roundtrip") ||
		!check(backup.matches(8002, 19, backupReply), "current_cell_backup_reply") ||
		!check(!backup.matches(8001, 19, backupReply), "wrong_backup_cell") ||
		!check(!backup.matches(8002, 20, backupReply), "replaced_backup_connection") ||
		!check(!backup.matches(8002, 19, {10, 3, 31}), "prior_backup_generation") ||
		!check(!backup.matches(8002, 19, {20, 4, 31}), "wrong_backup_space") ||
		!check(!backup.matches(8002, 19, {10, 4, 30}), "prior_backup_request"))
		return 1;

	CellRecovery::BackupDigest digest{1, 2, 3, 4, 5}, recoveredDigest{};
	MemoryStream snapshot;
	snapshot << uint64(230);
	CellRecovery::writeBackupDigest(snapshot, digest);
	uint64 snapshotProcess = 0;
	BoundedStreamReader emptySnapshot(snapshot);
	if (!check(!CellRecovery::readBackupSnapshotHeader(emptySnapshot, snapshotProcess, recoveredDigest), "empty_route_snapshot"))
		return 1;
	snapshot << uint8(42);
	BoundedStreamReader populatedSnapshot(snapshot);
	if (!check(CellRecovery::readBackupSnapshotHeader(populatedSnapshot, snapshotProcess, recoveredDigest) &&
			snapshotProcess == 230 &&
			populatedSnapshot.remaining() == 1 && recoveredDigest == digest, "route_snapshot_wire_header"))
		return 1;

	backup.data = {42};
	backup.digest = digest;
	backup.bindRoute(8003, 20, 231, 10, 5);
	if (!check(backup.ownsSnapshot(8003, 231, 10, 5) && !backup.ownsSnapshot(8002, 230, 10, 4) &&
		!backup.matches(8002, 19, backupReply) && !backup.request && !backup.retryAt &&
		backup.hasSnapshotOn(20) && backup.digest == digest, "installed_backup_follows_new_route"))
		return 1;
	backup.beginRequest(20, 32, 99);
	if (!check(!backup.canRequest(20, 80) && backup.canRequest(21, 80) &&
		!backup.hasSnapshotOn(21), "new_session_requests_full_snapshot_without_waiting"))
		return 1;
	backup.beginRequest(21, 33, 100);
	if (!check(backup.snapshotProcess(8003, 10, 5) == 231 &&
		backup.snapshotProcess(8002, 10, 5) == 0 && backup.snapshotProcess(8003, 11, 5) == 0 &&
		backup.snapshotProcess(8003, 10, 4) == 0, "reconnect_can_identify_process_only_from_current_route_backup"))
		return 1;
	if (!check(backup.ownsSnapshot(8003, 231, 10, 5) && backup.data == std::vector<uint8>{42} &&
		!backup.ownsSnapshot(8003, 232, 10, 5) && !backup.ownsSnapshot(8003, 0, 10, 5) &&
		!backup.ownsSnapshot(8003, 231, 10, 4) && !backup.ownsSnapshot(8003, 231, 11, 5) &&
		backup.matches(8003, 21, {10, 5, 33}) && !backup.matches(8003, 20, {10, 5, 33}) &&
		!backup.matches(8003, 21, {10, 5, 32}), "installed_backup_survives_reconnect_until_full_reply"))
		return 1;

	MemoryStream creationStream;
	CellRecovery::CreationBackupStamp{23, 1}.write(creationStream);
	BoundedStreamReader creationReader(creationStream);
	CellRecovery::CreationBackupStamp creationRefresh;
	backup.pendingCreation = 23;
	if (!check(creationRefresh.read(creationReader) && creationReader.empty() &&
		creationRefresh.refresh == 1 && creationRefresh.sequence == 23, "initialized_snapshot_wire_stamp") ||
		!check(backup.awaitsCreationRefresh(8003, 20, 10, 5, creationRefresh.sequence) &&
			!backup.awaitsCreationRefresh(8003, 21, 10, 5, creationRefresh.sequence) &&
			!backup.awaitsCreationRefresh(8003, 20, 11, 5, creationRefresh.sequence) &&
			!backup.awaitsCreationRefresh(8003, 20, 10, 6, creationRefresh.sequence) &&
			!backup.awaitsCreationRefresh(8003, 20, 10, 5, 22), "initialized_snapshot_requires_original_creation_and_route"))
		return 1;
	backup.bindRoute(8003, 20, 231, 10, 6);
	if (!check(!backup.awaitsCreationRefresh(8003, 20, 10, 6, 23), "initialized_snapshot_is_not_rebound_with_route"))
		return 1;

	auto replacementLayout = layout;
	if (!check(!replacementLayout.replaceCellApp(8001, 8002), "replacement_cannot_share_a_space") ||
		!check(!replacementLayout.replaceCellApp(8999, 8005), "replacement_requires_original_cell") ||
		!check(replacementLayout.replaceCellApp(8001, 8005) && replacementLayout.validate() &&
			replacementLayout.owner == 8005 && replacementLayout.cellAt(9.f, 19.f)->cellID == 1 &&
			replacementLayout.cellAt(9.f, 19.f)->cellappID == 8005 &&
			replacementLayout.cellAt(9.f, 20.f)->cellappID == 8002 &&
			layout.owner == 8001, "replacement_preserves_boundaries_and_cell_ids"))
		return 1;
	auto staged = request;
	staged.operation = REPLACEMENT_PREPARE;
	staged.layout = replacementLayout;
	staged.version = request.version + 1;
	staged.replacedCellApp = 8001;
	staged.replacedLayoutVersion = request.version;
	MemoryStream prepareReplacement;
	staged.write(prepareReplacement);
	Packet receivedReplacement;
	const Replacement replacement{8001, 8005, 19, staged.version, 100};
	if (!check(receivedReplacement.read(prepareReplacement) && receivedReplacement.operation == REPLACEMENT_PREPARE &&
		receivedReplacement.layout.owner == 8005 && receivedReplacement.resources.data == staged.resources.data &&
		receivedReplacement.replacedCellApp == 8001 && receivedReplacement.replacedLayoutVersion == request.version,
		"replacement_carries_committed_resources") ||
		!check(replacement.matches(8005, 19, staged.version), "replacement_matches_attempt") ||
		!check(!replacement.matches(8005, 20, staged.version) &&
			!replacement.matches(8005, 19, request.version) && !replacement.matches(8001, 19, staged.version),
			"replacement_rejects_wrong_session_version_and_source"))
		return 1;

	Packet commitReplacement;
	commitReplacement.sender = request.sender;
	commitReplacement.operation = REPLACEMENT_COMMIT;
	commitReplacement.spaceID = request.spaceID;
	commitReplacement.version = staged.version;
	commitReplacement.revision = staged.revision;
	commitReplacement.replacedCellApp = staged.replacedCellApp;
	commitReplacement.replacedLayoutVersion = request.version;
	commitReplacement.replacementCellApp = 8005;
	MemoryStream commitMessage;
	commitReplacement.write(commitMessage);
	Packet decodedCommit;
	if (!check(decodedCommit.read(commitMessage) && decodedCommit.operation == REPLACEMENT_COMMIT &&
		decodedCommit.replacedLayoutVersion == request.version && decodedCommit.replacedCellApp == 8001 &&
		decodedCommit.replacementCellApp == 8005 && decodedCommit.version == staged.version,
		"replacement_commit_roundtrip"))
		return 1;
	commitMessage.clear(false);
	commitReplacement.replacementCellApp = commitReplacement.replacedCellApp;
	commitReplacement.write(commitMessage);
	if (!check(!decodedCommit.read(commitMessage), "replacement_commit_rejects_lost_target"))
		return 1;

	Transaction recovery;
	recovery.layout = three;
	recovery.version = 7;
	recovery.activated = true;
	recovery.suspended = true;
	recovery.advance(FAILED, 10);
	if (!check(recovery.canStartCellRecovery(10) && recovery.layout.removeFailedCell(8001),
		"first_confirmed_failure_can_shrink"))
		return 1;
	recovery.recordCommittedReplacement({8001, 7, 201, 0, 0, 0});
	recovery.version = 8;
	recovery.advance(COMMITTING, 11);
	if (!check(!recovery.canStartCellRecovery(11), "recovery_waits_while_commit_is_in_progress"))
		return 1;
	recovery.advance(FAILED, 12);
	if (!check(recovery.canStartCellRecovery(12) && recovery.needsRecoveryCommitReplay(),
		"interrupted_commit_can_recover_after_replaying_to_survivors"))
		return 1;
	recovery.advance(ACTIVE, 13);
	recovery.committedReplacement->published = true;
	recovery.advance(FAILED, 14);
	recovery.replacementRetryAt = 14;
	if (!check(!recovery.canStartCellRecovery(13) && recovery.canStartCellRecovery(14) &&
		!recovery.needsRecoveryCommitReplay() && recovery.layout.removeFailedCell(8002) &&
		recovery.layout.participants().size() == 1,
		"published_shrink_allows_second_recovery"))
		return 1;
	recovery.recordCommittedReplacement({8002, 8, 202, 0, 0, 0});
	if (!check(!recovery.committedRecoveryFor(8001) && recovery.recoverySource(8001).version == 7 &&
		recovery.recoverySource(8001).process == 201 && recovery.recoverySource(8002).process == 202 &&
		recovery.hasRecoverySource(8001) && recovery.hasRecoverySource(8002) &&
		!recovery.hasRecoverySource(8003) && recovery.recoverySource(8002).version == 8,
		"latest_recovery_preserves_both_process_exit_proofs"))
		return 1;

	Packet shrinkCheck = commitReplacement;
	shrinkCheck.operation = SHRINK_CHECKED;
	shrinkCheck.replacementProcess = 924;
	MemoryStream shrinkMessage;
	shrinkCheck.write(shrinkMessage);
	Packet decodedShrink;
	if (!check(decodedShrink.read(shrinkMessage) && decodedShrink.operation == SHRINK_CHECKED &&
		decodedShrink.replacedCellApp == 8001 && decodedShrink.replacementProcess == 924 &&
		!decodedShrink.replacementCellApp, "shrink_checks_identify_each_surviving_process"))
		return 1;
	shrinkCheck.operation = SHRINK_COMMIT;
	shrinkCheck.layout = shrinkOwner;
	shrinkMessage.clear(false);
	shrinkCheck.write(shrinkMessage);
	if (!check(decodedShrink.read(shrinkMessage) && decodedShrink.operation == SHRINK_COMMIT &&
		decodedShrink.layout.owner == shrinkOwner.owner &&
		decodedShrink.layout.cellAt(-20.f, 10.f)->cellappID == 8003,
		"shrink_commit_carries_authoritative_boundaries"))
		return 1;
	Packet secondShrink = shrinkCheck;
	secondShrink.version = 9;
	secondShrink.replacedCellApp = 8002;
	secondShrink.replacedLayoutVersion = 8;
	secondShrink.layout = recovery.layout;
	secondShrink.retiredRecoverySources.emplace(8001, recovery.recoverySource(8001).version);
	MemoryStream secondShrinkMessage;
	secondShrink.write(secondShrinkMessage);
	Packet decodedSecondShrink;
	if (!check(decodedSecondShrink.read(secondShrinkMessage) &&
		decodedSecondShrink.retiredRecoverySources == secondShrink.retiredRecoverySources,
		"new_shrink_authorizes_previous_source_for_replanned_backups"))
		return 1;
	secondShrinkMessage.clear(false);
	secondShrink.retiredRecoverySources.emplace(8003, secondShrink.replacedLayoutVersion);
	secondShrink.write(secondShrinkMessage);
	if (!check(!decodedSecondShrink.read(secondShrinkMessage), "recovery_sources_require_older_versions"))
		return 1;

	CellRecovery::ScopeResult shrinkScope{10, CellRecovery::Scope::CONFIRMED_EXIT, 7, 201, 0, 9, true};
	shrinkScope.shrink.emplace(CellRecovery::ShrinkPlan{shrinkOwner, {{8002, 924}, {8003, 925}}});
	MemoryStream shrinkReply;
	shrinkReply << COMPONENT_ID(8001) << uint64(19) << uint16(1);
	shrinkScope.write(shrinkReply);
	CellPeerRoute recoveryTarget;
	recoveryTarget.internalIP = 0x7f000001;
	recoveryTarget.internalPort = 20013;
	CellRecovery::Reply::writeTargetRoutes(shrinkReply, {{8003, recoveryTarget}});
	BoundedStreamReader shrinkReader(shrinkReply);
	if (!check(reply.read(shrinkReader) && reply.scopes.front().shrink &&
		reply.scopes.front().shrink->layout.cellAt(-20.f, 10.f)->cellappID == 8003 &&
		reply.scopes.front().shrink->processes.at(8003) == 925 && reply.targetRoutes.count(8003) == 1 &&
		reply.targetRoutes.at(8003).internalIP == recoveryTarget.internalIP &&
		reply.targetRoutes.at(8003).internalPort == recoveryTarget.internalPort,
		"committed_shrink_routes_backups_by_position_to_bound_processes"))
		return 1;
	shrinkReply.clear(false);
	shrinkReply << COMPONENT_ID(8001) << uint64(19) << uint16(1);
	shrinkScope.write(shrinkReply);
	CellRecovery::Reply::writeTargetRoutes(shrinkReply, {{8001, recoveryTarget}});
	BoundedStreamReader unrelatedRoute(shrinkReply);
	if (!check(!reply.read(unrelatedRoute), "reject_address_outside_recovery_plan"))
		return 1;
	shrinkReply.clear(false);
	shrinkReply << COMPONENT_ID(8002) << uint64(19) << uint16(1);
	shrinkScope.write(shrinkReply);
	BoundedStreamReader lostInShrink(shrinkReply);
	if (!check(!reply.read(lostInShrink), "reject_shrink_plan_with_old_cellapp"))
		return 1;

	const CellRecovery::StageKey key{8001, 10, 7, 9, 123};
	MemoryStream stageMessage;
	key.write(stageMessage);
	BoundedStreamReader stageReader(stageMessage);
	CellRecovery::StageKey decodedStageKey;
	CellRecovery::StagedBackups backups;
	if (!check(decodedStageKey.read(stageReader) && stageReader.empty() && decodedStageKey.lost == 8001 &&
		decodedStageKey.space == 10 && decodedStageKey.originalVersion == 7 &&
		decodedStageKey.replacementVersion == 9 && decodedStageKey.entity == 123,
		"stage_key_roundtrip") ||
		!check(backups.stage(key, 7001, 2, "backup") && backups.stage(key, 7001, 2, "backup") &&
			backups.size() == 1, "duplicate_stage_is_idempotent") ||
		!check(!backups.stage(key, 7002, 2, "backup") && !backups.stage(key, 7001, 2, "altered") &&
			backups.size() == 1, "different_stage_cannot_replace_existing_backup"))
		return 1;
	backups.erase(10, 8);
	if (!check(backups.size() == 1, "stale_cancellation_keeps_stage"))
		return 1;
	backups.erase(10, 9);
	if (!check(backups.size() == 0, "cancellation_releases_stage"))
		return 1;

	std::printf("SPACE_LAYOUT_TEST_PASS checks=%u\n", checks);
	return 0;
}
