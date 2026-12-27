#include "RuntimeSceneHandoff.h"

#include <cstring>
#include <utility>

// M9-C (T19/T20): pure-CPU GT scene transaction / preview protocol core.
// Everything here is deterministic: no GL, no threads, no clocks. The harness
// feeds it the frames and receipts produced by a real FrameExchange so the
// assertions cover the same swap / receipt / pick-gate state the editor will
// drive.

namespace GL_RUNTIME
{
	namespace
	{
		template <typename T>
		void hashBytes(std::uint64_t& hash, const T& value) noexcept
		{
			unsigned char bytes[sizeof(T)];
			std::memcpy(bytes, &value, sizeof(T));
			for (unsigned char byte : bytes)
			{
				hash ^= byte;
				hash *= 1099511628211ull;
			}
		}

		constexpr std::uint64_t kHashSeed = 1469598103934665603ull;
	}

	std::uint64_t sceneContentHash(const SceneContent& content) noexcept
	{
		std::uint64_t hash = kHashSeed;
		hashBytes(hash, content.cameraDistance);
		hashBytes(hash, content.cameraYaw);
		hashBytes(hash, content.lightIntensity);
		hashBytes(hash, content.exposure);
		hashBytes(hash, content.objectScale);
		hashBytes(hash, content.objectCount);
		return hash;
	}

	SceneHandoff::SceneHandoff()
	{
		savedContent_ = content_;
		savedHash_ = sceneContentHash(content_);
		savedTick_ = 0;

		// Generation 1 owns one block set and one proxy set.
		stats_.blocksAllocated = kBlocksPerGeneration;
		stats_.blocksLive = kBlocksPerGeneration;
		stats_.proxiesAllocated = kProxiesPerGeneration;
		stats_.proxiesLive = kProxiesPerGeneration;
		trackGeneration(1);
	}

	// ---- preview protocol ----

	bool SceneHandoff::previewTokenValid(std::uint64_t token) const noexcept
	{
		return previewActive_ && token != 0 && token == previewToken_;
	}

	HandoffResult SceneHandoff::enterPreview(std::uint64_t& token)
	{
		token = 0;
		if (quarantined_)
		{
			return HandoffResult::failure(HandoffCode::Quarantined, "input-quarantined");
		}
		if (previewActive_)
		{
			return HandoffResult::failure(HandoffCode::Invalid, "preview-already-active");
		}
		previewActive_ = true;
		previewToken_ = ++nextPreviewToken_;
		previewTick_ = 0;
		previewContent_ = content_;
		++stats_.previewsEntered;
		token = previewToken_;
		return HandoffResult::success("preview-entered");
	}

	HandoffResult SceneHandoff::setPreviewParam(const EditOp& op)
	{
		if (!previewActive_)
		{
			return HandoffResult::failure(HandoffCode::Invalid, "no-preview");
		}
		SceneContent next = previewContent_;
		switch (op.kind)
		{
		case EditKind::CameraDistance:
			next.cameraDistance = op.value;
			break;
		case EditKind::LightIntensity:
			next.lightIntensity = op.value;
			break;
		case EditKind::Exposure:
			next.exposure = op.value;
			break;
		case EditKind::ObjectScale:
			next.objectScale = op.value;
			break;
		case EditKind::ObjectCount:
			next.objectCount = op.value <= 0.0 ? 0ull : static_cast<std::uint64_t>(op.value + 0.5);
			break;
		}
		if (next == previewContent_)
		{
			return HandoffResult::success("preview-unchanged");
		}
		previewContent_ = next;
		++stats_.previewParamChanges;
		return HandoffResult::success("preview-param");
	}

	HandoffResult SceneHandoff::applyPreview()
	{
		if (!previewActive_)
		{
			return HandoffResult::failure(HandoffCode::Invalid, "no-preview");
		}
		if (quarantined_)
		{
			return HandoffResult::failure(HandoffCode::Quarantined, "input-quarantined");
		}
		const bool changed = previewContent_ != content_;
		if (changed)
		{
			EditCommand command;
			command.before = content_;
			command.after = previewContent_;
			command.label = "preview-apply";
			undoStack_.push_back(std::move(command));
			redoStack_.clear();

			// Applying the preview is one authoritative edit: stateRevision
			// moves exactly once for the whole preview.
			content_ = previewContent_;
			++stamp_.stateRevision;
			++stamp_.operationSerial;
			++stats_.editsApplied;
		}
		previewActive_ = false;
		previewToken_ = 0;
		previewTick_ = 0;
		previewContent_ = content_;
		++stats_.previewTokensInvalidated;
		++stats_.previewsApplied;
		return HandoffResult::success(changed ? "preview-applied" : "preview-applied-no-change");
	}

	HandoffResult SceneHandoff::cancelPreview()
	{
		if (!previewActive_)
		{
			return HandoffResult::failure(HandoffCode::Invalid, "no-preview");
		}
		previewActive_ = false;
		previewToken_ = 0;
		previewTick_ = 0;
		previewContent_ = content_;
		++stats_.previewTokensInvalidated;
		++stats_.previewsCancelled;
		return HandoffResult::success("preview-cancelled");
	}

	// ---- editing ----

	HandoffResult SceneHandoff::applyEdit(const EditOp& op)
	{
		if (previewActive_)
		{
			return HandoffResult::failure(HandoffCode::Invalid, "preview-active");
		}
		if (quarantined_)
		{
			return HandoffResult::failure(HandoffCode::Quarantined, "input-quarantined");
		}
		SceneContent next = content_;
		switch (op.kind)
		{
		case EditKind::CameraDistance:
			next.cameraDistance = op.value;
			break;
		case EditKind::LightIntensity:
			next.lightIntensity = op.value;
			break;
		case EditKind::Exposure:
			next.exposure = op.value;
			break;
		case EditKind::ObjectScale:
			next.objectScale = op.value;
			break;
		case EditKind::ObjectCount:
			next.objectCount = op.value <= 0.0 ? 0ull : static_cast<std::uint64_t>(op.value + 0.5);
			break;
		}
		if (next == content_)
		{
			return HandoffResult::success("edit-unchanged");
		}
		EditCommand command;
		command.before = content_;
		command.after = next;
		command.label = "edit";
		undoStack_.push_back(std::move(command));
		redoStack_.clear();
		content_ = next;
		++stamp_.stateRevision;
		++stamp_.operationSerial;
		++stats_.editsApplied;
		return HandoffResult::success("edited");
	}

	HandoffResult SceneHandoff::undo()
	{
		if (previewActive_)
		{
			return HandoffResult::failure(HandoffCode::Invalid, "preview-active");
		}
		if (undoStack_.empty())
		{
			return HandoffResult::failure(HandoffCode::Invalid, "undo-empty");
		}
		EditCommand command = std::move(undoStack_.back());
		undoStack_.pop_back();
		content_ = command.before;
		redoStack_.push_back(std::move(command));
		++stamp_.stateRevision;
		++stamp_.operationSerial;
		++stats_.undoCount;
		return HandoffResult::success("undone");
	}

	HandoffResult SceneHandoff::redo()
	{
		if (previewActive_)
		{
			return HandoffResult::failure(HandoffCode::Invalid, "preview-active");
		}
		if (redoStack_.empty())
		{
			return HandoffResult::failure(HandoffCode::Invalid, "redo-empty");
		}
		EditCommand command = std::move(redoStack_.back());
		redoStack_.pop_back();
		content_ = command.after;
		undoStack_.push_back(std::move(command));
		++stamp_.stateRevision;
		++stamp_.operationSerial;
		++stats_.redoCount;
		return HandoffResult::success("redone");
	}

	// ---- transaction lifecycle ----

	SceneHandoff::Candidate* SceneHandoff::findCandidate(std::uint64_t id) noexcept
	{
		for (Candidate& candidate : candidates_)
		{
			if (candidate.id == id)
			{
				return &candidate;
			}
		}
		return nullptr;
	}

	bool SceneHandoff::releasePendingResources()
	{
		if (stats_.blocksPending == 0 && stats_.proxiesPending == 0)
		{
			return false;
		}
		stats_.blocksRetired += stats_.blocksPending;
		stats_.blocksPending = 0;
		stats_.proxiesRetired += stats_.proxiesPending;
		stats_.proxiesPending = 0;
		return true;
	}

	void SceneHandoff::trackGeneration(std::uint64_t generation)
	{
		liveGenerations_.push_back(LiveGeneration{ generation, 0 });
		++stats_.ownersRegistered;
		++stats_.ownersLive;
	}

	void SceneHandoff::retireGenerationIfIdle(std::uint64_t generation)
	{
		for (auto it = liveGenerations_.begin(); it != liveGenerations_.end(); ++it)
		{
			if (it->generation != generation || it->outstanding != 0)
			{
				continue;
			}
			stats_.blocksLive -= kBlocksPerGeneration;
			stats_.blocksRetired += kBlocksPerGeneration;
			stats_.proxiesLive -= kProxiesPerGeneration;
			stats_.proxiesRetired += kProxiesPerGeneration;
			--stats_.ownersLive;
			++stats_.ownersRetired;
			liveGenerations_.erase(it);
			return;
		}
	}

	HandoffResult SceneHandoff::prepare(const SceneContent& candidateContent, const std::string& action, std::uint64_t& candidateId, bool fail)
	{
		candidateId = 0;
		if (stats_.blocksPending) return HandoffResult::failure(HandoffCode::Busy, "candidate-pending");
		++stats_.candidatesPrepared;
		if (fail)
		{
			// Injected preparation failure: the old document is untouched and
			// no resource stays allocated (the pending allocation is dropped
			// before it is ever counted as live).
			++stats_.prepareFailures;
			++stats_.candidatesDiscarded;
			return HandoffResult::failure(HandoffCode::Failed, "prepare-failed");
		}

		Candidate candidate;
		candidate.id = ++nextCandidateId_;
		candidate.content = candidateContent;
		candidate.baseStamp = stamp_;
		candidate.action = action;
		candidate.state = Candidate::State::Prepared;
		candidate.f5 = false;
		candidates_.clear();
		candidates_.push_back(std::move(candidate));

		// The candidate owns a pending block / proxy set until it is activated
		// or discarded.
		stats_.blocksPending += kBlocksPerGeneration;
		stats_.blocksAllocated += kBlocksPerGeneration;
		stats_.proxiesPending += kProxiesPerGeneration;
		stats_.proxiesAllocated += kProxiesPerGeneration;

		candidateId = candidates_.back().id;
		return HandoffResult::success("prepared");
	}

	void SceneHandoff::runPostSwapHooks(const CommitHooks& hooks)
	{
		if (hooks.applyProjectionPlan)
		{
			// The projection plan moves the camera after the swap point: the
			// first packet must be frozen at this final stamp.
			content_.cameraDistance += 0.25;
			content_.cameraYaw += 5.0;
			++stamp_.projectionVersion;
			++stamp_.stateRevision;
			++stamp_.operationSerial;
		}
		if (hooks.beginPlay)
		{
			content_.lightIntensity += 0.5;
			content_.objectScale *= 1.1;
			++stamp_.stateRevision;
			++stamp_.operationSerial;
		}
		if (hooks.postCommit)
		{
			content_.objectCount += 1;
			++stamp_.stateRevision;
			++stamp_.operationSerial;
		}
	}

	void SceneHandoff::installCandidate(Candidate& candidate, bool f5Confirm)
	{
		const SceneContent installed = candidate.content;
		const GL_FRAME::Stamp base = candidate.baseStamp;

		// The candidate's pending set becomes the new generation's live set.
		// The old generation retires now only if it has no receipt left
		// outstanding; otherwise it stays live (retiring) and is retired when
		// its last receipt is booked.
		retireGenerationIfIdle(stamp_.documentGeneration);
		stats_.blocksPending -= kBlocksPerGeneration;
		stats_.blocksLive += kBlocksPerGeneration;
		stats_.proxiesPending -= kProxiesPerGeneration;
		stats_.proxiesLive += kProxiesPerGeneration;
		++stamp_.documentGeneration;
		stamp_.stateRevision = base.stateRevision;
		stamp_.operationSerial = base.operationSerial;
		stamp_.projectionVersion = base.projectionVersion;
		content_ = installed;
		trackGeneration(stamp_.documentGeneration);

		candidate.state = Candidate::State::Activated;
		++stats_.candidatesActivated;
		++stats_.generations;

		// The new generation starts behind the first-swap gate; no packet of
		// it has been displayed yet.
		firstSwapDelivered_ = false;
		deliveredSwappedValid_ = false;
		lastDeliveredFrameId_ = 0;
		lastDeliveredStamp_ = GL_FRAME::Stamp{};
		firstPacketPending_ = true;
		firstPacket_ = FrozenFrame{};
		generationPackets_ = 0;
		firstPacketPending_ = true;

		// Followers that still carry an older generation are ghosts the switch
		// keeps from rendering until they receive new-generation data.
		for (const FollowerState& follower : followers_)
		{
			if (follower.generation != stamp_.documentGeneration)
			{
				++stats_.blockedGhostFrames;
			}
		}

		if (!f5Confirm)
		{
			++stats_.commits;
		}
	}

	HandoffResult SceneHandoff::commit(std::uint64_t candidateId, const CommitHooks& hooks)
	{
		Candidate* candidate = findCandidate(candidateId);
		if (candidate == nullptr)
		{
			return HandoffResult::failure(HandoffCode::Invalid, "unknown-candidate");
		}
		if (candidate->state == Candidate::State::Activated)
		{
			++stats_.duplicateCommits;
			return HandoffResult::failure(HandoffCode::Duplicate, "duplicate-submit");
		}
		if (candidate->state != Candidate::State::Prepared)
		{
			return HandoffResult::failure(HandoffCode::Invalid, "candidate-not-prepared");
		}
		if (!(candidate->baseStamp == stamp_))
		{
			// Something edited the document while the candidate was being
			// prepared: the swap point re-reads the stamp and refuses the
			// stale candidate.
			candidate->state = Candidate::State::Stale;
			++stats_.staleRejects;
			++stats_.candidatesDiscarded;
			releasePendingResources();
			return HandoffResult::failure(HandoffCode::Stale, "base-stamp-changed");
		}
		const bool wasQuarantined = quarantined_;
		installCandidate(*candidate, false);

		runPostSwapHooks(hooks);

		if (hooks.postCommit && hooks.throwPostCommit)
		{
			// The swap happened but postCommit threw: the new world stays,
			// input and save are isolated until the next clean commit.
			++stats_.committedWithWarning;
			++stats_.quarantinesEntered;
			quarantined_ = true;
			saveQuarantined_ = true;
			return HandoffResult::failure(HandoffCode::CommittedWithWarning, "post-commit-exception");
		}

		if (wasQuarantined)
		{
			// A clean commit ends the isolation entered by an earlier warning.
			quarantined_ = false;
			saveQuarantined_ = false;
			++stats_.quarantinesCleared;
		}
		return HandoffResult::success("committed");
	}

	HandoffResult SceneHandoff::abort(std::uint64_t candidateId)
	{
		Candidate* candidate = findCandidate(candidateId);
		if (candidate == nullptr)
		{
			return HandoffResult::failure(HandoffCode::Invalid, "unknown-candidate");
		}
		if (candidate->state != Candidate::State::Prepared)
		{
			return HandoffResult::failure(HandoffCode::Invalid, "candidate-not-prepared");
		}
		candidate->state = Candidate::State::Aborted;
		++stats_.candidatesAborted;
		releasePendingResources();
		return HandoffResult::success("aborted");
	}

	// ---- F5 reload under preview ----

	HandoffResult SceneHandoff::f5Stage(std::uint64_t& candidateId)
	{
		candidateId = 0;
		if (stats_.blocksPending) return HandoffResult::failure(HandoffCode::Busy, "candidate-pending");
		if (quarantined_)
		{
			return HandoffResult::failure(HandoffCode::Quarantined, "input-quarantined");
		}
		// The reload candidate is built from the authoritative document, never
		// from the staged preview values: F5 discards the preview.
		SceneContent reloaded = content_;
		reloaded.cameraYaw += 45.0;
		reloaded.objectScale *= 1.5;
		reloaded.objectCount += 4;

		Candidate candidate;
		candidate.id = ++nextCandidateId_;
		candidate.content = reloaded;
		candidate.baseStamp = stamp_;
		candidate.action = "f5-reload";
		candidate.state = Candidate::State::Prepared;
		candidate.f5 = true;
		candidates_.clear();
		candidates_.push_back(std::move(candidate));

		stats_.blocksPending += kBlocksPerGeneration;
		stats_.blocksAllocated += kBlocksPerGeneration;
		stats_.proxiesPending += kProxiesPerGeneration;
		stats_.proxiesAllocated += kProxiesPerGeneration;
		++stats_.f5Staged;

		candidateId = candidates_.back().id;
		return HandoffResult::success("f5-staged");
	}

	HandoffResult SceneHandoff::f5Cancel(std::uint64_t candidateId)
	{
		Candidate* candidate = findCandidate(candidateId);
		if (candidate == nullptr || !candidate->f5)
		{
			return HandoffResult::failure(HandoffCode::Invalid, "unknown-f5-candidate");
		}
		if (candidate->state != Candidate::State::Prepared)
		{
			return HandoffResult::failure(HandoffCode::Invalid, "f5-candidate-not-prepared");
		}
		candidate->state = Candidate::State::Aborted;
		++stats_.candidatesAborted;
		++stats_.f5Cancelled;
		releasePendingResources();
		// The preview stays active with the same token and the same values.
		return HandoffResult::success("f5-cancelled");
	}

	HandoffResult SceneHandoff::f5Confirm(std::uint64_t candidateId)
	{
		Candidate* candidate = findCandidate(candidateId);
		if (candidate == nullptr || !candidate->f5)
		{
			return HandoffResult::failure(HandoffCode::Invalid, "unknown-f5-candidate");
		}
		if (candidate->state == Candidate::State::Activated)
		{
			++stats_.duplicateCommits;
			return HandoffResult::failure(HandoffCode::Duplicate, "duplicate-submit");
		}
		if (candidate->state != Candidate::State::Prepared)
		{
			return HandoffResult::failure(HandoffCode::Invalid, "f5-candidate-not-prepared");
		}
		if (!(candidate->baseStamp == stamp_))
		{
			candidate->state = Candidate::State::Stale;
			++stats_.staleRejects;
			++stats_.candidatesDiscarded;
			releasePendingResources();
			return HandoffResult::failure(HandoffCode::Stale, "base-stamp-changed");
		}
		const bool wasPreview = previewActive_;
		const bool wasQuarantined = quarantined_;
		installCandidate(*candidate, true);

		// F5 confirmation ends the preview: its token is invalidated, its
		// values never reach the new generation, and old preview frames can no
		// longer be issued.
		previewActive_ = false;
		previewToken_ = 0;
		previewTick_ = 0;
		previewContent_ = content_;
		++stats_.previewTokensInvalidated;
		if (wasPreview)
		{
			++stats_.previewsEndedByF5;
		}
		++stats_.f5Confirmed;
		if (wasQuarantined)
		{
			quarantined_ = false;
			saveQuarantined_ = false;
			++stats_.quarantinesCleared;
		}
		return HandoffResult::success("f5-confirmed");
	}

	// ---- clock ----

	HandoffResult SceneHandoff::advanceClock(std::uint64_t ticks)
	{
		if (previewActive_)
		{
			previewTick_ += ticks;
		}
		else
		{
			formalTick_ += ticks;
		}
		return HandoffResult::success("clock");
	}

	// ---- persistence ----

	HandoffResult SceneHandoff::save(bool fail)
	{
		if (saveQuarantined_)
		{
			return HandoffResult::failure(HandoffCode::Quarantined, "save-quarantined");
		}
		if (fail)
		{
			// A failed save leaves hash, saved tick and dirty untouched.
			++stats_.saveFailures;
			return HandoffResult::failure(HandoffCode::Failed, "save-failed");
		}
		// While a preview is active only the authoritative content and the
		// existing saved tick are persisted; preview values never are.
		savedContent_ = content_;
		savedHash_ = sceneContentHash(content_);
		if (!previewActive_)
		{
			savedTick_ = formalTick_;
		}
		++stats_.saves;
		return HandoffResult::success("saved");
	}

	HandoffResult SceneHandoff::reopen(bool fail)
	{
		if (fail)
		{
			++stats_.reopenFailures;
			return HandoffResult::failure(HandoffCode::Failed, "reopen-failed");
		}

		// Reopening ends any preview without applying its values.
		if (previewActive_)
		{
			previewActive_ = false;
			previewToken_ = 0;
			previewTick_ = 0;
			++stats_.previewTokensInvalidated;
			previewContent_ = content_;
		}

		// The loaded snapshot is a new generation through the same swap path:
		// old resources retire, the new document owns fresh live resources,
		// the first-swap gate behind it closes again and command history of
		// the old document is dropped.
		retireGenerationIfIdle(stamp_.documentGeneration);
		stats_.blocksAllocated += kBlocksPerGeneration;
		stats_.blocksLive += kBlocksPerGeneration;
		stats_.proxiesAllocated += kProxiesPerGeneration;
		stats_.proxiesLive += kProxiesPerGeneration;
		++stamp_.documentGeneration;
		stamp_.stateRevision = 0;
		stamp_.operationSerial = 0;
		stamp_.projectionVersion = 0;
		content_ = savedContent_;
		formalTick_ = savedTick_;
		undoStack_.clear();
		redoStack_.clear();
		trackGeneration(stamp_.documentGeneration);
		++stats_.generations;
		++stats_.reopens;

		firstSwapDelivered_ = false;
		deliveredSwappedValid_ = false;
		lastDeliveredFrameId_ = 0;
		lastDeliveredStamp_ = GL_FRAME::Stamp{};
		firstPacketPending_ = true;
		firstPacket_ = FrozenFrame{};
		generationPackets_ = 0;
		for (const FollowerState& follower : followers_)
		{
			if (follower.generation != stamp_.documentGeneration)
			{
				++stats_.blockedGhostFrames;
			}
		}
		if (quarantined_)
		{
			quarantined_ = false;
			saveQuarantined_ = false;
			++stats_.quarantinesCleared;
		}
		return HandoffResult::success("reopened");
	}

	// ---- frames / receipts / pick gate ----

	HandoffResult SceneHandoff::noteFrameIssued(std::uint64_t frameId, const GL_FRAME::Stamp& world, std::uint64_t previewToken, bool full,
		bool firstOfGeneration, FrozenFrame* frozen)
	{
		if (world.documentGeneration != stamp_.documentGeneration)
		{
			return HandoffResult::failure(HandoffCode::Stale, "stale-generation");
		}
		if (firstOfGeneration)
		{
			if (previewActive_)
			{
				// The first packet of a generation must show the authoritative
				// world, never preview content.
				return HandoffResult::failure(HandoffCode::Invalid, "first-packet-preview");
			}
			if (!full)
			{
				return HandoffResult::failure(HandoffCode::Invalid, "first-packet-not-full");
			}
			if (!firstPacketPending_)
			{
				return HandoffResult::failure(HandoffCode::Invalid, "first-packet-duplicate");
			}
			if (!(world == stamp_))
			{
				return HandoffResult::failure(HandoffCode::Invalid, "first-packet-not-final");
			}
		}
		if (previewActive_)
		{
			if (previewToken == 0 || previewToken != previewToken_)
			{
				return HandoffResult::failure(HandoffCode::Invalid, "stale-preview-token");
			}
			if (!(world == stamp_))
			{
				return HandoffResult::failure(HandoffCode::Invalid, "preview-stamp-mismatch");
			}
		}
		else
		{
			if (previewToken != 0)
			{
				return HandoffResult::failure(HandoffCode::Invalid, "stale-preview-token");
			}
			if (!(world == stamp_))
			{
				return HandoffResult::failure(HandoffCode::Invalid, "stamp-mismatch");
			}
		}

		IssuedFrame issued;
		issued.frameId = frameId;
		issued.generation = stamp_.documentGeneration;
		issued.stamp = world;
		issued.previewToken = previewToken;
		issued.full = full;
		issued.firstOfGeneration = firstOfGeneration;
		issued.booked = false;
		issued_.push_back(issued);
		for (LiveGeneration& entry : liveGenerations_)
		{
			if (entry.generation == issued.generation)
			{
				++entry.outstanding;
				break;
			}
		}

		FrozenFrame frame;
		frame.frameId = frameId;
		frame.stamp = world;
		frame.contentHash = sceneContentHash(previewActive_ ? previewContent_ : content_);
		frame.previewToken = previewToken;
		frame.full = full;
		frame.firstOfGeneration = firstOfGeneration;

		++stats_.packetsIssued;
		++stats_.outstanding;
		if (firstOfGeneration)
		{
			firstPacket_ = frame;
			firstPacketPending_ = false;
			generationPackets_ = 1;
		}
		else
		{
			++generationPackets_;
		}
		if (frozen != nullptr)
		{
			*frozen = frame;
		}
		return HandoffResult::success(firstOfGeneration ? "first-packet" : "packet");
	}

	HandoffResult SceneHandoff::recordReceipt(std::uint64_t frameId, const GL_FRAME::Stamp& world, GL_FRAME::FrameEnd end, bool statusOk,
		const std::string& status)
	{
		(void)status;
		IssuedFrame* frame = nullptr;
		for (IssuedFrame& candidate : issued_)
		{
			if (candidate.frameId == frameId && !candidate.booked)
			{
				frame = &candidate;
				break;
			}
		}
		if (frame == nullptr)
		{
			return HandoffResult::failure(HandoffCode::Invalid, "unknown-ticket");
		}
		frame->booked = true;
		if (stats_.outstanding > 0)
		{
			--stats_.outstanding;
		}
		for (LiveGeneration& entry : liveGenerations_)
		{
			if (entry.generation == frame->generation)
			{
				if (entry.outstanding > 0)
				{
					--entry.outstanding;
				}
				break;
			}
		}

		if (frame->generation != stamp_.documentGeneration)
		{
			// A receipt of an older generation arrived after the swap: archive
			// it only. It must not touch the current generation's first-swap
			// gate, delivered frame or counters.
			++stats_.lateOldSwapReceipts;
			OldArchive* archive = nullptr;
			for (OldArchive& entry : archives_)
			{
				if (entry.generation == frame->generation)
				{
					archive = &entry;
					break;
				}
			}
			if (archive == nullptr)
			{
				OldArchive entry;
				entry.generation = frame->generation;
				archives_.push_back(entry);
				archive = &archives_.back();
			}
			++archive->lateSwapReceipts;
			retireGenerationIfIdle(frame->generation);
			return HandoffResult::success("archived-old-receipt");
		}

		if (frame->previewToken != 0)
		{
			// A preview frame's receipt is not an authoritative delivery: it
			// never opens the first-swap gate and never advances the delivered
			// frame.
			++stats_.previewReceipts;
			if (end == GL_FRAME::FrameEnd::Swapped && statusOk)
			{
				++stats_.previewSwapped;
			}
			else
			{
				++stats_.previewNonSwapped;
			}
			return HandoffResult::success(end == GL_FRAME::FrameEnd::Swapped && statusOk ? "preview-swapped" : "preview-non-swapped");
		}

		if (end == GL_FRAME::FrameEnd::Swapped && statusOk)
		{
			++stats_.swapped;
			++stats_.currentSwapped;
			firstSwapDelivered_ = true;
			if (!deliveredSwappedValid_)
			{
				++stats_.firstSwaps;
				deliveredSwappedValid_ = true;
			}
			lastDeliveredFrameId_ = frameId;
			lastDeliveredStamp_ = world;
			return HandoffResult::success("swapped");
		}
		if (end == GL_FRAME::FrameEnd::Cancelled)
		{
			++stats_.cancelled;
			++stats_.currentNonSwapped;
			return HandoffResult::success("cancelled");
		}
		if (end == GL_FRAME::FrameEnd::Failed)
		{
			++stats_.failed;
			++stats_.currentNonSwapped;
			return HandoffResult::success("failed");
		}
		++stats_.nonSwapped;
		++stats_.currentNonSwapped;
		return HandoffResult::success("non-swapped");
	}

	HandoffResult SceneHandoff::recordLateOldGenGpuStat(std::uint64_t generation, std::uint64_t frameId, double gpuMs)
	{
		(void)frameId;
		if (generation >= stamp_.documentGeneration)
		{
			return HandoffResult::failure(HandoffCode::Invalid, "not-old-generation");
		}
		OldArchive* archive = nullptr;
		for (OldArchive& entry : archives_)
		{
			if (entry.generation == generation)
			{
				archive = &entry;
				break;
			}
		}
		if (archive == nullptr)
		{
			OldArchive entry;
			entry.generation = generation;
			archives_.push_back(entry);
			archive = &archives_.back();
		}
		++archive->gpuStats;
		archive->lastGpuMs = gpuMs;
		++stats_.archivedOldGpuStats;
		return HandoffResult::success("archived-old-gpu");
	}

	SceneHandoff::PickGate SceneHandoff::pickGate() const noexcept
	{
		PickGate gate;
		gate.documentGeneration = stamp_.documentGeneration;
		gate.stateRevision = stamp_.stateRevision;
		gate.operationSerial = stamp_.operationSerial;
		gate.projectionVersion = stamp_.projectionVersion;
		gate.sceneEpoch = stamp_.documentGeneration;
		gate.surfaceEpoch = 1;
		gate.firstSwapDelivered = firstSwapDelivered_ && !previewActive_;
		gate.inputQuarantined = quarantined_ || previewActive_;
		return gate;
	}

	HandoffResult SceneHandoff::validateFocusTarget(const FocusTarget& target) const
	{
		if (previewActive_)
		{
			return HandoffResult::failure(HandoffCode::Invalid, "preview-active");
		}
		if (quarantined_)
		{
			return HandoffResult::failure(HandoffCode::Quarantined, "input-quarantined");
		}
		if (target.generation != stamp_.documentGeneration)
		{
			return HandoffResult::failure(HandoffCode::Stale, "document-generation");
		}
		if (!(target.stamp == stamp_))
		{
			return HandoffResult::failure(HandoffCode::Stale, "stamp-mismatch");
		}
		return HandoffResult::success("focus-ok");
	}

	// ---- follower delivery ----

	bool SceneHandoff::deliverFollowerFrame(std::uint64_t frameGeneration, const std::array<std::uint64_t, kFollowerCount>& payloads)
	{
		if (previewActive_ || frameGeneration != stamp_.documentGeneration)
		{
			++stats_.crossGenerationRejections;
			++stats_.followerRejections;
			for (FollowerState& follower : followers_)
			{
				++follower.rejected;
			}
			return false;
		}
		for (std::size_t index = 0; index < kFollowerCount; ++index)
		{
			followers_[index].generation = frameGeneration;
			followers_[index].payload = payloads[index];
			++followers_[index].accepted;
		}
		stats_.followersAccepted += kFollowerCount;
		return true;
	}

	std::size_t SceneHandoff::renderableFollowers() const noexcept
	{
		if (previewActive_)
		{
			return 0;
		}
		std::size_t count = 0;
		for (const FollowerState& follower : followers_)
		{
			if (follower.generation == stamp_.documentGeneration)
			{
				++count;
			}
		}
		return count;
	}

	bool SceneHandoff::invariantsHold() const noexcept
	{
		if (stats_.blocksAllocated != stats_.blocksLive + stats_.blocksRetired + stats_.blocksPending)
		{
			return false;
		}
		if (stats_.proxiesAllocated != stats_.proxiesLive + stats_.proxiesRetired + stats_.proxiesPending)
		{
			return false;
		}
		if (stats_.blocksLive != kBlocksPerGeneration * static_cast<std::uint64_t>(liveGenerations_.size()))
		{
			return false;
		}
		if (stats_.proxiesLive != kProxiesPerGeneration * static_cast<std::uint64_t>(liveGenerations_.size()))
		{
			return false;
		}
		if (stats_.ownersLive != static_cast<std::uint64_t>(liveGenerations_.size()) || stats_.ownersLive == 0)
		{
			return false;
		}
		if (stats_.ownersRegistered != stats_.ownersRetired + stats_.ownersLive)
		{
			return false;
		}
		std::uint64_t outstanding = 0;
		bool currentLive = false;
		for (const LiveGeneration& entry : liveGenerations_)
		{
			outstanding += entry.outstanding;
			if (entry.generation == stamp_.documentGeneration)
			{
				currentLive = true;
			}
		}
		if (outstanding != stats_.outstanding || !currentLive)
		{
			return false;
		}
		if (stats_.preparedDisplayed != 0)
		{
			return false;
		}
		return true;
	}
}
