#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "../engine/frame/FrameExchange.h"
#include "../engine/frame/FrameTypes.h"
#include "../tools/editor/EditorInputRouter.h"
#include "../tools/editor/FrozenPick.h"

namespace GL_RUNTIME
{
	// M9 (09 C, T18): GT-private display history for picking.
	//
	// The GT keeps at most four immutable pick records: the two frames that
	// may be pending delivery, the currently delivered frame, and at most one
	// older frame pinned by an active gesture. Every record is a pure value:
	// the frame's ticket and matrices (PickFrame), the world commit stamp and
	// the pointer-free frozen candidates that were captured for that frame.
	// No live scene, index or GL object is referenced by a record.
	//
	//  - A record is added as pending when the frame is accepted for delivery.
	//  - GT collects completed receipts before pumping events. Only a Swapped
	//    receipt advances lastDelivered; any other end retires the pending
	//    record without making it pickable.
	//  - At press, the GT pins the lastDelivered record under the gesture id
	//    the router minted. Release-time events keep that gesture id and the
	//    frozen ticket; the pick never reads the currently displayed frame.
	//  - When a record must be evicted to stay within the limit, older pinned
	//    gestures are cancelled first (reported by pinGesture / stats).
	struct PickRecord
	{
		GL_EDITOR::PickFrame frame{};
		GL_FRAME::Stamp world{};
		std::vector<GL_EDITOR::FrozenPickCandidate> candidates{};
	};

	enum class PickPinResult
	{
		Pinned,
		NoDeliveredFrame, // no Swapped frame of the current generation delivered yet
		AlreadyPinned,    // this gesture already owns the pin
		CancelledOldest,  // an older gesture was cancelled to make room
		Invalid,          // gesture id 0, frame id does not match lastDelivered, or no room
	};

	// Live GT state a pinned record is re-checked against right before the
	// query result is applied to the selection (whole-batch, once per pick).
	struct PickGateState
	{
		std::uint64_t documentGeneration{ 0 };
		std::uint64_t stateRevision{ 0 };
		std::uint64_t operationSerial{ 0 };
		std::uint64_t projectionVersion{ 0 };
		std::uint64_t sceneEpoch{ 0 };
		std::uint64_t surfaceEpoch{ 0 };
		bool firstSwapDelivered{ false }; // first Swapped receipt of the current generation arrived
		bool inputQuarantined{ false };   // CommittedWithWarning isolation is active
	};

	enum class PickGateStatus
	{
		Ok,          // record matches the live gate state; the frozen query is authoritative
		StalePick,   // generation / stamp / projection / epochs disagree; keep the selection
		InvalidPick, // record unusable or input isolated; keep the selection
	};

	struct PickGateResult
	{
		PickGateStatus status{ PickGateStatus::InvalidPick };
		std::string reason{};
	};

	// Pure check: a record may only be applied when every version field it was
	// frozen with still matches the live gate state, the first Swapped receipt
	// of the current generation arrived, and input is not isolated.
	PickGateResult validatePickRecord(const PickRecord& record, const PickGateState& gate);

	class DisplayHistory
	{
	public:
		static constexpr std::size_t kMaxRecords = 4;
		static constexpr std::size_t kMaxPending = 2;

		// A frame was accepted for delivery (ticket fixed at acquire). Adds a
		// pending record. At most kMaxPending pending records and at most
		// kMaxRecords records overall are kept; when the limit is reached the
		// oldest non-pending, non-lastDelivered record is evicted (a pinned
		// gesture on it is cancelled). Returns false when no room can be made.
		bool addPending(const GL_FRAME::Ticket& ticket, const PickRecord& record, std::string* error = nullptr);

		// A completed receipt was collected by the GT. Only FrameEnd::Swapped
		// makes the record the new lastDelivered; other ends retire the pending
		// record. Returns false for an unknown / already-collected receipt.
		bool deliver(const GL_FRAME::FrameReceipt& receipt);

		// Press callback: pin the lastDelivered record for `gestureId`.
		// `frameId` must be the frame id of lastDelivered (the frame the press
		// was displayed on). Only one gesture may hold a pin at a time; pinning
		// a new gesture cancels the older pin (CancelledOldest).
		PickPinResult pinGesture(std::uint64_t gestureId, std::uint64_t frameId);

		// Release / cancel of a gesture drops its pin and may evict the record
		// when it is neither pending nor lastDelivered. Returns true when the
		// gesture was pinned.
		bool releaseGesture(std::uint64_t gestureId);

		// Record pinned by `gestureId`, or nullptr when the gesture is unknown,
		// was cancelled or already released.
		const PickRecord* gestureRecord(std::uint64_t gestureId) const;
		bool gesturePinned(std::uint64_t gestureId) const;

		// Cancels every pinned gesture (document swap, preview entry, surface
		// loss, exceeding the record limit). Returns the number cancelled.
		std::size_t cancelAllGestures(const std::string& reason);

		const PickRecord* lastDelivered() const;
		bool hasDelivered() const;
		const PickRecord* findRecord(std::uint64_t frameId) const;
		bool isPending(std::uint64_t frameId) const;
		std::size_t recordCount() const;
		std::size_t pendingCount() const;
		std::size_t pinnedCount() const;
		std::uint64_t lastDeliveredFrameId() const;

		// Drop every record and gesture; keeps counters at zero.
		void reset();

		struct Stats
		{
			std::uint64_t added{ 0 };
			std::uint64_t delivered{ 0 };
			std::uint64_t retiredNonSwapped{ 0 };
			std::uint64_t pinned{ 0 };
			std::uint64_t released{ 0 };
			std::uint64_t cancelledGestures{ 0 };
			std::uint64_t evicted{ 0 };
			std::uint64_t rejected{ 0 };
			std::uint64_t pinnedHits{ 0 };
			std::uint64_t rejectedPins{ 0 };
			std::uint64_t maxRecords{ 0 };
		};
		const Stats& stats() const { return mStats; }

	private:
		struct Entry
		{
			GL_FRAME::Ticket ticket{};
			PickRecord record{};
			bool delivered{ false };
			bool lastDelivered{ false };
			std::uint64_t pinnedGesture{ 0 };
		};

		static bool sameTicket(const GL_FRAME::Ticket& left, const GL_FRAME::Ticket& right);
		std::size_t indexOfTicket(const GL_FRAME::Ticket& ticket) const;
		std::size_t indexOfFrame(std::uint64_t frameId) const;
		void evictIndex(std::size_t index);
		bool makeRoom(bool keepLastDelivered);

		std::vector<Entry> mEntries{};
		std::uint64_t mLastDeliveredFrameId{ 0 };
		bool mHasDelivered{ false };
		Stats mStats{};
	};
}
