#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "../engine/frame/FrameExchange.h"
#include "../engine/frame/FrameTypes.h"

// M9-C (T19/T20): GT-side scene transaction and preview protocol core.
//
// The handoff is the pure-CPU authority the editor verification drives: it
// owns the authoritative GT scene document, its version gate (document
// generation, state revision, operation serial, projection version), the
// prepare / swap / abort transaction lifecycle of 09-editor-and-lifetime D,
// the preview token protocol (frozen formal clock, preview-only parameters,
// save/reopen of authoritative values only, F5 reload under preview), the
// first-Swapped pick gate inputs, old-generation receipt / GPU-stat archives
// and the per-generation resource ownership counters.
//
// It never touches GL, windows or threads: the verification harness (and the
// eventual editor wiring) feeds it real FrameExchange receipts and frozen
// frame descriptors, so every state transition here is deterministic and can
// be asserted byte for byte in single and threaded execution.
namespace GL_RUNTIME
{
	// Authoritative GT scene document content. Small value type with no
	// pointers or handles so every comparison (dirty, preview apply, undo) is
	// deterministic.
	struct SceneContent
	{
		double cameraDistance{ 12.0 };
		double cameraYaw{ 0.0 };
		double lightIntensity{ 1.0 };
		double exposure{ 1.0 };
		double objectScale{ 1.0 };
		std::uint64_t objectCount{ 8 };
		bool operator==(const SceneContent&) const = default;
	};

	std::uint64_t sceneContentHash(const SceneContent& content) noexcept;

	enum class HandoffCode
	{
		Ok,
		Stale,                // candidate base stamp no longer matches the document
		Invalid,              // unknown / consumed candidate or invalid operation
		Busy,                 // old-generation receipts still pending at the swap point
		Failed,               // injected prepare / save / reopen failure
		Duplicate,            // duplicate submit of the same candidate
		CommittedWithWarning, // swap happened, postCommit threw
		Quarantined,          // input / save is isolated after CommittedWithWarning
	};

	struct HandoffResult
	{
		HandoffCode code{ HandoffCode::Ok };
		bool ok{ false };
		std::string detail{};

		static HandoffResult success(std::string detail = {})
		{
			HandoffResult result;
			result.ok = true;
			result.detail = std::move(detail);
			return result;
		}
		static HandoffResult failure(HandoffCode c, std::string detail)
		{
			HandoffResult result;
			result.code = c;
			result.detail = std::move(detail);
			return result;
		}
	};

	enum class EditKind
	{
		CameraDistance,
		LightIntensity,
		Exposure,
		ObjectScale,
		ObjectCount,
	};

	struct EditOp
	{
		EditKind kind{ EditKind::CameraDistance };
		double value{ 0.0 };
	};

	// Post-swap hooks the swap point runs after the candidate is installed.
	// They model applyProjectionPlan / beginPlay / postCommit touching the
	// camera, lights and objects after the exchange point: the first full
	// packet of the generation is frozen afterwards, at the final stamp.
	struct CommitHooks
	{
		bool applyProjectionPlan{ false };
		bool beginPlay{ false };
		bool postCommit{ false };
		bool throwPostCommit{ false }; // postCommit throws -> CommittedWithWarning
	};

	// One frozen frame as seen by the handoff: the packet header values plus
	// the content hash frozen with it.
	struct FrozenFrame
	{
		std::uint64_t frameId{ 0 };
		GL_FRAME::Stamp stamp{};
		std::uint64_t contentHash{ 0 };
		std::uint64_t previewToken{ 0 };
		bool full{ false };
		bool firstOfGeneration{ false };
	};

	// One render follower (T20 switch-100): the generation and payload of the
	// last frame delivered to it. Only new-generation frames may update it.
	struct FollowerState
	{
		std::uint64_t generation{ 0 };
		std::uint64_t payload{ 0 };
		std::uint32_t accepted{ 0 };
		std::uint32_t rejected{ 0 };
	};

	class SceneHandoff
	{
	public:
		static constexpr std::size_t kFollowerCount = 9;
		static constexpr std::uint64_t kBlocksPerGeneration = 3;
		static constexpr std::uint64_t kProxiesPerGeneration = 1;

		SceneHandoff();

		// ---- authoritative document / version gate ----
		const SceneContent& content() const noexcept { return content_; }
		const GL_FRAME::Stamp& stamp() const noexcept { return stamp_; }
		std::uint64_t contentHash() const noexcept { return sceneContentHash(content_); }
		bool dirty() const noexcept { return contentHash() != savedHash_; }
		std::uint64_t documentGeneration() const noexcept { return stamp_.documentGeneration; }
		std::uint64_t formalTick() const noexcept { return formalTick_; }
		std::uint64_t previewTick() const noexcept { return previewTick_; }
		std::uint64_t savedTick() const noexcept { return savedTick_; }

		// ---- preview protocol ----
		bool previewActive() const noexcept { return previewActive_; }
		std::uint64_t previewToken() const noexcept { return previewToken_; }
		const SceneContent& previewContent() const noexcept { return previewContent_; }
		// A preview token is valid only while its preview is active; the token
		// is never reused, and cancel/apply/F5 confirmation invalidate it.
		bool previewTokenValid(std::uint64_t token) const noexcept;
		HandoffResult enterPreview(std::uint64_t& token);
		HandoffResult setPreviewParam(const EditOp& op);
		HandoffResult applyPreview();
		HandoffResult cancelPreview();

		// ---- editing (authoritative document) ----
		HandoffResult applyEdit(const EditOp& op);
		HandoffResult undo();
		HandoffResult redo();
		bool canUndo() const noexcept { return !undoStack_.empty(); }
		bool canRedo() const noexcept { return !redoStack_.empty(); }
		std::size_t undoDepth() const noexcept { return undoStack_.size(); }
		std::size_t redoDepth() const noexcept { return redoStack_.size(); }

		// ---- transaction lifecycle (prepare / swap / abort) ----
		// Stage a candidate from |candidateContent|. On success |candidateId|
		// is the unique key of the candidate and its base stamp is the current
		// document stamp. |fail| injects a preparation failure: the old document
		// is untouched and no resource stays allocated.
		HandoffResult prepare(const SceneContent& candidateContent, const std::string& action, std::uint64_t& candidateId, bool fail = false);
		// Swap point: re-reads the document stamp and rejects stale / duplicate
		// / unknown candidates. On success the new generation is installed; a
		// previous generation that still has receipts outstanding stays live
		// (retiring) and its resources are retired when its last receipt is
		// booked, so a late old receipt can never change the current result.
		// The post-swap hooks run after installation (possibly failing into
		// CommittedWithWarning, which keeps the new world and isolates input
		// until the next clean commit).
		HandoffResult commit(std::uint64_t candidateId, const CommitHooks& hooks = {});
		HandoffResult abort(std::uint64_t candidateId);

		// ---- F5 reload under preview ----
		// F5 stages a candidate from the authoritative document (never from
		// preview values); confirmation swaps to it and invalidates the preview
		// token, cancellation leaves the preview untouched.
		HandoffResult f5Stage(std::uint64_t& candidateId);
		HandoffResult f5Confirm(std::uint64_t candidateId);
		HandoffResult f5Cancel(std::uint64_t candidateId);

		// ---- clock ----
		// The formal clock advances on the GT; while a preview is active it is
		// frozen and the preview clock advances instead.
		HandoffResult advanceClock(std::uint64_t ticks);

		// ---- persistence ----
		// Saves the authoritative document. While a preview is active only the
		// authoritative content and the existing saved tick are persisted (the
		// preview values are never written and the saved tick does not move).
		// A failed save leaves hash, saved tick and dirty untouched.
		HandoffResult save(bool fail = false);
		// Loads the saved snapshot: ends any preview without applying its
		// values, restores the saved content and tick and clears dirty.
		HandoffResult reopen(bool fail = false);

		// ---- frames / receipts / pick gate ----
		// A frame is registered as issued after the exchange accepted it.
		// The first packet of a generation must be full and frozen at the final
		// stamp (after all post-swap hooks); a second "first" packet or a first
		// packet frozen at an older stamp is rejected. Preview frames must carry
		// the active preview token; normal frames must carry token 0.
		HandoffResult noteFrameIssued(std::uint64_t frameId, const GL_FRAME::Stamp& world, std::uint64_t previewToken, bool full,
			bool firstOfGeneration, FrozenFrame* frozen = nullptr);
		// Books one completed exchange receipt. Only Swapped + statusOk of the
		// current generation opens the first-swap gate; other ends never do.
		// Receipts of older generations are archived and never touch the current
		// generation's result (first-swap flag, delivered frame, counters); the
		// generation's resources retire once its last outstanding receipt is
		// booked. Receipts of preview frames never open the first-swap gate or
		// advance the delivered frame.
		HandoffResult recordReceipt(std::uint64_t frameId, const GL_FRAME::Stamp& world, GL_FRAME::FrameEnd end, bool statusOk,
			const std::string& status);
		// A late GPU statistic of an older generation is archived only.
		HandoffResult recordLateOldGenGpuStat(std::uint64_t generation, std::uint64_t frameId, double gpuMs);

		bool firstSwapDelivered() const noexcept { return firstSwapDelivered_; }
		bool firstPacketPending() const noexcept { return firstPacketPending_; }
		const FrozenFrame& firstPacket() const noexcept { return firstPacket_; }
		std::uint64_t generationPackets() const noexcept { return generationPackets_; }
		std::uint64_t lastDeliveredFrameId() const noexcept { return lastDeliveredFrameId_; }
		const GL_FRAME::Stamp& lastDeliveredStamp() const noexcept { return lastDeliveredStamp_; }
		bool quarantined() const noexcept { return quarantined_; }
		bool saveQuarantined() const noexcept { return saveQuarantined_; }

		// View the pick gate needs, derived from the current document state.
		// While a preview is active the formal host is frozen and input is
		// isolated; after CommittedWithWarning input stays isolated until the
		// next clean commit (and the first Swapped receipt of the new gen).
		struct PickGate
		{
			std::uint64_t documentGeneration{ 1 };
			std::uint64_t stateRevision{ 0 };
			std::uint64_t operationSerial{ 0 };
			std::uint64_t projectionVersion{ 0 };
			std::uint64_t sceneEpoch{ 1 };
			std::uint64_t surfaceEpoch{ 1 };
			bool firstSwapDelivered{ false };
			bool inputQuarantined{ false };
		};
		PickGate pickGate() const noexcept;

		// A focus target frozen for a generation / stamp. Valid only against
		// the current, non-preview, non-quarantined generation and stamp.
		struct FocusTarget
		{
			std::uint64_t generation{ 0 };
			GL_FRAME::Stamp stamp{};
			std::uint64_t objectId{ 0 };
		};
		HandoffResult validateFocusTarget(const FocusTarget& target) const;

		// ---- follower delivery (T20 switch-100) ----
		// Delivers one frame's payloads to the nine followers. Only a frame of
		// the current generation is accepted; older-generation frames are
		// rejected so no cross-generation ghost can reach a follower.
		bool deliverFollowerFrame(std::uint64_t frameGeneration, const std::array<std::uint64_t, kFollowerCount>& payloads);
		const std::array<FollowerState, kFollowerCount>& followers() const noexcept { return followers_; }
		std::size_t renderableFollowers() const noexcept;

		struct Stats
		{
			std::uint64_t generations{ 1 };
			std::uint64_t commits{ 0 };
			std::uint64_t committedWithWarning{ 0 };
			std::uint64_t duplicateCommits{ 0 };
			std::uint64_t staleRejects{ 0 };
			std::uint64_t busyRejects{ 0 };
			std::uint64_t prepareFailures{ 0 };
			std::uint64_t candidatesPrepared{ 0 };
			std::uint64_t candidatesActivated{ 0 };
			std::uint64_t candidatesAborted{ 0 };
			std::uint64_t candidatesDiscarded{ 0 };
			std::uint64_t quarantinesEntered{ 0 };
			std::uint64_t quarantinesCleared{ 0 };
			std::uint64_t previewsEntered{ 0 };
			std::uint64_t previewsApplied{ 0 };
			std::uint64_t previewsCancelled{ 0 };
			std::uint64_t previewsEndedByF5{ 0 };
			std::uint64_t previewParamChanges{ 0 };
			std::uint64_t previewTokensInvalidated{ 0 };
			std::uint64_t f5Staged{ 0 };
			std::uint64_t f5Cancelled{ 0 };
			std::uint64_t f5Confirmed{ 0 };
			std::uint64_t editsApplied{ 0 };
			std::uint64_t undoCount{ 0 };
			std::uint64_t redoCount{ 0 };
			std::uint64_t saves{ 0 };
			std::uint64_t saveFailures{ 0 };
			std::uint64_t reopens{ 0 };
			std::uint64_t reopenFailures{ 0 };
			std::uint64_t packetsIssued{ 0 };
			std::uint64_t swapped{ 0 };
			std::uint64_t cancelled{ 0 };
			std::uint64_t failed{ 0 };
			std::uint64_t nonSwapped{ 0 };
			std::uint64_t currentSwapped{ 0 };
			std::uint64_t currentNonSwapped{ 0 };
			std::uint64_t previewReceipts{ 0 };
			std::uint64_t previewSwapped{ 0 };
			std::uint64_t previewNonSwapped{ 0 };
			std::uint64_t firstSwaps{ 0 };
			std::uint64_t outstanding{ 0 };
			std::uint64_t lateOldSwapReceipts{ 0 };
			std::uint64_t archivedOldGpuStats{ 0 };
			std::uint64_t preparedDisplayed{ 0 };
			std::uint64_t blocksAllocated{ 0 };
			std::uint64_t blocksLive{ 0 };
			std::uint64_t blocksRetired{ 0 };
			std::uint64_t blocksPending{ 0 };
			std::uint64_t proxiesAllocated{ 0 };
			std::uint64_t proxiesLive{ 0 };
			std::uint64_t proxiesRetired{ 0 };
			std::uint64_t proxiesPending{ 0 };
			std::uint64_t ownersLive{ 0 };
			std::uint64_t ownersRegistered{ 0 };
			std::uint64_t ownersRetired{ 0 };
			std::uint64_t followersAccepted{ 0 };
			std::uint64_t followerRejections{ 0 };
			std::uint64_t crossGenerationRejections{ 0 };
			std::uint64_t blockedGhostFrames{ 0 };
		};
		const Stats& stats() const noexcept { return stats_; }
		// Resource / ownership conservation invariants hold at every point:
		// allocated == live + retired + pending for blocks and proxies, every
		// live generation owns exactly one block set and one proxy set
		// (registered == retired + live), the outstanding receipts match the
		// frames issued but not booked, and the prepared set was never
		// displayed. A superseded generation may stay live (retiring) until its
		// last receipt is booked, so ownersLive is transiently above one; the
		// steady state is ownersLive == 1.
		bool invariantsHold() const noexcept;

		struct OldArchive
		{
			std::uint64_t generation{ 0 };
			std::uint64_t lateSwapReceipts{ 0 };
			std::uint64_t gpuStats{ 0 };
			double lastGpuMs{ 0.0 };
		};
		const std::vector<OldArchive>& oldArchives() const noexcept { return archives_; }

	private:
		struct Candidate
		{
			enum class State : std::uint8_t
			{
				Prepared,
				Activated,
				Aborted,
				Stale,
			};
			std::uint64_t id{ 0 };
			SceneContent content{};
			GL_FRAME::Stamp baseStamp{};
			std::string action{};
			State state{ State::Prepared };
			bool f5{ false };
		};

		struct IssuedFrame
		{
			std::uint64_t frameId{ 0 };
			std::uint64_t generation{ 0 };
			GL_FRAME::Stamp stamp{};
			std::uint64_t previewToken{ 0 };
			bool full{ false };
			bool firstOfGeneration{ false };
			bool booked{ false };
		};

		struct LiveGeneration
		{
			std::uint64_t generation{ 0 };
			std::uint64_t outstanding{ 0 };
		};

		struct EditCommand
		{
			SceneContent before{};
			SceneContent after{};
			std::string label{};
		};

		Candidate* findCandidate(std::uint64_t id) noexcept;
		bool releasePendingResources();
		void trackGeneration(std::uint64_t generation);
		void retireGenerationIfIdle(std::uint64_t generation);
		void installCandidate(Candidate& candidate, bool f5Confirm);
		void runPostSwapHooks(const CommitHooks& hooks);

		SceneContent content_{};
		SceneContent savedContent_{};
		SceneContent previewContent_{};
		std::uint64_t savedHash_{ 0 };
		std::uint64_t savedTick_{ 0 };
		GL_FRAME::Stamp stamp_{ 1, 0, 0, 0 };

		std::uint64_t formalTick_{ 0 };
		std::uint64_t previewTick_{ 0 };
		bool previewActive_{ false };
		std::uint64_t previewToken_{ 0 };
		std::uint64_t nextPreviewToken_{ 0 };

		bool quarantined_{ false };
		bool saveQuarantined_{ false };

		bool firstSwapDelivered_{ false };
		bool deliveredSwappedValid_{ false };
		std::uint64_t lastDeliveredFrameId_{ 0 };
		GL_FRAME::Stamp lastDeliveredStamp_{};

		bool firstPacketPending_{ true };
		FrozenFrame firstPacket_{};
		std::uint64_t generationPackets_{ 0 };

		std::vector<EditCommand> undoStack_;
		std::vector<EditCommand> redoStack_;
		std::vector<Candidate> candidates_;
		std::uint64_t nextCandidateId_{ 0 };
		std::vector<IssuedFrame> issued_;
		std::vector<OldArchive> archives_;
		std::vector<LiveGeneration> liveGenerations_;
		std::array<FollowerState, kFollowerCount> followers_{};

		Stats stats_{};
	};
}
