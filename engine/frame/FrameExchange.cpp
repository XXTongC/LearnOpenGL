// Multithreaded render phase 1 — M7 bounded frame exchange (07 C04, C09).
// Pure CPU. See FrameExchange.h for the contract summary.

#include "FrameExchange.h"

#include <algorithm>
#include <chrono>
#include <exception>

namespace GL_FRAME
{
	const char* exchangeModeName(ExchangeMode mode) noexcept
	{
		switch (mode)
		{
		case ExchangeMode::Single: return "single";
		case ExchangeMode::Threaded: return "threaded";
		}
		return "unknown";
	}

	const char* frameEndName(FrameEnd end) noexcept
	{
		switch (end)
		{
		case FrameEnd::Swapped: return "Swapped";
		case FrameEnd::Captured: return "Captured";
		case FrameEnd::SkippedSurface: return "SkippedSurface";
		case FrameEnd::Cancelled: return "Cancelled";
		case FrameEnd::Failed: return "Failed";
		}
		return "Unknown";
	}

	const char* queueCodeName(QueueCode code) noexcept
	{
		switch (code)
		{
		case QueueCode::Ok: return "Ok";
		case QueueCode::Busy: return "Busy";
		case QueueCode::Timeout: return "Timeout";
		case QueueCode::Closing: return "Closing";
		case QueueCode::Invalid: return "Invalid";
		case QueueCode::ControlFull: return "ControlFull";
		case QueueCode::StaleLease: return "StaleLease";
		case QueueCode::StaleEpoch: return "StaleEpoch";
		}
		return "Unknown";
	}

	const char* stopReasonName(StopReason reason) noexcept
	{
		switch (reason)
		{
		case StopReason::None: return "none";
		case StopReason::Shutdown: return "shutdown";
		case StopReason::SceneReplace: return "scene-replace";
		case StopReason::SurfaceLost: return "surface-lost";
		case StopReason::ConsumerFailure: return "consumer-failure";
		case StopReason::Destroyed: return "destroyed";
		}
		return "unknown";
	}

	const char* controlKindName(ControlMessage::Kind kind) noexcept
	{
		switch (kind)
		{
		case ControlMessage::Kind::Retire: return "retire";
		case ControlMessage::Kind::Release: return "release";
		case ControlMessage::Kind::Notice: return "notice";
		case ControlMessage::Kind::Resize: return "resize";
		}
		return "unknown";
	}

	WakeDecision decideWake(bool fatal, bool stopRequested, bool closing, bool hasWork, bool timedOut) noexcept
	{
		if (fatal) return WakeDecision::Fatal;
		if (stopRequested || closing) return WakeDecision::Stopped;
		if (hasWork) return WakeDecision::Work;
		if (timedOut) return WakeDecision::Timeout;
		return WakeDecision::Retry;
	}

	const char* wakeDecisionName(WakeDecision decision) noexcept
	{
		switch (decision)
		{
		case WakeDecision::Fatal: return "fatal";
		case WakeDecision::Stopped: return "stopped";
		case WakeDecision::Work: return "work";
		case WakeDecision::Retry: return "retry";
		case WakeDecision::Timeout: return "timeout";
		}
		return "unknown";
	}

	// ---- Lease ----

	Lease::Lease(FrameExchange* owner, std::size_t slot, std::uint64_t slotVersion, Ticket ticket) noexcept
		: owner_(owner), slot_(slot), slotVersion_(slotVersion), ticket_(ticket), engaged_(true)
	{
	}

	Lease::~Lease()
	{
		reset();
	}

	Lease::Lease(Lease&& other) noexcept
		: owner_(other.owner_), slot_(other.slot_), slotVersion_(other.slotVersion_), ticket_(other.ticket_), engaged_(other.engaged_)
	{
		other.owner_ = nullptr;
		other.slot_ = 0;
		other.slotVersion_ = 0;
		other.ticket_ = Ticket{};
		other.engaged_ = false;
	}

	Lease& Lease::operator=(Lease&& other) noexcept
	{
		if (this != &other)
		{
			reset();
			owner_ = other.owner_;
			slot_ = other.slot_;
			slotVersion_ = other.slotVersion_;
			ticket_ = other.ticket_;
			engaged_ = other.engaged_;
			other.owner_ = nullptr;
			other.slot_ = 0;
			other.slotVersion_ = 0;
			other.ticket_ = Ticket{};
			other.engaged_ = false;
		}
		return *this;
	}

	void Lease::reset() noexcept
	{
		if (engaged_ && owner_ != nullptr)
		{
			FrameExchange* owner = owner_;
			owner_ = nullptr;
			engaged_ = false;
			owner->releaseLease_(slot_, slotVersion_);
		}
		else
		{
			owner_ = nullptr;
			engaged_ = false;
		}
	}

	// ---- FrameExchange ----

	FrameExchange::FrameExchange(ExchangeConfig config, FrameConsumer consumer, ConsumerLifecycle lifecycle)
		: config_(config), consumer_(std::move(consumer)), lifecycle_(std::move(lifecycle))
	{
		if (config_.controlCapacity > 32) config_.controlCapacity = 32;
		sceneEpoch_ = config_.sceneEpoch;
		surfaceEpoch_ = config_.surfaceEpoch;
		nextFrameId_ = config_.firstFrameId;
		nextPublicationSeq_ = config_.firstPublicationSeq;
		if (config_.mode == ExchangeMode::Threaded)
		{
			consumerThread_ = std::jthread([this](std::stop_token token) { consumerLoop_(token); });
			stopSource_ = consumerThread_.get_stop_source();
		}
	}

	FrameExchange::~FrameExchange()
	{
		requestStop(StopReason::Destroyed);
		if (consumerThread_.joinable()) consumerThread_.join();
	}

	bool FrameExchange::closing() const noexcept
	{
		std::lock_guard<std::mutex> lock(mutex_);
		return closing_;
	}

	StopReason FrameExchange::stopReason() const noexcept
	{
		std::lock_guard<std::mutex> lock(mutex_);
		return stopReason_;
	}

	bool FrameExchange::failed() const noexcept
	{
		std::lock_guard<std::mutex> lock(mutex_);
		return fatal_;
	}

	std::string FrameExchange::failureDetail() const
	{
		std::lock_guard<std::mutex> lock(mutex_);
		return failureDetail_;
	}

	Ns FrameExchange::nowNs_() const
	{
		return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
	}

	std::size_t FrameExchange::freeSlotLocked_() const noexcept
	{
		for (std::size_t i = 0; i < kSlotCount; ++i)
		{
			if (slots_[i].stage == Stage::Free) return i;
		}
		return kNoSlot;
	}

	std::size_t FrameExchange::firstReadyIndexLocked_() const noexcept
	{
		for (const std::size_t index : order_)
		{
			if (slots_[index].stage == Stage::Ready) return index;
		}
		return kNoSlot;
	}

	Lease FrameExchange::issueLeaseLocked_(std::size_t index) noexcept
	{
		Slot& slot = slots_[index];
		++slot.slotVersion;
		++nextFrameId_;
		slot.ticket = Ticket{ nextFrameId_, sceneEpoch_, surfaceEpoch_, nextPublicationSeq_ };
		++nextPublicationSeq_;
		slot.stage = Stage::Building;
		slot.hasReceipt = false;
		slot.receipt = FrameReceipt{};
		++stats_.acquired;
		return Lease(this, index, slot.slotVersion, slot.ticket);
	}

	ExchangeResult<Lease> FrameExchange::tryAcquire()
	{
		std::lock_guard<std::mutex> lock(mutex_);
		if (closing_ || fatal_)
		{
			return ExchangeResult<Lease>::failure(QueueCode::Closing, std::string("stop requested: ") + stopReasonName(stopReason_));
		}
		const std::size_t index = freeSlotLocked_();
		if (index == kNoSlot)
		{
			++stats_.busyRejects;
			return ExchangeResult<Lease>::failure(QueueCode::Busy, "both frame slots are in use");
		}
		return ExchangeResult<Lease>::success(issueLeaseLocked_(index));
	}

	ExchangeResult<Lease> FrameExchange::acquire(Deadline until)
	{
		std::unique_lock<std::mutex> lock(mutex_);
		for (;;)
		{
			const bool hasFree = freeSlotLocked_() != kNoSlot;
			const bool timedOut = std::chrono::steady_clock::now() >= until;
			const WakeDecision decision = decideWake(fatal_, false, closing_, hasFree, timedOut);
			switch (decision)
			{
			case WakeDecision::Fatal:
			case WakeDecision::Stopped:
				return ExchangeResult<Lease>::failure(QueueCode::Closing, std::string("stop requested: ") + stopReasonName(stopReason_));
			case WakeDecision::Work:
				return ExchangeResult<Lease>::success(issueLeaseLocked_(freeSlotLocked_()));
			case WakeDecision::Timeout:
			{
				++stats_.timeouts;
				return ExchangeResult<Lease>::failure(QueueCode::Timeout, "no free frame slot before deadline");
			}
			case WakeDecision::Retry:
				break;
			}
			cv_.wait_until(lock, until);
		}
	}

	ExchangeResult<Ticket> FrameExchange::publish(Lease lease, FramePacket packet)
	{
		std::size_t index = kNoSlot;
		Ticket ticket{};
		bool inlineRun = false;
		{
			std::lock_guard<std::mutex> lock(mutex_);
			if (!lease.engaged_ || lease.owner_ == nullptr)
			{
				++stats_.invalidRejects;
				return ExchangeResult<Ticket>::failure(QueueCode::Invalid, "lease is not valid");
			}
			if (lease.owner_ != this)
			{
				// A lease owned by another exchange is not ours to consume.
				++stats_.invalidRejects;
				return ExchangeResult<Ticket>::failure(QueueCode::Invalid, "lease belongs to a different exchange");
			}
			Slot* slot = lease.slot_ < kSlotCount ? &slots_[lease.slot_] : nullptr;
			const bool matches = slot != nullptr && slot->stage == Stage::Building && slot->slotVersion == lease.slotVersion_ && slot->ticket == lease.ticket_;
			// From here the local lease copy is consumed on every path.
			lease.engaged_ = false;
			lease.owner_ = nullptr;
			// Epoch invalidation releases a Building slot eagerly, so such a
			// lease no longer "matches" the slot; report the epoch first.
			if (lease.ticket_.sceneEpoch != sceneEpoch_ || (!matches && lease.ticket_.surfaceEpoch != surfaceEpoch_))
			{
				if (matches) releaseBuildingSlotLocked_(lease.slot_);
				cv_.notify_all();
				return ExchangeResult<Ticket>::failure(QueueCode::StaleEpoch, "lease belongs to a superseded epoch");
			}
			if (!matches)
			{
				++stats_.staleLeaseRejects;
				return ExchangeResult<Ticket>::failure(QueueCode::StaleLease, "lease is stale: slot/version/ticket does not match a Building slot");
			}
			if (closing_ || fatal_)
			{
				releaseBuildingSlotLocked_(lease.slot_);
				cv_.notify_all();
				return ExchangeResult<Ticket>::failure(QueueCode::Closing, std::string("stop requested: ") + stopReasonName(stopReason_));
			}
			if (!(packet.header.ticket == lease.ticket_))
			{
				releaseBuildingSlotLocked_(lease.slot_);
				++stats_.invalidRejects;
				cv_.notify_all();
				return ExchangeResult<Ticket>::failure(QueueCode::Invalid, "packet header ticket does not match the lease ticket");
			}
			// Accept point: Building -> Ready with a fixed publication position.
			slot->packet = std::move(packet);
			slot->ticket = lease.ticket_;
			slot->hasReceipt = false;
			slot->stage = Stage::Ready;
			order_.push_back(lease.slot_);
			ticket = lease.ticket_;
			tickets_.emplace(ticket.frameId, TicketRecord{ ticket, false });
			++stats_.published;
			++outstanding_;
			stats_.outstanding = outstanding_;
			if (outstanding_ > stats_.maxOutstanding) stats_.maxOutstanding = outstanding_;
			if (outstanding_ > stats_.maxQueueDepth) stats_.maxQueueDepth = outstanding_;
			index = lease.slot_;
			inlineRun = config_.mode == ExchangeMode::Single;
		}
		if (inlineRun)
		{
			runInline_(index);
		}
		else
		{
			cv_.notify_all();
		}
		return ExchangeResult<Ticket>::success(ticket);
	}

	void FrameExchange::abandon(Lease lease) noexcept
	{
		lease.reset();
	}

	QueueResult FrameExchange::beginSceneEpoch(Id sceneEpoch, std::string reason, bool restartSequence)
	{
		bool changed = false;
		{
			std::lock_guard<std::mutex> lock(mutex_);
			if (closing_ || fatal_) return QueueResult::failure(QueueCode::Closing, std::string("stop requested: ") + stopReasonName(stopReason_));
			if (sceneEpoch == sceneEpoch_) return QueueResult::success("scene epoch unchanged");
			sceneEpoch_ = sceneEpoch;
			changed = cancelQueuedForEpochLocked_(true, reason.empty() ? std::string("scene-epoch-change") : reason);
			changed = invalidateBuildingForEpochLocked_(true) || changed;
			if (restartSequence) nextPublicationSeq_ = config_.firstPublicationSeq;
		}
		if (changed) cv_.notify_all();
		return QueueResult::success();
	}

	QueueResult FrameExchange::beginSurfaceEpoch(Id surfaceEpoch, std::string reason)
	{
		bool changed = false;
		{
			std::lock_guard<std::mutex> lock(mutex_);
			if (closing_ || fatal_) return QueueResult::failure(QueueCode::Closing, std::string("stop requested: ") + stopReasonName(stopReason_));
			if (surfaceEpoch == surfaceEpoch_) return QueueResult::success("surface epoch unchanged");
			surfaceEpoch_ = surfaceEpoch;
			changed = cancelQueuedForEpochLocked_(false, reason.empty() ? std::string("surface-epoch-change") : reason);
			changed = invalidateBuildingForEpochLocked_(false) || changed;
		}
		if (changed) cv_.notify_all();
		return QueueResult::success();
	}

	std::optional<FrameReceipt> FrameExchange::pollReceipt()
	{
		FrameReceipt receipt;
		FramePacket doomed;
		bool collected = false;
		{
			std::lock_guard<std::mutex> lock(mutex_);
			collected = collectOneLocked_(receipt, doomed);
		}
		// Collecting frees a slot: wake a producer blocked in acquire().
		if (collected) cv_.notify_all();
		// |doomed| the previous packet is destroyed here, outside the lock.
		return collected ? std::optional<FrameReceipt>(std::move(receipt)) : std::nullopt;
	}

	std::vector<FrameReceipt> FrameExchange::takeCollected()
	{
		std::lock_guard<std::mutex> lock(mutex_);
		std::vector<FrameReceipt> out;
		out.reserve(collected_.size());
		for (FrameReceipt& receipt : collected_) out.push_back(std::move(receipt));
		collected_.clear();
		return out;
	}

	QueueResult FrameExchange::drainThrough(Ticket accepted, Deadline until)
	{
		std::vector<FramePacket> graveyard;
		QueueResult result = QueueResult::success();
		{
			std::unique_lock<std::mutex> lock(mutex_);
			if (!drainableTicketLocked_(accepted))
			{
				++stats_.invalidRejects;
				return QueueResult::failure(QueueCode::Invalid, "ticket was not accepted in this run, is archived, or is not the last collected ticket");
			}
			for (;;)
			{
				if (ticketCollectedLocked_(accepted))
				{
					result = QueueResult::success("drained through frame " + std::to_string(accepted.frameId));
					break;
				}
				FrameReceipt receipt;
				FramePacket doomed;
				if (collectOneLocked_(receipt, doomed))
				{
					graveyard.push_back(std::move(doomed));
					cv_.notify_all();
					continue;
				}
				if (std::chrono::steady_clock::now() >= until)
				{
					++stats_.timeouts;
					result = QueueResult::failure(QueueCode::Timeout, "drain deadline reached before frame " + std::to_string(accepted.frameId) + " reached a terminal state");
					break;
				}
				cv_.wait_until(lock, until);
			}
		}
		// |graveyard| and any uncollected packet state are destroyed here,
		// outside the lock.
		return result;
	}

	QueueResult FrameExchange::postControl(ControlMessage message)
	{
		{
			std::lock_guard<std::mutex> lock(mutex_);
			if (closing_ || fatal_)
			{
				return QueueResult::failure(QueueCode::Closing, std::string("stop requested: ") + stopReasonName(stopReason_));
			}
			// Only adjacent resizes may merge. Never reorder across a reliable command.
			if (message.kind == ControlMessage::Kind::Resize && !control_.empty()
				&& control_.back().kind == ControlMessage::Kind::Resize)
			{
				surfaceEpoch_ = message.id;
				control_.back() = std::move(message);
				++stats_.controlCoalesced;
				return QueueResult::success();
			}
			if (control_.size() >= config_.controlCapacity)
			{
				++stats_.controlRejected;
				return QueueResult::failure(QueueCode::ControlFull, "control channel is full");
			}
			control_.push_back(std::move(message));
			// Resizes apply to future reservations. Already reserved frames must
			// still deliver their scene deltas, even if presentation is skipped.
			if (control_.back().kind == ControlMessage::Kind::Resize)
				surfaceEpoch_ = control_.back().id;
			++stats_.controlPosted;
			stats_.controlPeak = (std::max)(stats_.controlPeak, control_.size());
		}
		cv_.notify_all();
		return QueueResult::success();
	}

	std::optional<ControlMessage> FrameExchange::pollControl()
	{
		std::lock_guard<std::mutex> lock(mutex_);
		if (control_.empty()) return std::nullopt;
		ControlMessage message = std::move(control_.front());
		control_.pop_front();
		++stats_.controlPolled;
		return message;
	}

	void FrameExchange::requestStop(StopReason why) noexcept
	{
		{
			std::lock_guard<std::mutex> lock(mutex_);
			++stats_.stopRequests;
			if (!closing_)
			{
				closing_ = true;
				stopReason_ = why;
			}
			cancelQueuedLocked_(std::string("stop:") + stopReasonName(stopReason_));
		}
		// Stop and notify strictly outside the lock (C09).
		stopSource_.request_stop();
		cv_.notify_all();
	}

	QueueResult FrameExchange::join()
	{
		if (!closing()) requestStop(StopReason::Shutdown);
		if (consumerThread_.joinable()) consumerThread_.join();
		return QueueResult::success("joined");
	}

	ExchangeStats FrameExchange::stats() const
	{
		std::lock_guard<std::mutex> lock(mutex_);
		return stats_;
	}

	std::vector<Ticket> FrameExchange::acceptedTickets() const
	{
		std::lock_guard<std::mutex> lock(mutex_);
		std::vector<Ticket> out;
		out.reserve(tickets_.size());
		for (const auto& entry : tickets_) out.push_back(entry.second.ticket);
		std::sort(out.begin(), out.end(), [](const Ticket& a, const Ticket& b) { return a.publicationSeq < b.publicationSeq; });
		return out;
	}

	Lease FrameExchange::forgeLeaseForTest(std::size_t slot, std::uint64_t slotVersion, Ticket ticket)
	{
		return Lease(this, slot, slotVersion, ticket);
	}

	// ---- internals ----

	void FrameExchange::releaseLease_(std::size_t slot, std::uint64_t slotVersion) noexcept
	{
		if (slot >= kSlotCount) return;
		bool freed = false;
		{
			std::lock_guard<std::mutex> lock(mutex_);
			Slot& s = slots_[slot];
			if (s.stage == Stage::Building && s.slotVersion == slotVersion)
			{
				releaseBuildingSlotLocked_(slot);
				freed = true;
			}
		}
		if (freed) cv_.notify_all();
	}

	// Release a Building slot whose reservation never became a published
	// ticket: free it, count it abandoned, and give the publicationSeq back
	// when it is still the newest reservation (unpublished cancellation may
	// reuse publicationSeq; frameIds are never reused).
	void FrameExchange::releaseBuildingSlotLocked_(std::size_t index) noexcept
	{
		Slot& slot = slots_[index];
		const Id reserved = slot.ticket.publicationSeq;
		slot.stage = Stage::Free;
		++stats_.abandoned;
		if (nextPublicationSeq_ > config_.firstPublicationSeq && reserved + 1 == nextPublicationSeq_)
		{
			--nextPublicationSeq_;
		}
	}

	// A scene/surface epoch change invalidates Building leases from the old
	// epoch: their slots are released so the GT can acquire a new-epoch lease
	// immediately. The stale lease's publish is rejected with StaleEpoch.
	bool FrameExchange::invalidateBuildingForEpochLocked_(bool scene) noexcept
	{
		std::array<std::size_t, kSlotCount> stale{};
		std::size_t count = 0;
		for (std::size_t i = 0; i < kSlotCount; ++i)
		{
			const Slot& slot = slots_[i];
			if (slot.stage != Stage::Building) continue;
			const bool isStale = scene ? (slot.ticket.sceneEpoch != sceneEpoch_) : (slot.ticket.surfaceEpoch != surfaceEpoch_);
			if (isStale) stale[count++] = i;
		}
		// Highest reservation first so contiguous top reservations roll back
		// without leaving holes (kSlotCount is tiny: plain selection order).
		for (std::size_t a = 0; a < count; ++a)
		{
			std::size_t best = a;
			for (std::size_t b = a + 1; b < count; ++b)
			{
				if (slots_[stale[b]].ticket.publicationSeq > slots_[stale[best]].ticket.publicationSeq) best = b;
			}
			if (best != a) std::swap(stale[a], stale[best]);
		}
		for (std::size_t k = 0; k < count; ++k) releaseBuildingSlotLocked_(stale[k]);
		return count > 0;
	}

	bool FrameExchange::cancelQueuedLocked_(std::string reason, std::uint64_t* cancelledCount) noexcept
	{
		bool any = false;
		for (const std::size_t index : order_)
		{
			Slot& slot = slots_[index];
			if (slot.stage != Stage::Ready) continue;
			FrameReceipt receipt;
			receipt.ticket = slot.ticket;
			receipt.world = slot.packet.header.world;
			receipt.end = FrameEnd::Cancelled;
			receipt.statusOk = false;
			receipt.status = reason;
			receipt.completedAtNs = nowNs_();
			slot.receipt = std::move(receipt);
			slot.hasReceipt = true;
			slot.stage = Stage::Completed;
			++stats_.receipts;
			++stats_.cancelled;
			if (cancelledCount != nullptr) ++(*cancelledCount);
			any = true;
		}
		return any;
	}

	bool FrameExchange::cancelQueuedForEpochLocked_(bool scene, std::string reason) noexcept
	{
		bool any = false;
		for (const std::size_t index : order_)
		{
			Slot& slot = slots_[index];
			if (slot.stage != Stage::Ready) continue;
			const bool stale = scene ? (slot.ticket.sceneEpoch != sceneEpoch_) : (slot.ticket.surfaceEpoch != surfaceEpoch_);
			if (!stale) continue;
			FrameReceipt receipt;
			receipt.ticket = slot.ticket;
			receipt.world = slot.packet.header.world;
			receipt.end = FrameEnd::Cancelled;
			receipt.statusOk = false;
			receipt.status = reason;
			receipt.completedAtNs = nowNs_();
			slot.receipt = std::move(receipt);
			slot.hasReceipt = true;
			slot.stage = Stage::Completed;
			++stats_.receipts;
			++stats_.cancelled;
			any = true;
		}
		return any;
	}

	void FrameExchange::completeSlotLocked_(std::size_t index, const ConsumerResult& result, bool fatal) noexcept
	{
		Slot& slot = slots_[index];
		if (slot.stage != Stage::Executing) return;
		const bool validEnd = result.end == FrameEnd::Swapped || result.end == FrameEnd::Captured || result.end == FrameEnd::SkippedSurface || result.end == FrameEnd::Failed;
		FrameReceipt receipt;
		receipt.ticket = slot.ticket;
		receipt.world = slot.packet.header.world;
		receipt.end = validEnd ? result.end : FrameEnd::Failed;
		receipt.statusOk = receipt.end == FrameEnd::Failed ? false : result.statusOk;
		receipt.captureWritten = result.captureWritten;
		receipt.captureError = result.captureError;
		receipt.status = validEnd ? result.status : std::string("invalid consumer end");
		receipt.completedAtNs = nowNs_();
		if (receipt.end == FrameEnd::Swapped && result.hasSwapReturnedAtNs)
		{
			receipt.hasSwapReturnedAtNs = true;
			receipt.swapReturnedAtNs = result.swapReturnedAtNs;
		}
		slot.receipt = std::move(receipt);
		slot.hasReceipt = true;
		slot.stage = Stage::Completed;
		++stats_.receipts;
		switch (slot.receipt.end)
		{
		case FrameEnd::Swapped: ++stats_.swapped; break;
		case FrameEnd::Captured: ++stats_.captured; break;
		case FrameEnd::SkippedSurface: ++stats_.skippedSurface; break;
		case FrameEnd::Failed: ++stats_.failed; break;
		default: break;
		}
		if (fatal)
		{
			fatal_ = true;
			if (failureDetail_.empty()) failureDetail_ = slot.receipt.status;
			if (!closing_)
			{
				closing_ = true;
				stopReason_ = StopReason::ConsumerFailure;
			}
			cancelQueuedLocked_("consumer-failure");
		}
	}

	bool FrameExchange::collectOneLocked_(FrameReceipt& outReceipt, FramePacket& outDoomed) noexcept
	{
		if (order_.empty()) return false;
		const std::size_t index = order_.front();
		Slot& slot = slots_[index];
		if (slot.stage != Stage::Completed || !slot.hasReceipt) return false;
		outReceipt = slot.receipt;
		outDoomed = std::move(slot.packet);
		slot.packet = FramePacket{};
		slot.receipt = FrameReceipt{};
		slot.hasReceipt = false;
		slot.stage = Stage::Free;
		order_.pop_front();
		collected_.push_back(outReceipt);
		auto it = tickets_.find(outReceipt.ticket.frameId);
		if (it != tickets_.end()) it->second.collected = true;
		lastCollected_ = outReceipt.ticket;
		recentCollectedIds_.push_back(outReceipt.ticket.frameId);
		if (recentCollectedIds_.size() > 3)
		{
			tickets_.erase(recentCollectedIds_.front());
			recentCollectedIds_.pop_front();
		}
		++stats_.collected;
		if (outstanding_ > 0) --outstanding_;
		stats_.outstanding = outstanding_;
		return true;
	}

	bool FrameExchange::drainableTicketLocked_(const Ticket& ticket) const noexcept
	{
		const auto it = tickets_.find(ticket.frameId);
		if (it == tickets_.end()) return false;
		if (!(it->second.ticket == ticket)) return false;
		if (!it->second.collected) return true;
		return lastCollected_.has_value() && (*lastCollected_ == ticket);
	}

	bool FrameExchange::ticketCollectedLocked_(const Ticket& ticket) const noexcept
	{
		const auto it = tickets_.find(ticket.frameId);
		if (it == tickets_.end()) return false;
		return it->second.collected;
	}

	ConsumerResult FrameExchange::invokeConsumer_(const FramePacket& packet, const Ticket& ticket, std::stop_token token, bool* threw) noexcept
	{
		*threw = false;
		if (!consumer_)
		{
			ConsumerResult result;
			result.end = FrameEnd::Failed;
			result.status = "no consumer configured";
			return result;
		}
		try
		{
			return consumer_(packet, ticket, token);
		}
		catch (const std::exception& error)
		{
			*threw = true;
			ConsumerResult result;
			result.end = FrameEnd::Failed;
			result.status = std::string("consumer-exception: ") + error.what();
			return result;
		}
		catch (...)
		{
			*threw = true;
			ConsumerResult result;
			result.end = FrameEnd::Failed;
			result.status = "consumer-exception: unknown";
			return result;
		}
	}

	void FrameExchange::finishConsumerThread_() noexcept
	{
		if (!lifecycle_.threadExit) return;
		try
		{
			lifecycle_.threadExit();
		}
		catch (...)
		{
			std::lock_guard lock(mutex_);
			fatal_ = closing_ = true;
			if (failureDetail_.empty()) failureDetail_ = "owner exit threw";
		}
	}

	bool FrameExchange::serviceOwner(void (*call)(void*), void* payload)
	{
		if (!call || config_.mode != ExchangeMode::Threaded) return false;
		std::unique_lock lock(mutex_);
		if (fatal_ || closing_ || serviceBusy_) return false;
		serviceBusy_ = true;
		service_ = call;
		serviceData_ = payload;
		cv_.notify_all();
		const auto done = [this] { return !service_ || (!serviceRunning_ && (fatal_ || closing_)); };
		while (!cv_.wait_for(lock, std::chrono::milliseconds(1), done))
		{
			// A running call borrows the caller's stack. Never return on timeout.
			if (!lifecycle_.checkEvents) continue;
			lock.unlock();
			lifecycle_.checkEvents();
			lock.lock();
		}
		serviceBusy_ = false;
		const bool ran = !service_;
		service_ = nullptr;
		serviceData_ = nullptr;
		return ran && !fatal_;
	}

	void FrameExchange::consumerLoop_(std::stop_token token) noexcept
	{
		// M8 device handoff: the consumer thread is the device owner thread.
		// A failed start becomes a fatal exchange state so the producer never
		// waits forever for a handshake that will not come.
		if (lifecycle_.threadStart)
		{
			bool started = false;
			std::string why;
			try
			{
				started = lifecycle_.threadStart(why);
			}
			catch (const std::exception& error)
			{
				why = std::string("consumer-start-exception: ") + error.what();
			}
			catch (...)
			{
				why = "consumer-start-exception: unknown";
			}
			if (!started)
			{
				{
					std::lock_guard<std::mutex> lock(mutex_);
					fatal_ = true;
					closing_ = true;
					if (stopReason_ == StopReason::None) stopReason_ = StopReason::ConsumerFailure;
					failureDetail_ = why.empty() ? std::string("consumer thread start failed") : why;
					cancelQueuedLocked_(std::string("consumer-start-failed"));
				}
				stopSource_.request_stop();
				cv_.notify_all();
				finishConsumerThread_();
				return;
			}
		}
		for (;;)
		{
			std::size_t index = kNoSlot;
			Ticket ticket{};
			{
				std::unique_lock<std::mutex> lock(mutex_);
				if (fatal_ || closing_ || token.stop_requested()) break;
				if (firstReadyIndexLocked_() == kNoSlot)
				{
					if (service_)
					{
						serviceRunning_ = true;
						lock.unlock();
						bool failed = false;
						try { service_(serviceData_); } catch (...) { failed = true; }
						lock.lock();
						serviceRunning_ = false;
						service_ = nullptr;
						if (failed)
						{
							fatal_ = closing_ = true;
							stopReason_ = StopReason::ConsumerFailure;
							failureDetail_ = "owner service threw";
							cancelQueuedLocked_("owner failure");
						}
						cv_.notify_all();
						continue;
					}
					// C09: predicate wait. Predicate true only means "re-evaluate";
					// stop always wins over runnable work (decideWake checks the
					// token). Every place that requests the exchange stop first
					// sets closing_/fatal_ under the mutex and follows with
					// cv_.notify_all(), so the plain predicate sees every stop.
					// M9: do NOT use condition_variable_any::wait(lock, token, pred):
					// GCC 12 libstdc++ can deadlock between the stop callback
					// registered by that wait and stop_source::request_stop()
					// called from requestStop()/join() on another thread.
					cv_.wait(lock, [this, &token] { return fatal_ || closing_ || token.stop_requested() || service_ || firstReadyIndexLocked_() != kNoSlot; });
					const WakeDecision decision = decideWake(fatal_, token.stop_requested(), closing_, service_ || firstReadyIndexLocked_() != kNoSlot, false);
					if (decision != WakeDecision::Work) break;
					continue;
				}
				index = firstReadyIndexLocked_();
				Slot& slot = slots_[index];
				slot.stage = Stage::Executing;
				ticket = slot.ticket;
			}

			bool threw = false;
			const ConsumerResult result = invokeConsumer_(slots_[index].packet, ticket, token, &threw);
			{
				std::lock_guard<std::mutex> lock(mutex_);
				completeSlotLocked_(index, result, threw);
			}
			cv_.notify_all();
			if (threw)
			{
				stopSource_.request_stop();
				break;
			}
		}
		finishConsumerThread_();
	}

	void FrameExchange::runInline_(std::size_t index) noexcept
	{
		Ticket ticket{};
		{
			std::lock_guard<std::mutex> lock(mutex_);
			Slot& slot = slots_[index];
			// A Stop or epoch change between the accept point and here may
			// already have cancelled this Ready ticket; never revive it.
			if (slot.stage != Stage::Ready) return;
			slot.stage = Stage::Executing;
			ticket = slot.ticket;
		}
		bool threw = false;
		const ConsumerResult result = invokeConsumer_(slots_[index].packet, ticket, std::stop_token{}, &threw);
		{
			std::lock_guard<std::mutex> lock(mutex_);
			completeSlotLocked_(index, result, threw);
		}
		if (threw)
		{
			stopSource_.request_stop();
		}
		cv_.notify_all();
	}
}
