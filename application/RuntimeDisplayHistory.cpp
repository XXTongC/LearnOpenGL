// M9 (09 C, T18): GT-private display history for picking.
// Implements the contract in RuntimeDisplayHistory.h. Pure value types only:
// no live scene, index or GL object is referenced by a stored record.

#include "RuntimeDisplayHistory.h"

#include <algorithm>
#include <utility>

namespace GL_RUNTIME
{
	namespace
	{
		constexpr std::size_t kNoIndex = static_cast<std::size_t>(-1);
	}

	PickGateResult validatePickRecord(const PickRecord& record, const PickGateState& gate)
	{
		PickGateResult result{};
		if (!record.frame.valid)
		{
			result.status = PickGateStatus::InvalidPick;
			result.reason = "invalid-record";
			return result;
		}
		if (gate.inputQuarantined)
		{
			result.status = PickGateStatus::InvalidPick;
			result.reason = "input-quarantined";
			return result;
		}
		if (!gate.firstSwapDelivered)
		{
			result.status = PickGateStatus::StalePick;
			result.reason = "first-swap-not-delivered";
			return result;
		}
		if (record.frame.documentGeneration != gate.documentGeneration
			|| record.world.documentGeneration != gate.documentGeneration)
		{
			result.status = PickGateStatus::StalePick;
			result.reason = "document-generation";
			return result;
		}
		if (record.world.stateRevision != gate.stateRevision)
		{
			result.status = PickGateStatus::StalePick;
			result.reason = "state-revision";
			return result;
		}
		if (record.world.operationSerial != gate.operationSerial)
		{
			result.status = PickGateStatus::StalePick;
			result.reason = "operation-serial";
			return result;
		}
		if (record.frame.projectionVersion != gate.projectionVersion
			|| record.world.projectionVersion != gate.projectionVersion)
		{
			result.status = PickGateStatus::StalePick;
			result.reason = "projection-version";
			return result;
		}
		if (record.frame.sceneEpoch != gate.sceneEpoch)
		{
			result.status = PickGateStatus::StalePick;
			result.reason = "scene-epoch";
			return result;
		}
		if (record.frame.surfaceEpoch != gate.surfaceEpoch)
		{
			result.status = PickGateStatus::StalePick;
			result.reason = "surface-epoch";
			return result;
		}
		result.status = PickGateStatus::Ok;
		result.reason.clear();
		return result;
	}

	bool DisplayHistory::sameTicket(const GL_FRAME::Ticket& left, const GL_FRAME::Ticket& right)
	{
		return left.frameId == right.frameId
			&& left.sceneEpoch == right.sceneEpoch
			&& left.surfaceEpoch == right.surfaceEpoch
			&& left.publicationSeq == right.publicationSeq;
	}

	std::size_t DisplayHistory::indexOfTicket(const GL_FRAME::Ticket& ticket) const
	{
		for (std::size_t i = 0; i < mEntries.size(); ++i)
		{
			if (sameTicket(mEntries[i].ticket, ticket))
			{
				return i;
			}
		}
		return kNoIndex;
	}

	std::size_t DisplayHistory::indexOfFrame(std::uint64_t frameId) const
	{
		for (std::size_t i = 0; i < mEntries.size(); ++i)
		{
			if (mEntries[i].ticket.frameId == frameId)
			{
				return i;
			}
		}
		return kNoIndex;
	}

	// Erases one record. Callers are responsible for cancelling any pin that
	// still refers to it before calling (cancelledGestures is counted there).
	void DisplayHistory::evictIndex(std::size_t index)
	{
		if (index >= mEntries.size())
		{
			return;
		}
		mEntries.erase(mEntries.begin() + static_cast<std::ptrdiff_t>(index));
		++mStats.evicted;
	}

	// Makes room for one more record when the four-record limit is reached.
	// 1) The oldest record that is neither pending nor (when keepLastDelivered)
	//    lastDelivered is evicted; a pin on it is cancelled first.
	// 2) If no such record exists, the oldest pinned record is unpinned (and
	//    its gesture counted as cancelled) and evicted.
	// 3) Otherwise no room can be made and the caller rejects the add.
	bool DisplayHistory::makeRoom(bool keepLastDelivered)
	{
		for (;;)
		{
			if (mEntries.size() < kMaxRecords)
			{
				return true;
			}
			std::size_t candidate = kNoIndex;
			for (std::size_t i = 0; i < mEntries.size(); ++i)
			{
				const Entry& entry = mEntries[i];
				if (!entry.delivered || (keepLastDelivered && entry.lastDelivered))
				{
					continue;
				}
				candidate = i;
				break;
			}
			if (candidate != kNoIndex)
			{
				if (mEntries[candidate].pinnedGesture != 0)
				{
					++mStats.cancelledGestures;
				}
				evictIndex(candidate);
				continue;
			}
			std::size_t pinnedIndex = kNoIndex;
			for (std::size_t i = 0; i < mEntries.size(); ++i)
			{
				if (mEntries[i].pinnedGesture != 0)
				{
					pinnedIndex = i;
					break;
				}
			}
			if (pinnedIndex != kNoIndex)
			{
				++mStats.cancelledGestures;
				evictIndex(pinnedIndex);
				continue;
			}
			return false;
		}
	}

	bool DisplayHistory::addPending(const GL_FRAME::Ticket& ticket, const PickRecord& record, std::string* error)
	{
		if (error != nullptr)
		{
			error->clear();
		}
		const auto fail = [error](const char* why)
		{
			if (error != nullptr)
			{
				*error = why;
			}
			return false;
		};
		// A frame id is the record's identity in findRecord/isPending; a ticket
		// (all four fields) identifies the pending receipt it will be delivered
		// by. Either form of duplication is rejected before any state changes.
		if (ticket.frameId == 0 || indexOfTicket(ticket) != kNoIndex || indexOfFrame(ticket.frameId) != kNoIndex)
		{
			return fail("invalid-ticket");
		}
		if (!record.frame.valid || record.frame.frameId != ticket.frameId)
		{
			return fail("invalid-record");
		}
		if (pendingCount() >= kMaxPending)
		{
			return fail("pending-full");
		}
		if (mEntries.size() >= kMaxRecords && !makeRoom(true))
		{
			return fail("capacity");
		}
		Entry entry{};
		entry.ticket = ticket;
		entry.record = record;
		entry.delivered = false;
		entry.lastDelivered = false;
		entry.pinnedGesture = 0;
		mEntries.push_back(std::move(entry));
		++mStats.added;
		if (mEntries.size() > mStats.maxRecords)
		{
			mStats.maxRecords = static_cast<std::uint64_t>(mEntries.size());
		}
		return true;
	}

	bool DisplayHistory::deliver(const GL_FRAME::FrameReceipt& receipt)
	{
		std::size_t index = kNoIndex;
		for (std::size_t i = 0; i < mEntries.size(); ++i)
		{
			if (!mEntries[i].delivered && sameTicket(mEntries[i].ticket, receipt.ticket))
			{
				index = i;
				break;
			}
		}
		if (index == kNoIndex)
		{
			// Unknown, already collected or non-pending receipt: late / reordered
			// / duplicate receipts never advance lastDelivered.
			++mStats.rejected;
			return false;
		}
		if (receipt.end != GL_FRAME::FrameEnd::Swapped)
		{
			// Captured / SkippedSurface / Cancelled / Failed retire the pending
			// record without making it pickable.
			mEntries.erase(mEntries.begin() + static_cast<std::ptrdiff_t>(index));
			++mStats.retiredNonSwapped;
			return true;
		}

		std::size_t oldLast = kNoIndex;
		for (std::size_t i = 0; i < mEntries.size(); ++i)
		{
			if (mEntries[i].lastDelivered && i != index)
			{
				oldLast = i;
				break;
			}
		}
		if (oldLast != kNoIndex)
		{
			mEntries[oldLast].lastDelivered = false;
		}
		// Only a pending record can be delivered; a pending record never holds
		// a pin (pinGesture only pins lastDelivered).
		Entry& entry = mEntries[index];
		entry.delivered = true;
		entry.lastDelivered = true;
		mLastDeliveredFrameId = entry.ticket.frameId;
		mHasDelivered = true;
		++mStats.delivered;
		if (oldLast != kNoIndex)
		{
			const Entry& old = mEntries[oldLast];
			if (!old.lastDelivered && old.delivered && old.pinnedGesture == 0)
			{
				evictIndex(oldLast);
			}
		}
		return true;
	}

	PickPinResult DisplayHistory::pinGesture(std::uint64_t gestureId, std::uint64_t frameId)
	{
		if (gestureId == 0)
		{
			++mStats.rejectedPins;
			return PickPinResult::Invalid;
		}
		for (const Entry& entry : mEntries)
		{
			if (entry.pinnedGesture == gestureId)
			{
				// This gesture already owns the pin: a hit, not a rejection.
				++mStats.pinnedHits;
				return PickPinResult::AlreadyPinned;
			}
		}
		if (!mHasDelivered)
		{
			++mStats.rejectedPins;
			return PickPinResult::NoDeliveredFrame;
		}
		if (frameId != mLastDeliveredFrameId)
		{
			++mStats.rejectedPins;
			return PickPinResult::Invalid;
		}
		std::size_t cancelled = 0;
		for (Entry& entry : mEntries)
		{
			if (entry.pinnedGesture != 0 && entry.pinnedGesture != gestureId)
			{
				entry.pinnedGesture = 0;
				++cancelled;
			}
		}
		mStats.cancelledGestures += cancelled;
		std::size_t index = kNoIndex;
		for (std::size_t i = 0; i < mEntries.size(); ++i)
		{
			if (mEntries[i].lastDelivered)
			{
				index = i;
				break;
			}
		}
		if (index == kNoIndex)
		{
			// Defensive: lastDelivered must exist while mHasDelivered is set.
			++mStats.rejectedPins;
			return PickPinResult::NoDeliveredFrame;
		}
		mEntries[index].pinnedGesture = gestureId;
		++mStats.pinned;
		return cancelled > 0 ? PickPinResult::CancelledOldest : PickPinResult::Pinned;
	}

	bool DisplayHistory::releaseGesture(std::uint64_t gestureId)
	{
		if (gestureId == 0)
		{
			return false;
		}
		std::size_t index = kNoIndex;
		for (std::size_t i = 0; i < mEntries.size(); ++i)
		{
			if (mEntries[i].pinnedGesture == gestureId)
			{
				index = i;
				break;
			}
		}
		if (index == kNoIndex)
		{
			return false;
		}
		mEntries[index].pinnedGesture = 0;
		++mStats.released;
		const bool pending = !mEntries[index].delivered;
		const bool last = mEntries[index].lastDelivered;
		if (!pending && !last)
		{
			evictIndex(index);
		}
		return true;
	}

	const PickRecord* DisplayHistory::gestureRecord(std::uint64_t gestureId) const
	{
		if (gestureId == 0)
		{
			return nullptr;
		}
		for (const Entry& entry : mEntries)
		{
			if (entry.pinnedGesture == gestureId)
			{
				return &entry.record;
			}
		}
		return nullptr;
	}

	bool DisplayHistory::gesturePinned(std::uint64_t gestureId) const
	{
		if (gestureId == 0)
		{
			return false;
		}
		for (const Entry& entry : mEntries)
		{
			if (entry.pinnedGesture == gestureId)
			{
				return true;
			}
		}
		return false;
	}

	std::size_t DisplayHistory::cancelAllGestures(const std::string& reason)
	{
		(void)reason;
		std::size_t cancelled = 0;
		for (Entry& entry : mEntries)
		{
			if (entry.pinnedGesture != 0)
			{
				entry.pinnedGesture = 0;
				++cancelled;
			}
		}
		mStats.cancelledGestures += cancelled;
		// Clean up records that are now neither pending nor lastDelivered.
		for (std::size_t i = 0; i < mEntries.size();)
		{
			const Entry& entry = mEntries[i];
			if (entry.delivered && !entry.lastDelivered && entry.pinnedGesture == 0)
			{
				evictIndex(i);
			}
			else
			{
				++i;
			}
		}
		return cancelled;
	}

	const PickRecord* DisplayHistory::lastDelivered() const
	{
		for (const Entry& entry : mEntries)
		{
			if (entry.lastDelivered)
			{
				return &entry.record;
			}
		}
		return nullptr;
	}

	bool DisplayHistory::hasDelivered() const
	{
		return mHasDelivered;
	}

	const PickRecord* DisplayHistory::findRecord(std::uint64_t frameId) const
	{
		const std::size_t index = indexOfFrame(frameId);
		if (index == kNoIndex)
		{
			return nullptr;
		}
		return &mEntries[index].record;
	}

	bool DisplayHistory::isPending(std::uint64_t frameId) const
	{
		const std::size_t index = indexOfFrame(frameId);
		if (index == kNoIndex)
		{
			return false;
		}
		return !mEntries[index].delivered;
	}

	std::size_t DisplayHistory::recordCount() const
	{
		return mEntries.size();
	}

	std::size_t DisplayHistory::pendingCount() const
	{
		std::size_t count = 0;
		for (const Entry& entry : mEntries)
		{
			if (!entry.delivered)
			{
				++count;
			}
		}
		return count;
	}

	std::size_t DisplayHistory::pinnedCount() const
	{
		std::size_t count = 0;
		for (const Entry& entry : mEntries)
		{
			if (entry.pinnedGesture != 0)
			{
				++count;
			}
		}
		return count;
	}

	std::uint64_t DisplayHistory::lastDeliveredFrameId() const
	{
		return mLastDeliveredFrameId;
	}

	void DisplayHistory::reset()
	{
		mEntries.clear();
		mLastDeliveredFrameId = 0;
		mHasDelivered = false;
		mStats = Stats{};
	}
}
