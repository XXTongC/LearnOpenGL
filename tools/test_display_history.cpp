// M9 (09 C, T18) - application/RuntimeDisplayHistory.{h,cpp} unit tests.
// Pure CPU: no GL, no scene, no window, no engine link. Only
// engine/frame/FrameExchange.cpp, application/RuntimeDisplayHistory.cpp and
// the header-only editor/frame contract types are compiled in.
//
// Build + run (from the repository root):
//   C:\msys64\mingw64\bin\g++.exe -std=c++20 -O2 -Wall -Wextra -pthread -I. -Ithird_party ^
//       engine/frame/FrameExchange.cpp application/RuntimeDisplayHistory.cpp ^
//       tools/test_display_history.cpp -o audit\run\m9\test_display_history.exe
//   audit\run\m9\test_display_history.exe
// or: powershell -NoProfile -ExecutionPolicy Bypass -File tools\test_display_history.ps1
//
// Coverage (task-75 item 2):
//   empty state           : no delivered frame, no records, zero stats, zero-id
//                           query results.
//   addPending            : zero frame id / duplicate ticket / duplicate frame
//                           id -> "invalid-ticket"; invalid frame or frame id
//                           mismatch -> "invalid-record"; strict pending limit
//                           "pending-full"; error pointer optional.
//   pin rules             : zero gesture -> Invalid; no Swapped delivery ->
//                           NoDeliveredFrame (even for a pending or Captured-only
//                           frame); wrong frame id -> Invalid; duplicate pin ->
//                           AlreadyPinned; pinned vs rejected counters.
//   Swapped only advances : Captured / SkippedSurface / Cancelled / Failed
//                           retire the pending record and never become
//                           lastDelivered; only Swapped sets lastDelivered,
//                           lastDeliveredFrameId and hasDelivered.
//   receipts              : four-field ticket match (frame / scene / surface /
//                           publication seq); late, duplicate, unknown and
//                           retired-ticket receipts are rejected and never move
//                           lastDelivered; receipt of a still-pending ticket is
//                           accepted by ticket, not by receipt order.
//   old lastDelivered     : replaced by a new Swapped frame and evicted when it
//                           is neither pending nor pinned; stays when pinned.
//   four-record limit     : 2 pending + delivered + pinned; 5th add hits
//                           pending-full; a stale (cancelled-pin) record is
//                           evicted first to make room; maxRecords never > 4;
//                           CancelledOldest when a new gesture replaces an old
//                           pin; release evicts a pinned old record, cancelAll
//                           drops pins and evicts then-non-pending/non-last
//                           records, returns the cancelled count.
//   queries               : lastDelivered / findRecord / isPending / counts /
//                           gestureRecord / gesturePinned / pinnedCount /
//                           lastDeliveredFrameId / reset.
//   validatePickRecord    : every gate field in contract order (frame-only and
//                           world-only mismatches for documentGeneration and
//                           projectionVersion), status + reason each, precedence
//                           between multiple failures, empty candidates still Ok.
//   stats                 : added / delivered / retiredNonSwapped / pinned /
//                           released / cancelledGestures / evicted / rejected /
//                           pinnedHits / rejectedPins / maxRecords.
//
// Output: "DisplayHistory test: checks=N passed=yes" (exit 0) or
// "... passed=no" (exit 1). No threads: DisplayHistory is GT-private state.

#include "application/RuntimeDisplayHistory.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <utility>
#include <vector>

using namespace GL_RUNTIME;
using namespace GL_FRAME;
using namespace GL_EDITOR;

namespace
{
	int g_checks = 0;
	int g_failures = 0;
	const char* g_test = "";

	void beginTest(const char* name)
	{
		g_test = name;
	}

	void checkImpl(bool ok, const char* expr, int line)
	{
		++g_checks;
		if (!ok)
		{
			++g_failures;
			std::printf("FAIL [%s] %s (line %d)\n", g_test, expr, line);
		}
	}

#define CHECK(expr) checkImpl(static_cast<bool>(expr), #expr, __LINE__)

	constexpr Id kSceneEpoch = 2;
	constexpr Id kSurfaceEpoch = 4;
	constexpr Id kDocGen = 3;
	constexpr Id kStateRev = 7;
	constexpr Id kOpSerial = 5;
	constexpr Id kProjVer = 11;

	Ticket makeTicket(Id frameId, Id publicationSeq = 0, Id sceneEpoch = kSceneEpoch, Id surfaceEpoch = kSurfaceEpoch)
	{
		Ticket ticket{};
		ticket.frameId = frameId;
		ticket.sceneEpoch = sceneEpoch;
		ticket.surfaceEpoch = surfaceEpoch;
		ticket.publicationSeq = publicationSeq;
		return ticket;
	}

	PickFrame makePickFrame(Id frameId, Id publicationSeq = 0)
	{
		PickFrame frame{};
		frame.valid = true;
		frame.frameId = frameId;
		frame.documentGeneration = kDocGen;
		frame.contentWidth = 640;
		frame.contentHeight = 360;
		frame.dpiScale = 1.0f;
		frame.contentRect = EditorRect{ 0.0, 0.0, 640.0, 360.0 };
		frame.projectionVersion = kProjVer;
		frame.sceneEpoch = kSceneEpoch;
		frame.surfaceEpoch = kSurfaceEpoch;
		frame.publicationSeq = publicationSeq;
		frame.stateRevision = kStateRev;
		frame.operationSerial = kOpSerial;
		return frame;
	}

	PickRecord makeRecord(Id frameId, Id publicationSeq = 0)
	{
		PickRecord record{};
		record.frame = makePickFrame(frameId, publicationSeq);
		record.world.documentGeneration = kDocGen;
		record.world.stateRevision = kStateRev;
		record.world.operationSerial = kOpSerial;
		record.world.projectionVersion = kProjVer;
		FrozenPickCandidate candidate{};
		candidate.key.domain = SelectionDomain::Scene;
		candidate.key.kind = SelectionTargetKind::Object;
		candidate.key.documentGeneration = kDocGen;
		candidate.key.nameSpace = "scene";
		candidate.key.docId = 100 + frameId;
		candidate.key.serialId = 100 + frameId;
		candidate.hostOrder = frameId;
		candidate.worldMatrix = glm::mat4(1.0f);
		candidate.localBoundsMin = glm::vec3(-0.1f, -0.1f, -0.1f);
		candidate.localBoundsMax = glm::vec3(0.1f, 0.1f, 0.1f);
		record.candidates.push_back(candidate);
		return record;
	}

	bool addRecord(DisplayHistory& history, Id frameId, Id publicationSeq = 0, std::string* error = nullptr)
	{
		return history.addPending(makeTicket(frameId, publicationSeq), makeRecord(frameId, publicationSeq), error);
	}

	FrameReceipt makeReceipt(const Ticket& ticket, FrameEnd end)
	{
		FrameReceipt receipt{};
		receipt.ticket = ticket;
		receipt.end = end;
		receipt.statusOk = (end == FrameEnd::Swapped || end == FrameEnd::Captured || end == FrameEnd::SkippedSurface);
		receipt.status = "test";
		receipt.world.documentGeneration = kDocGen;
		receipt.world.stateRevision = kStateRev;
		receipt.world.operationSerial = kOpSerial;
		receipt.world.projectionVersion = kProjVer;
		receipt.completedAtNs = 1000;
		return receipt;
	}

	bool deliverSwapped(DisplayHistory& history, Id frameId, Id publicationSeq = 0)
	{
		return history.deliver(makeReceipt(makeTicket(frameId, publicationSeq), FrameEnd::Swapped));
	}

	PickGateState makeGate()
	{
		PickGateState gate{};
		gate.documentGeneration = kDocGen;
		gate.stateRevision = kStateRev;
		gate.operationSerial = kOpSerial;
		gate.projectionVersion = kProjVer;
		gate.sceneEpoch = kSceneEpoch;
		gate.surfaceEpoch = kSurfaceEpoch;
		gate.firstSwapDelivered = true;
		gate.inputQuarantined = false;
		return gate;
	}

	void checkGate(const PickRecord& record, const PickGateState& gate, PickGateStatus status, const std::string& reason)
	{
		const PickGateResult result = validatePickRecord(record, gate);
		CHECK(result.status == status);
		CHECK(result.reason == reason);
	}

	// ---------------------------------------------------------------------
	void testEmptyState()
	{
		beginTest("empty-state");
		DisplayHistory history;
		CHECK(!history.hasDelivered());
		CHECK(history.lastDelivered() == nullptr);
		CHECK(history.findRecord(41) == nullptr);
		CHECK(!history.isPending(41));
		CHECK(history.recordCount() == 0);
		CHECK(history.pendingCount() == 0);
		CHECK(history.pinnedCount() == 0);
		CHECK(history.lastDeliveredFrameId() == 0);
		CHECK(history.gestureRecord(1) == nullptr);
		CHECK(!history.gesturePinned(1));
		CHECK(!history.gesturePinned(0));
		CHECK(history.gestureRecord(0) == nullptr);
		const DisplayHistory::Stats stats = history.stats();
		CHECK(stats.added == 0);
		CHECK(stats.delivered == 0);
		CHECK(stats.retiredNonSwapped == 0);
		CHECK(stats.pinned == 0);
		CHECK(stats.released == 0);
		CHECK(stats.cancelledGestures == 0);
		CHECK(stats.evicted == 0);
		CHECK(stats.rejected == 0);
		CHECK(stats.pinnedHits == 0);
		CHECK(stats.rejectedPins == 0);
		CHECK(stats.maxRecords == 0);
		CHECK(!history.releaseGesture(1));
		CHECK(!history.releaseGesture(0));
	}

	// ---------------------------------------------------------------------
	void testAddPendingValidation()
	{
		beginTest("add-pending-validation");
		DisplayHistory history;
		std::string error = "stale";

		// frameId == 0
		CHECK(!history.addPending(Ticket{}, makeRecord(0), &error));
		CHECK(error == "invalid-ticket");
		CHECK(history.recordCount() == 0);
		CHECK(history.stats().added == 0);

		// invalid record frame
		{
			PickRecord record = makeRecord(41);
			record.frame.valid = false;
			std::string why;
			CHECK(!history.addPending(makeTicket(41), record, &why));
			CHECK(why == "invalid-record");
		}
		// record.frame.frameId != ticket.frameId
		{
			std::string why;
			CHECK(!history.addPending(makeTicket(41), makeRecord(42), &why));
			CHECK(why == "invalid-record");
		}
		// ticket frameId 0 with an invalid record: ticket validation comes first.
		{
			PickRecord record = makeRecord(41);
			record.frame.valid = false;
			std::string why;
			CHECK(!history.addPending(makeTicket(0), record, &why));
			CHECK(why == "invalid-ticket");
		}
		CHECK(history.recordCount() == 0);
		CHECK(history.stats().added == 0);

		// Valid add, error cleared, error pointer optional.
		error = "stale";
		CHECK(history.addPending(makeTicket(41), makeRecord(41), &error));
		CHECK(error.empty());
		CHECK(history.recordCount() == 1);
		CHECK(history.pendingCount() == 1);
		CHECK(history.isPending(41));
		CHECK(history.stats().added == 1);
		CHECK(history.stats().maxRecords == 1);
		CHECK(history.findRecord(41) != nullptr);
		CHECK(history.findRecord(41)->frame.frameId == 41);

		// Duplicate ticket (all four fields equal).
		{
			std::string why;
			CHECK(!history.addPending(makeTicket(41), makeRecord(41), &why));
			CHECK(why == "invalid-ticket");
		}
		// Duplicate frame id with different ticket fields.
		{
			std::string why;
			CHECK(!history.addPending(makeTicket(41, 9, 3, 5), makeRecord(41, 9), &why));
			CHECK(why == "invalid-ticket");
		}
		CHECK(history.recordCount() == 1);
		CHECK(history.stats().added == 1);

		// Second pending is accepted; a third is pending-full.
		CHECK(history.addPending(makeTicket(42, 1), makeRecord(42, 1)));
		CHECK(history.pendingCount() == 2);
		CHECK(history.recordCount() == 2);
		{
			std::string why;
			CHECK(!history.addPending(makeTicket(43, 2), makeRecord(43, 2), &why));
			CHECK(why == "pending-full");
		}
		CHECK(history.recordCount() == 2);
		CHECK(history.pendingCount() == 2);
		CHECK(history.stats().added == 2);
		CHECK(history.stats().maxRecords == 2);
		CHECK(history.findRecord(43) == nullptr);
	}

	// ---------------------------------------------------------------------
	void testPinBeforeDelivery()
	{
		beginTest("pin-before-delivery");
		DisplayHistory history;
		CHECK(history.pinGesture(1, 41) == PickPinResult::NoDeliveredFrame);
		CHECK(history.stats().rejectedPins == 1);
		CHECK(history.stats().pinned == 0);
		CHECK(history.gestureRecord(1) == nullptr);

		// A pending frame and a Captured (non-Swapped) receipt do not make a
		// frame deliverable.
		CHECK(addRecord(history, 41));
		CHECK(history.pinGesture(1, 41) == PickPinResult::NoDeliveredFrame);
		CHECK(history.deliver(makeReceipt(makeTicket(41), FrameEnd::Captured)));
		CHECK(!history.hasDelivered());
		CHECK(history.pinGesture(1, 41) == PickPinResult::NoDeliveredFrame);
		CHECK(history.gestureRecord(1) == nullptr);
		CHECK(history.pinnedCount() == 0);
		CHECK(history.stats().rejectedPins == 3);
		CHECK(history.stats().pinned == 0);

		// Gesture id 0 is invalid even after a Swapped delivery.
		CHECK(addRecord(history, 42));
		CHECK(deliverSwapped(history, 42));
		CHECK(history.pinGesture(0, 42) == PickPinResult::Invalid);
		CHECK(history.pinnedCount() == 0);
		CHECK(history.stats().rejectedPins == 4);
		CHECK(history.gestureRecord(0) == nullptr);
	}

	// ---------------------------------------------------------------------
	void testNonSwappedReceiptsRetirePending()
	{
		beginTest("non-swapped-retire");
		DisplayHistory history;
		CHECK(addRecord(history, 41));
		CHECK(history.deliver(makeReceipt(makeTicket(41), FrameEnd::Captured)));
		CHECK(!history.isPending(41));
		CHECK(history.findRecord(41) == nullptr);
		CHECK(!history.hasDelivered());
		CHECK(history.lastDelivered() == nullptr);
		CHECK(history.lastDeliveredFrameId() == 0);
		CHECK(history.recordCount() == 0);
		CHECK(history.stats().retiredNonSwapped == 1);
		CHECK(history.stats().delivered == 0);
		CHECK(history.stats().evicted == 0);

		// SkippedSurface, Cancelled and Failed all retire the pending record.
		CHECK(addRecord(history, 42));
		CHECK(history.deliver(makeReceipt(makeTicket(42), FrameEnd::SkippedSurface)));
		CHECK(history.findRecord(42) == nullptr && !history.hasDelivered());
		CHECK(addRecord(history, 43));
		CHECK(history.deliver(makeReceipt(makeTicket(43), FrameEnd::Cancelled)));
		CHECK(history.findRecord(43) == nullptr && !history.hasDelivered());
		CHECK(addRecord(history, 44));
		CHECK(history.deliver(makeReceipt(makeTicket(44), FrameEnd::Failed)));
		CHECK(history.findRecord(44) == nullptr && !history.hasDelivered());
		CHECK(history.recordCount() == 0);
		CHECK(history.stats().retiredNonSwapped == 4);
		CHECK(history.stats().delivered == 0);
		CHECK(history.pinGesture(1, 44) == PickPinResult::NoDeliveredFrame);

		// The same non-Swapped receipt again is rejected (record already gone).
		CHECK(!history.deliver(makeReceipt(makeTicket(44), FrameEnd::Failed)));
		CHECK(history.stats().rejected == 1);
	}

	// ---------------------------------------------------------------------
	void testOnlySwappedAdvancesDelivery()
	{
		beginTest("only-swapped-advances");
		DisplayHistory history;
		CHECK(addRecord(history, 41, 0));
		CHECK(!history.hasDelivered());
		CHECK(history.deliver(makeReceipt(makeTicket(41, 0), FrameEnd::Swapped)));
		CHECK(history.hasDelivered());
		CHECK(history.lastDelivered() != nullptr);
		CHECK(history.lastDeliveredFrameId() == 41);
		CHECK(history.lastDelivered()->frame.frameId == 41);
		CHECK(history.lastDelivered()->frame.documentGeneration == kDocGen);
		CHECK(history.lastDelivered()->world.stateRevision == kStateRev);
		CHECK(history.lastDelivered()->candidates.size() == 1);
		CHECK(history.lastDelivered()->candidates[0].key.docId == 141);
		CHECK(!history.isPending(41));
		CHECK(history.findRecord(41) == history.lastDelivered());
		CHECK(history.pendingCount() == 0);
		CHECK(history.recordCount() == 1);
		CHECK(history.stats().delivered == 1);
		CHECK(history.stats().added == 1);
		CHECK(history.stats().retiredNonSwapped == 0);

		// A newer Swapped frame replaces lastDelivered; the old frame was not
		// pending and not pinned, so it is evicted.
		CHECK(addRecord(history, 42, 1));
		CHECK(history.deliver(makeReceipt(makeTicket(42, 1), FrameEnd::Swapped)));
		CHECK(history.lastDeliveredFrameId() == 42);
		CHECK(history.lastDelivered()->frame.frameId == 42);
		CHECK(history.findRecord(41) == nullptr);
		CHECK(history.lastDelivered()->frame.frameId != 41);
		CHECK(history.recordCount() == 1);
		CHECK(history.stats().delivered == 2);
		CHECK(history.stats().evicted == 1);

		// A non-Swapped receipt between two Swapped ones never advances
		// lastDelivered.
		CHECK(addRecord(history, 43, 2));
		CHECK(history.deliver(makeReceipt(makeTicket(43, 2), FrameEnd::Captured)));
		CHECK(history.lastDeliveredFrameId() == 42);
		CHECK(history.stats().delivered == 2);
		CHECK(history.stats().retiredNonSwapped == 1);
		CHECK(history.recordCount() == 1);
	}

	// ---------------------------------------------------------------------
	void testReceiptsMatchedByTicket()
	{
		beginTest("receipt-ticket-match");
		DisplayHistory history;
		CHECK(addRecord(history, 41, 0));
		CHECK(addRecord(history, 42, 1));

		// Receipt of a not-yet-added ticket (wrong frame id).
		CHECK(!history.deliver(makeReceipt(makeTicket(99, 2), FrameEnd::Swapped)));
		CHECK(history.stats().rejected == 1);
		CHECK(!history.hasDelivered());

		// Same frame id but any one of the other ticket fields differs.
		CHECK(!history.deliver(makeReceipt(makeTicket(41, 5), FrameEnd::Swapped)));
		CHECK(!history.deliver(makeReceipt(makeTicket(41, 0, 9, kSurfaceEpoch), FrameEnd::Swapped)));
		CHECK(!history.deliver(makeReceipt(makeTicket(41, 0, kSceneEpoch, 9), FrameEnd::Swapped)));
		CHECK(history.stats().rejected == 4);
		CHECK(history.isPending(41));
		CHECK(history.isPending(42));
		CHECK(!history.hasDelivered());
		CHECK(history.lastDeliveredFrameId() == 0);

		// A non-Swapped receipt with a wrong publication seq is also rejected
		// and does not retire the pending record.
		CHECK(!history.deliver(makeReceipt(makeTicket(41, 7), FrameEnd::Cancelled)));
		CHECK(history.isPending(41));
		CHECK(history.stats().rejected == 5);
		CHECK(history.stats().retiredNonSwapped == 0);

		// Receipts are matched by ticket, not by arrival order: the newer
		// pending ticket may complete first.
		CHECK(history.deliver(makeReceipt(makeTicket(42, 1), FrameEnd::Swapped)));
		CHECK(history.lastDeliveredFrameId() == 42);
		CHECK(history.isPending(41));
		CHECK(history.recordCount() == 2);

		// The older pending ticket then advances lastDelivered too; 42 was not
		// pending and not pinned, so it is evicted.
		CHECK(history.deliver(makeReceipt(makeTicket(41, 0), FrameEnd::Swapped)));
		CHECK(history.lastDeliveredFrameId() == 41);
		CHECK(history.findRecord(42) == nullptr);
		CHECK(history.findRecord(41) == history.lastDelivered());
		CHECK(history.recordCount() == 1);
		CHECK(history.stats().delivered == 2);
		CHECK(history.stats().evicted == 1);

		// A duplicate (late) Swapped receipt for the already delivered 42 is
		// rejected and leaves lastDelivered at 41.
		CHECK(!history.deliver(makeReceipt(makeTicket(42, 1), FrameEnd::Swapped)));
		CHECK(history.lastDeliveredFrameId() == 41);
		CHECK(history.stats().rejected == 6);
		CHECK(history.stats().delivered == 2);

		// A duplicate Swapped receipt for the current lastDelivered is rejected.
		CHECK(!history.deliver(makeReceipt(makeTicket(41, 0), FrameEnd::Swapped)));
		CHECK(history.lastDeliveredFrameId() == 41);
		CHECK(history.stats().rejected == 7);

		// A late receipt for a retired (non-Swapped) pending record is rejected.
		CHECK(addRecord(history, 43, 2));
		CHECK(history.deliver(makeReceipt(makeTicket(43, 2), FrameEnd::Failed)));
		CHECK(!history.deliver(makeReceipt(makeTicket(43, 2), FrameEnd::Swapped)));
		CHECK(history.lastDeliveredFrameId() == 41);
		CHECK(history.findRecord(43) == nullptr);
		CHECK(history.stats().rejected == 8);
		CHECK(history.stats().retiredNonSwapped == 1);
	}

	// ---------------------------------------------------------------------
	void testPinRulesAndPinnedOldRecord()
	{
		beginTest("pin-rules");
		DisplayHistory history;
		CHECK(addRecord(history, 41, 0));
		CHECK(deliverSwapped(history, 41, 0));

		// Wrong frame id: Invalid, no pin.
		CHECK(history.pinGesture(1, 42) == PickPinResult::Invalid);
		CHECK(history.gestureRecord(1) == nullptr);
		CHECK(!history.gesturePinned(1));
		CHECK(history.pinnedCount() == 0);
		CHECK(history.stats().rejectedPins == 1);
		CHECK(history.stats().pinned == 0);

		// Correct pin.
		CHECK(history.pinGesture(1, 41) == PickPinResult::Pinned);
		CHECK(history.gesturePinned(1));
		CHECK(history.gestureRecord(1) == history.lastDelivered());
		CHECK(history.gestureRecord(1)->frame.frameId == 41);
		CHECK(history.pinnedCount() == 1);
		CHECK(history.stats().pinned == 1);

		// Duplicate pin by the same gesture.
		CHECK(history.pinGesture(1, 41) == PickPinResult::AlreadyPinned);
		CHECK(history.stats().pinnedHits == 1);
		CHECK(history.stats().rejectedPins == 1);
		CHECK(history.stats().pinned == 1);
		CHECK(history.pinnedCount() == 1);
		CHECK(history.gestureRecord(1) == history.lastDelivered());

		// A newer Swapped frame becomes lastDelivered while 41 stays pinned.
		CHECK(addRecord(history, 42, 1));
		CHECK(deliverSwapped(history, 42, 1));
		CHECK(history.lastDeliveredFrameId() == 42);
		CHECK(history.gesturePinned(1));
		CHECK(history.gestureRecord(1) != nullptr);
		CHECK(history.gestureRecord(1)->frame.frameId == 41);
		CHECK(history.gestureRecord(1) != history.lastDelivered());
		CHECK(history.findRecord(41) != nullptr);
		CHECK(history.recordCount() == 2);
		CHECK(history.stats().evicted == 0);
		CHECK(history.pinGesture(1, 42) == PickPinResult::AlreadyPinned);
		CHECK(history.gestureRecord(1)->frame.frameId == 41);

		// Pinning a new gesture on 42 cancels the older pin: CancelledOldest.
		CHECK(history.pinGesture(2, 42) == PickPinResult::CancelledOldest);
		CHECK(history.gesturePinned(2));
		CHECK(!history.gesturePinned(1));
		CHECK(history.gestureRecord(1) == nullptr);
		CHECK(history.gestureRecord(2) == history.lastDelivered());
		CHECK(history.stats().pinned == 2);
		CHECK(history.stats().cancelledGestures == 1);
		CHECK(history.pinnedCount() == 1);
		CHECK(history.findRecord(41) != nullptr); // not evicted by the cancel itself
		CHECK(history.recordCount() == 2);

		// Releasing the pin on the current lastDelivered frame keeps it.
		CHECK(history.releaseGesture(2));
		CHECK(!history.gesturePinned(2));
		CHECK(history.gestureRecord(2) == nullptr);
		CHECK(history.stats().released == 1);
		CHECK(history.stats().evicted == 0);
		CHECK(history.findRecord(42) == history.lastDelivered());
		CHECK(history.recordCount() == 2);
		CHECK(!history.releaseGesture(2)); // already released
		CHECK(history.stats().released == 1);

		// Pin the old 41 (not lastDelivered) through a fresh history state:
		// a pin can only target lastDelivered, so make 41 the last delivered
		// again in a separate history.
		{
			DisplayHistory second;
			CHECK(addRecord(second, 41, 0));
			CHECK(deliverSwapped(second, 41, 0));
			CHECK(second.pinGesture(1, 41) == PickPinResult::Pinned);
			CHECK(addRecord(second, 42, 1));
			CHECK(deliverSwapped(second, 42, 1));
			CHECK(second.recordCount() == 2);
			CHECK(second.findRecord(41) != nullptr);
			// Releasing the pin on the old non-lastDelivered record evicts it.
			CHECK(second.releaseGesture(1));
			CHECK(second.findRecord(41) == nullptr);
			CHECK(second.recordCount() == 1);
			CHECK(second.lastDeliveredFrameId() == 42);
			CHECK(second.stats().released == 1);
			CHECK(second.stats().evicted == 1);
			CHECK(second.stats().cancelledGestures == 0);
			CHECK(second.stats().pinned == 1);
		}
	}

	// ---------------------------------------------------------------------
	// 2 pending + delivered + pinned, stale records, CancelledOldest and
	// eviction on the four-record limit.
	void testCapacityAndEviction()
	{
		beginTest("capacity-and-eviction");
		DisplayHistory history;
		std::string error;

		// 41 delivered and pinned.
		CHECK(addRecord(history, 41, 0));
		CHECK(deliverSwapped(history, 41, 0));
		CHECK(history.pinGesture(1, 41) == PickPinResult::Pinned);

		// 42, 43 pending; 42 delivers -> 42 lastDelivered, 41 pinned kept.
		CHECK(addRecord(history, 42, 1));
		CHECK(addRecord(history, 43, 2));
		CHECK(history.deliver(makeReceipt(makeTicket(42, 1), FrameEnd::Swapped)));
		CHECK(history.lastDeliveredFrameId() == 42);
		CHECK(history.findRecord(41) != nullptr);
		CHECK(history.pendingCount() == 1);
		CHECK(history.recordCount() == 3);
		CHECK(history.stats().evicted == 0);

		// 43 delivers: old lastDelivered 42 (not pinned, not pending) evicted.
		CHECK(history.deliver(makeReceipt(makeTicket(43, 2), FrameEnd::Swapped)));
		CHECK(history.lastDeliveredFrameId() == 43);
		CHECK(history.findRecord(42) == nullptr);
		CHECK(history.recordCount() == 2);
		CHECK(history.stats().evicted == 1);

		// Two more pending records: 41 pinned + 43 lastDelivered + 44 + 45 = 4.
		CHECK(addRecord(history, 44, 3));
		CHECK(addRecord(history, 45, 4));
		CHECK(history.recordCount() == 4);
		CHECK(history.pendingCount() == 2);
		CHECK(history.pinnedCount() == 1);
		CHECK(history.stats().maxRecords == 4);

		// A fifth record is rejected: both pending slots are in use.
		CHECK(!history.addPending(makeTicket(46, 5), makeRecord(46, 5), &error));
		CHECK(error == "pending-full");
		CHECK(history.recordCount() == 4);
		CHECK(history.stats().added == 5);

		// 44 delivers: 44 lastDelivered, old 43 evicted; 41 stays pinned.
		CHECK(history.deliver(makeReceipt(makeTicket(44, 3), FrameEnd::Swapped)));
		CHECK(history.lastDeliveredFrameId() == 44);
		CHECK(history.findRecord(43) == nullptr);
		CHECK(history.recordCount() == 3);
		CHECK(history.gesturePinned(1));

		// Pinning a new gesture on 44 cancels the older pin: CancelledOldest.
		// 41 is now a stale record (delivered, not lastDelivered, not pinned).
		CHECK(history.pinGesture(2, 44) == PickPinResult::CancelledOldest);
		CHECK(history.stats().cancelledGestures == 1);
		CHECK(!history.gesturePinned(1));
		CHECK(history.gesturePinned(2));
		CHECK(history.findRecord(41) != nullptr);
		CHECK(history.recordCount() == 3);

		// 44 pinned + 45 pending, plus stale 41: adding 45's successor gives 4.
		CHECK(addRecord(history, 46, 5));
		CHECK(history.recordCount() == 4);
		CHECK(history.pendingCount() == 2); // 45 and 46

		// 45 delivers -> 45 lastDelivered, old 44 (pinned) kept.
		CHECK(deliverSwapped(history, 45, 4));
		CHECK(history.lastDeliveredFrameId() == 45);
		CHECK(history.findRecord(44) != nullptr); // pinned, kept
		CHECK(history.findRecord(41) != nullptr); // stale, kept
		CHECK(history.recordCount() == 4);

		// Now recordCount == 4 with one pending: the oldest non-pending,
		// non-lastDelivered record (stale 41) is evicted to make room.
		CHECK(addRecord(history, 47, 6));
		CHECK(history.findRecord(41) == nullptr);
		CHECK(history.findRecord(44) != nullptr);
		CHECK(history.findRecord(45) == history.lastDelivered());
		CHECK(history.recordCount() == 4);
		CHECK(history.pendingCount() == 2);
		CHECK(history.stats().evicted == 3); // 42, 43, 41
		CHECK(history.stats().cancelledGestures == 1);
		CHECK(history.stats().maxRecords == 4);

		// Adding another while two are pending still fails pending-full.
		CHECK(!history.addPending(makeTicket(48, 7), makeRecord(48, 7), &error));
		CHECK(error == "pending-full");

		// Draining the pending slots keeps the pinned 44 and delivered 45.
		CHECK(history.deliver(makeReceipt(makeTicket(46, 5), FrameEnd::Swapped)));
		CHECK(history.lastDeliveredFrameId() == 46);
		CHECK(history.findRecord(45) == nullptr); // old lastDelivered evicted
		CHECK(history.findRecord(44) != nullptr);
		CHECK(history.findRecord(46) == history.lastDelivered());
		CHECK(history.recordCount() == 3); // 44 pinned, 46 last, 47 pending

		// releaseGesture on pinned 44 (not last) evicts it.
		CHECK(history.releaseGesture(2));
		CHECK(history.findRecord(44) == nullptr);
		CHECK(history.recordCount() == 2);
		CHECK(history.stats().released == 1);
		CHECK(history.pinnedCount() == 0);
	}

	// ---------------------------------------------------------------------
	void testCancelAllGestures()
	{
		beginTest("cancel-all-gestures");
		DisplayHistory history;
		CHECK(addRecord(history, 41, 0));
		CHECK(deliverSwapped(history, 41, 0));
		CHECK(history.pinGesture(1, 41) == PickPinResult::Pinned);
		CHECK(addRecord(history, 42, 1));
		CHECK(deliverSwapped(history, 42, 1));
		// 41 is pinned and no longer lastDelivered; 42 lastDelivered.
		CHECK(history.recordCount() == 2);
		CHECK(history.stats().cancelledGestures == 0);

		CHECK(history.cancelAllGestures("document-swap") == 1);
		CHECK(history.stats().cancelledGestures == 1);
		CHECK(history.pinnedCount() == 0);
		CHECK(!history.gesturePinned(1));
		CHECK(history.gestureRecord(1) == nullptr);
		// The unpinned stale record is cleaned up; lastDelivered stays.
		CHECK(history.findRecord(41) == nullptr);
		CHECK(history.findRecord(42) == history.lastDelivered());
		CHECK(history.recordCount() == 1);
		CHECK(history.stats().evicted == 1);
		CHECK(history.stats().released == 0);

		// No pins: returns 0, changes nothing.
		CHECK(history.cancelAllGestures("noop") == 0);
		CHECK(history.stats().cancelledGestures == 1);
		CHECK(history.recordCount() == 1);

		// A pin on the current lastDelivered frame: cancel drops the pin but
		// keeps the record (it is still lastDelivered).
		CHECK(history.pinGesture(7, 42) == PickPinResult::Pinned);
		CHECK(history.cancelAllGestures("surface-lost") == 1);
		CHECK(history.stats().cancelledGestures == 2);
		CHECK(history.pinnedCount() == 0);
		CHECK(history.gestureRecord(7) == nullptr);
		CHECK(history.findRecord(42) == history.lastDelivered());
		CHECK(history.recordCount() == 1);
		CHECK(history.stats().evicted == 1);

		// Pending records are not touched by cancelAllGestures.
		CHECK(addRecord(history, 43, 2));
		CHECK(history.cancelAllGestures("preview") == 0);
		CHECK(history.isPending(43));
		CHECK(history.recordCount() == 2);
	}

	// ---------------------------------------------------------------------
	void testReset()
	{
		beginTest("reset");
		DisplayHistory history;
		CHECK(addRecord(history, 41, 0));
		CHECK(deliverSwapped(history, 41, 0));
		CHECK(history.pinGesture(1, 41) == PickPinResult::Pinned);
		CHECK(addRecord(history, 42, 1));
		CHECK(history.recordCount() == 2);
		CHECK(history.pinnedCount() == 1);

		history.reset();
		CHECK(history.recordCount() == 0);
		CHECK(history.pendingCount() == 0);
		CHECK(history.pinnedCount() == 0);
		CHECK(!history.hasDelivered());
		CHECK(history.lastDelivered() == nullptr);
		CHECK(history.findRecord(41) == nullptr);
		CHECK(history.findRecord(42) == nullptr);
		CHECK(!history.isPending(42));
		CHECK(history.lastDeliveredFrameId() == 0);
		CHECK(history.gestureRecord(1) == nullptr);
		CHECK(!history.gesturePinned(1));
		const DisplayHistory::Stats stats = history.stats();
		CHECK(stats.added == 0 && stats.delivered == 0 && stats.retiredNonSwapped == 0);
		CHECK(stats.pinned == 0 && stats.released == 0 && stats.cancelledGestures == 0);
		CHECK(stats.evicted == 0 && stats.rejected == 0 && stats.pinnedHits == 0);
		CHECK(stats.rejectedPins == 0 && stats.maxRecords == 0);

		// The history is fully reusable after reset.
		CHECK(addRecord(history, 51, 0));
		CHECK(deliverSwapped(history, 51, 0));
		CHECK(history.pinGesture(9, 51) == PickPinResult::Pinned);
		CHECK(history.lastDeliveredFrameId() == 51);
		CHECK(history.gestureRecord(9) != nullptr);
		CHECK(history.stats().added == 1);
		CHECK(history.stats().pinned == 1);
	}

	// ---------------------------------------------------------------------
	void testValidatePickRecord()
	{
		beginTest("validate-pick-record");
		{
			PickRecord record = makeRecord(41);
			const PickGateState gate = makeGate();
			checkGate(record, gate, PickGateStatus::Ok, "");
			CHECK(validatePickRecord(record, gate).status == PickGateStatus::Ok);
		}
		// Empty candidates are valid (a complete query with no hit is Miss, not
		// InvalidPick).
		{
			PickRecord record = makeRecord(41);
			record.candidates.clear();
			checkGate(record, makeGate(), PickGateStatus::Ok, "");
		}
		// invalid frame comes before everything else.
		{
			PickRecord record = makeRecord(41);
			record.frame.valid = false;
			checkGate(record, makeGate(), PickGateStatus::InvalidPick, "invalid-record");
			PickGateState gate = makeGate();
			gate.inputQuarantined = true;
			gate.firstSwapDelivered = false;
			checkGate(record, gate, PickGateStatus::InvalidPick, "invalid-record");
		}
		// input quarantine comes before first-swap-not-delivered.
		{
			const PickRecord record = makeRecord(41);
			PickGateState gate = makeGate();
			gate.inputQuarantined = true;
			checkGate(record, gate, PickGateStatus::InvalidPick, "input-quarantined");
			gate.firstSwapDelivered = false;
			gate.documentGeneration = 99;
			checkGate(record, gate, PickGateStatus::InvalidPick, "input-quarantined");
		}
		// first Swapped receipt of the current generation not yet delivered.
		{
			const PickRecord record = makeRecord(41);
			PickGateState gate = makeGate();
			gate.firstSwapDelivered = false;
			gate.documentGeneration = 99;
			gate.sceneEpoch = 99;
			checkGate(record, gate, PickGateStatus::StalePick, "first-swap-not-delivered");
		}
		// documentGeneration: frame or world disagree.
		{
			PickRecord record = makeRecord(41);
			record.frame.documentGeneration = 4;
			checkGate(record, makeGate(), PickGateStatus::StalePick, "document-generation");
			record = makeRecord(41);
			record.world.documentGeneration = 4;
			checkGate(record, makeGate(), PickGateStatus::StalePick, "document-generation");
			PickGateState gate = makeGate();
			gate.documentGeneration = 4;
			checkGate(makeRecord(41), gate, PickGateStatus::StalePick, "document-generation");
		}
		// stateRevision (world stamp).
		{
			PickRecord record = makeRecord(41);
			record.world.stateRevision = 8;
			checkGate(record, makeGate(), PickGateStatus::StalePick, "state-revision");
			PickGateState gate = makeGate();
			gate.stateRevision = 8;
			checkGate(makeRecord(41), gate, PickGateStatus::StalePick, "state-revision");
		}
		// operationSerial (world stamp).
		{
			PickRecord record = makeRecord(41);
			record.world.operationSerial = 6;
			checkGate(record, makeGate(), PickGateStatus::StalePick, "operation-serial");
			PickGateState gate = makeGate();
			gate.operationSerial = 6;
			checkGate(makeRecord(41), gate, PickGateStatus::StalePick, "operation-serial");
		}
		// projectionVersion: frame or world disagree.
		{
			PickRecord record = makeRecord(41);
			record.frame.projectionVersion = 12;
			checkGate(record, makeGate(), PickGateStatus::StalePick, "projection-version");
			record = makeRecord(41);
			record.world.projectionVersion = 12;
			checkGate(record, makeGate(), PickGateStatus::StalePick, "projection-version");
			PickGateState gate = makeGate();
			gate.projectionVersion = 12;
			checkGate(makeRecord(41), gate, PickGateStatus::StalePick, "projection-version");
		}
		// sceneEpoch.
		{
			PickRecord record = makeRecord(41);
			record.frame.sceneEpoch = 9;
			checkGate(record, makeGate(), PickGateStatus::StalePick, "scene-epoch");
			PickGateState gate = makeGate();
			gate.sceneEpoch = 9;
			checkGate(makeRecord(41), gate, PickGateStatus::StalePick, "scene-epoch");
		}
		// surfaceEpoch.
		{
			PickRecord record = makeRecord(41);
			record.frame.surfaceEpoch = 9;
			checkGate(record, makeGate(), PickGateStatus::StalePick, "surface-epoch");
			PickGateState gate = makeGate();
			gate.surfaceEpoch = 9;
			checkGate(makeRecord(41), gate, PickGateStatus::StalePick, "surface-epoch");
		}
		// Precedence between stale causes: the contract order decides the reason.
		{
			PickRecord record = makeRecord(41);
			record.frame.documentGeneration = 4;
			record.world.documentGeneration = 4;
			record.world.stateRevision = 8;
			record.world.operationSerial = 6;
			record.frame.projectionVersion = 12;
			record.frame.sceneEpoch = 9;
			record.frame.surfaceEpoch = 9;
			checkGate(record, makeGate(), PickGateStatus::StalePick, "document-generation");
			record.frame.documentGeneration = kDocGen;
			record.world.documentGeneration = kDocGen;
			checkGate(record, makeGate(), PickGateStatus::StalePick, "state-revision");
			record.world.stateRevision = kStateRev;
			checkGate(record, makeGate(), PickGateStatus::StalePick, "operation-serial");
			record.world.operationSerial = kOpSerial;
			checkGate(record, makeGate(), PickGateStatus::StalePick, "projection-version");
			record.frame.projectionVersion = kProjVer;
			checkGate(record, makeGate(), PickGateStatus::StalePick, "scene-epoch");
			record.frame.sceneEpoch = kSceneEpoch;
			checkGate(record, makeGate(), PickGateStatus::StalePick, "surface-epoch");
			record.frame.surfaceEpoch = kSurfaceEpoch;
			checkGate(record, makeGate(), PickGateStatus::Ok, "");
		}
	}

	// ---------------------------------------------------------------------
	void testStatsCounters()
	{
		beginTest("stats-counters");
		DisplayHistory history;
		// Empty pin attempt (rejected pin).
		CHECK(history.pinGesture(1, 41) == PickPinResult::NoDeliveredFrame);
		// 41: added, delivered, pinned; duplicate pin = pinnedHits.
		CHECK(addRecord(history, 41, 0));
		CHECK(history.deliver(makeReceipt(makeTicket(41, 0), FrameEnd::Swapped)));
		CHECK(history.pinGesture(1, 41) == PickPinResult::Pinned);
		CHECK(history.pinGesture(1, 41) == PickPinResult::AlreadyPinned);
		// 42 pending, retired non-Swapped.
		CHECK(addRecord(history, 42, 1));
		CHECK(history.deliver(makeReceipt(makeTicket(42, 1), FrameEnd::Captured)));
		// 43 pending, delivers Swapped -> 43 lastDelivered; 41 pinned stays.
		CHECK(addRecord(history, 43, 2));
		CHECK(history.deliver(makeReceipt(makeTicket(43, 2), FrameEnd::Swapped)));
		// pin on 43 replaces pin on 41 -> cancelledGestures.
		CHECK(history.pinGesture(2, 43) == PickPinResult::CancelledOldest);
		// stale 41 now evicted by the next add (recordCount: 41, 43, 44 -> 3).
		CHECK(addRecord(history, 44, 3));
		// release 43's pin: still lastDelivered -> kept.
		CHECK(history.releaseGesture(2));
		// rejected receipt (unknown ticket).
		CHECK(!history.deliver(makeReceipt(makeTicket(99, 4), FrameEnd::Swapped)));
		// invalid pin (wrong frame id).
		CHECK(history.pinGesture(3, 44) == PickPinResult::Invalid);

		const DisplayHistory::Stats& stats = history.stats();
		CHECK(stats.added == 4);             // 41, 42, 43, 44
		CHECK(stats.delivered == 2);         // 41, 43
		CHECK(stats.retiredNonSwapped == 1); // 42
		CHECK(stats.pinned == 2);            // g1, then g2 (CancelledOldest)
		CHECK(stats.released == 1);          // g2
		CHECK(stats.cancelledGestures == 1); // g1 cancelled by g2's pin
		CHECK(stats.evicted == 0);           // 3 records at peak: no eviction needed
		CHECK(stats.rejected == 1);          // receipt for 99
		CHECK(stats.pinnedHits == 1);        // duplicate pin g1
		CHECK(stats.rejectedPins == 2);      // NoDeliveredFrame + Invalid
		CHECK(stats.maxRecords == 3);        // 41, 43, 44 at peak
		CHECK(history.recordCount() == 3);   // stale 41, 43 (lastDelivered), 44 pending
		CHECK(history.findRecord(41) != nullptr);
		CHECK(history.lastDeliveredFrameId() == 43);
		CHECK(history.isPending(44));
		CHECK(history.stats().maxRecords >= history.recordCount());
	}
}

int main()
{
	testEmptyState();
	testAddPendingValidation();
	testPinBeforeDelivery();
	testNonSwappedReceiptsRetirePending();
	testOnlySwappedAdvancesDelivery();
	testReceiptsMatchedByTicket();
	testPinRulesAndPinnedOldRecord();
	testCapacityAndEviction();
	testCancelAllGestures();
	testReset();
	testValidatePickRecord();
	testStatsCounters();

	const bool passed = (g_failures == 0);
	std::printf("DisplayHistory test: checks=%d passed=%s\n", g_checks, passed ? "yes" : "no");
	return passed ? 0 : 1;
}
