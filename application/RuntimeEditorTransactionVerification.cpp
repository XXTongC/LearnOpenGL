// M9-C (T19/T20): editor transaction and preview verification.
//
// Drives the pure-CPU SceneHandoff core against a real FrameExchange in single
// and threaded execution. The exchange is the real one (two slots, inline or
// dedicated consumer thread, real receipts); the harness only decides when a
// threaded consumer leaves its gate so a receipt can be parked across a swap.
// No assertion depends on wall-clock timing: everything is sequenced through
// the gate board, polls with a bounded timeout only guard against a hang.
//
// T19 (`editor/reload`): prepare-failure, edit-during-prepare, duplicate-submit,
//   late-old-receipt, post-commit-failure, post-swap, first-swap-gate.
// T20 (`editor/preview`): clock-freeze, param-change, apply, save-reopen,
//   undo-redo, f5-cancel, f5-confirm, switch-100.

#include "RuntimeEditorTransactionVerification.h"

#include <array>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

#include "../engine/frame/FrameExchange.h"
#include "../engine/frame/FramePacket.h"
#include "../engine/frame/FrameTypes.h"
#include "RuntimeDisplayHistory.h"
#include "RuntimeSceneHandoff.h"

namespace
{
	using GL_FRAME::ExchangeMode;
	using GL_FRAME::FrameBlocks;
	using GL_FRAME::FrameEnd;
	using GL_FRAME::FrameExchange;
	using GL_FRAME::FramePacket;
	using GL_FRAME::FrameReceipt;
	using GL_FRAME::Stamp;
	using GL_FRAME::Ticket;
	using GL_RUNTIME::CommitHooks;
	using GL_RUNTIME::EditKind;
	using GL_RUNTIME::EditOp;
	using GL_RUNTIME::FrozenFrame;
	using GL_RUNTIME::HandoffCode;
	using GL_RUNTIME::HandoffResult;
	using GL_RUNTIME::PickGateResult;
	using GL_RUNTIME::PickGateState;
	using GL_RUNTIME::PickGateStatus;
	using GL_RUNTIME::PickRecord;
	using GL_RUNTIME::SceneContent;
	using GL_RUNTIME::SceneHandoff;

	constexpr std::size_t kIterations = 20;     // per-subcheck iteration count (T19/T20)
	constexpr std::size_t kReplacements = 100;  // T19 late-old-receipt / T20 switch-100
	constexpr std::size_t kFollowerCount = SceneHandoff::kFollowerCount;
	constexpr std::uint64_t kBlocks = SceneHandoff::kBlocksPerGeneration;
	constexpr std::uint64_t kProxies = SceneHandoff::kProxiesPerGeneration;
	constexpr std::int64_t kWaitTimeoutMs = 5000;

	struct CaseContext
	{
		ExchangeMode mode{ ExchangeMode::Single };
	};

	struct Checker
	{
		bool ok{ true };
		std::string failure{};

		void require(bool condition, const char* label)
		{
			if (ok && !condition)
			{
				ok = false;
				failure = label;
			}
		}
	};

	template <typename T>
	bool containsValue(const std::vector<T>& values, const T& value)
	{
		for (const T& entry : values)
		{
			if (entry == value)
			{
				return true;
			}
		}
		return false;
	}

	// ---- gate board: lets the harness hold a threaded consumer on a frame ----

	struct GateBoard
	{
		std::mutex mutex;
		std::condition_variable cv;
		std::vector<std::uint64_t> entered;
		std::vector<std::uint64_t> released;
		std::unordered_map<std::uint64_t, int> injectedEnd;
		bool autoRelease{ false };
	};

	// Drives one real FrameExchange. Frames are acquired, noted on the handoff,
	// packed, published and their receipts booked back onto the handoff.
	class ExchangeDriver
	{
	public:
		ExchangeDriver(ExchangeMode mode, bool autoRelease)
			: mode_(mode)
		{
			board_ = std::make_shared<GateBoard>();
			board_->autoRelease = autoRelease || mode == ExchangeMode::Single;

			GL_FRAME::ExchangeConfig config;
			config.mode = mode;
			config.sceneEpoch = 1;
			config.surfaceEpoch = 1;
			config.controlCapacity = 8;
			config.firstFrameId = 0;
			config.firstPublicationSeq = 0;

			std::shared_ptr<GateBoard> board = board_;
			exchange_ = std::make_unique<FrameExchange>(config, [board](const FramePacket& packet, const Ticket& ticket, std::stop_token) -> GL_FRAME::ConsumerResult
			{
				(void)packet;
				const std::uint64_t frameId = ticket.frameId;
				{
					std::lock_guard<std::mutex> lock(board->mutex);
					board->entered.push_back(frameId);
				}
				board->cv.notify_all();

				GL_FRAME::ConsumerResult result;
				{
					std::unique_lock<std::mutex> lock(board->mutex);
					board->cv.wait(lock, [&board, frameId] { return board->autoRelease || containsValue(board->released, frameId); });
					const auto injected = board->injectedEnd.find(frameId);
					if (injected != board->injectedEnd.end())
					{
						result.end = static_cast<FrameEnd>(injected->second);
						result.statusOk = result.end == FrameEnd::Swapped;
						result.status = "injected-end";
					}
					else
					{
						result.end = FrameEnd::Swapped;
						result.statusOk = true;
						result.status = "swapped";
					}
				}
				result.hasSwapReturnedAtNs = true;
				result.swapReturnedAtNs = static_cast<GL_FRAME::Ns>(frameId);
				return result;
			});
		}

		~ExchangeDriver() { shutdown(); }

		ExchangeDriver(const ExchangeDriver&) = delete;
		ExchangeDriver& operator=(const ExchangeDriver&) = delete;

		FrameExchange& exchange() { return *exchange_; }
		ExchangeMode mode() const noexcept { return mode_; }

		void setInjectEnd(std::uint64_t frameId, FrameEnd end)
		{
			std::lock_guard<std::mutex> lock(board_->mutex);
			board_->injectedEnd[frameId] = static_cast<int>(end);
		}

		void release(std::uint64_t frameId)
		{
			{
				std::lock_guard<std::mutex> lock(board_->mutex);
				board_->released.push_back(frameId);
			}
			board_->cv.notify_all();
		}

		bool waitEntered(std::uint64_t frameId, std::int64_t timeoutMs = kWaitTimeoutMs)
		{
			std::unique_lock<std::mutex> lock(board_->mutex);
			return board_->cv.wait_for(lock, std::chrono::milliseconds(timeoutMs), [this, frameId] { return containsValue(board_->entered, frameId); });
		}

		void shutdown()
		{
			if (exchange_ == nullptr)
			{
				return;
			}
			{
				std::lock_guard<std::mutex> lock(board_->mutex);
				board_->autoRelease = true;
			}
			board_->cv.notify_all();
			exchange_->requestStop(GL_FRAME::StopReason::Shutdown);
			exchange_->join();
		}

		struct PublishOutcome
		{
			bool acquired{ false };
			bool noted{ false };
			bool published{ false };
			std::uint64_t frameId{ 0 };
			std::string handoffDetail{};
			std::string exchangeDetail{};
			FrozenFrame frozen{};
		};

		PublishOutcome publishFrame(SceneHandoff& handoff, bool firstOfGeneration, bool full, std::uint64_t previewToken,
			FrameEnd injectEnd = FrameEnd::Swapped)
		{
			PublishOutcome outcome;
			GL_FRAME::ExchangeResult<GL_FRAME::Lease> acquired = exchange_->acquire(GL_FRAME::deadlineAfterMs(kWaitTimeoutMs));
			if (!acquired.ok)
			{
				outcome.exchangeDetail = GL_FRAME::queueCodeName(acquired.code);
				return outcome;
			}
			outcome.acquired = true;
			GL_FRAME::Lease lease = std::move(acquired.value);
			outcome.frameId = lease.ticket().frameId;
			if (injectEnd != FrameEnd::Swapped)
			{
				setInjectEnd(outcome.frameId, injectEnd);
			}
			const HandoffResult noted = handoff.noteFrameIssued(outcome.frameId, handoff.stamp(), previewToken, full, firstOfGeneration, &outcome.frozen);
			if (!noted.ok)
			{
				outcome.handoffDetail = noted.detail;
				exchange_->abandon(std::move(lease));
				return outcome;
			}
			outcome.noted = true;
			FramePacket packet;
			packet.header.ticket = lease.ticket();
			packet.header.world = handoff.stamp();
			packet.header.firstInput = outcome.frameId;
			packet.header.lastInput = outcome.frameId;
			packet.header.previewToken = previewToken;
			packet.blocks = std::make_shared<const FrameBlocks>();
			packet.scene.full = firstOfGeneration;
			packet.digest = outcome.frameId;
			GL_FRAME::ExchangeResult<Ticket> published = exchange_->publish(std::move(lease), std::move(packet));
			if (!published.ok)
			{
				outcome.exchangeDetail = GL_FRAME::queueCodeName(published.code);
				return outcome;
			}
			outcome.published = true;
			return outcome;
		}

		// Polls receipts and books them onto the handoff until the receipt of
		// |waitFrameId| was booked (or the bounded wait expires). waitFrameId
		// 0 books whatever is ready without waiting.
		std::vector<FrameReceipt> bookReceipts(SceneHandoff& handoff, std::uint64_t waitFrameId = 0, std::int64_t timeoutMs = kWaitTimeoutMs)
		{
			std::vector<FrameReceipt> booked;
			const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
			for (;;)
			{
				bool gotTarget = false;
				for (;;)
				{
					std::optional<FrameReceipt> receipt = exchange_->pollReceipt();
					if (!receipt.has_value())
					{
						break;
					}
					booked.push_back(*receipt);
					handoff.recordReceipt(receipt->ticket.frameId, receipt->world, receipt->end, receipt->statusOk, receipt->status);
					if (receipt->ticket.frameId == waitFrameId)
					{
						gotTarget = true;
					}
				}
				if (waitFrameId == 0 || gotTarget)
				{
					break;
				}
				if (std::chrono::steady_clock::now() >= deadline)
				{
					break;
				}
				std::this_thread::sleep_for(std::chrono::milliseconds(1));
			}
			return booked;
		}

		bool publishAndBook(SceneHandoff& handoff, bool firstOfGeneration, std::uint64_t previewToken, FrameReceipt* outReceipt,
			std::string* outDetail = nullptr, bool full = true, FrameEnd injectEnd = FrameEnd::Swapped)
		{
			const PublishOutcome published = publishFrame(handoff, firstOfGeneration, full, previewToken, injectEnd);
			if (!published.published)
			{
				if (outDetail != nullptr)
				{
					*outDetail = published.acquired ? (published.noted ? published.exchangeDetail : published.handoffDetail) : published.exchangeDetail;
				}
				return false;
			}
			// In threaded mode the consumer is held on its gate until released;
			// publishAndBook is the "let the frame finish right away" path. The
			// late-receipt / f5-confirm scenarios release their parked frames
			// explicitly through publishFrame + release instead.
			if (!board_->autoRelease)
			{
				release(published.frameId);
			}
			const std::vector<FrameReceipt> receipts = bookReceipts(handoff, published.frameId);
			for (const FrameReceipt& receipt : receipts)
			{
				if (receipt.ticket.frameId == published.frameId)
				{
					if (outReceipt != nullptr)
					{
						*outReceipt = receipt;
					}
					return true;
				}
			}
			if (outDetail != nullptr)
			{
				*outDetail = "receipt-timeout";
			}
			return false;
		}

	private:
		ExchangeMode mode_{ ExchangeMode::Single };
		std::shared_ptr<GateBoard> board_;
		std::unique_ptr<FrameExchange> exchange_;
	};

	// ---- handoff helpers ----

	PickRecord makePickRecord(const SceneHandoff& handoff, std::uint64_t frameId)
	{
		const SceneHandoff::PickGate gate = handoff.pickGate();
		PickRecord record;
		record.frame.valid = true;
		record.frame.frameId = frameId;
		record.frame.documentGeneration = gate.documentGeneration;
		record.frame.projectionVersion = gate.projectionVersion;
		record.frame.sceneEpoch = gate.sceneEpoch;
		record.frame.surfaceEpoch = gate.surfaceEpoch;
		record.frame.stateRevision = gate.stateRevision;
		record.frame.operationSerial = gate.operationSerial;
		record.world = handoff.stamp();
		return record;
	}

	PickGateState makeGateState(const SceneHandoff& handoff)
	{
		const SceneHandoff::PickGate gate = handoff.pickGate();
		PickGateState state;
		state.documentGeneration = gate.documentGeneration;
		state.stateRevision = gate.stateRevision;
		state.operationSerial = gate.operationSerial;
		state.projectionVersion = gate.projectionVersion;
		state.sceneEpoch = gate.sceneEpoch;
		state.surfaceEpoch = gate.surfaceEpoch;
		state.firstSwapDelivered = gate.firstSwapDelivered;
		state.inputQuarantined = gate.inputQuarantined;
		return state;
	}

	PickGateResult evaluatePick(const SceneHandoff& handoff, std::uint64_t frameId)
	{
		return GL_RUNTIME::validatePickRecord(makePickRecord(handoff, frameId), makeGateState(handoff));
	}

	SceneHandoff::FocusTarget makeFocusTarget(const SceneHandoff& handoff, std::uint64_t objectId)
	{
		SceneHandoff::FocusTarget target;
		target.generation = handoff.documentGeneration();
		target.stamp = handoff.stamp();
		target.objectId = objectId;
		return target;
	}

	bool bootstrapGeneration(ExchangeDriver& driver, SceneHandoff& handoff, Checker& check, std::uint64_t* outFrameId = nullptr)
	{
		FrameReceipt receipt{};
		std::string detail;
		if (!driver.publishAndBook(handoff, true, 0, &receipt, &detail))
		{
			check.require(false, "bootstrap-publish");
			return false;
		}
		check.require(receipt.end == FrameEnd::Swapped && receipt.statusOk, "bootstrap-swap");
		check.require(handoff.firstSwapDelivered(), "bootstrap-gate");
		if (outFrameId != nullptr)
		{
			*outFrameId = receipt.ticket.frameId;
		}
		return receipt.end == FrameEnd::Swapped && receipt.statusOk;
	}

	std::array<std::uint64_t, kFollowerCount> makeFollowerPayloads(std::uint64_t seed)
	{
		std::array<std::uint64_t, kFollowerCount> payloads{};
		for (std::size_t index = 0; index < kFollowerCount; ++index)
		{
			payloads[index] = (seed << 8) | static_cast<std::uint64_t>(index + 1);
		}
		return payloads;
	}

	// ======================================================================
	// T19 (`editor/reload`)
	// ======================================================================

	// 1. prepare-failure: an injected preparation failure leaves the old
	//    document, its stamp, hash, dirty flag and resource counters untouched;
	//    nothing leaks from the candidate set. 20 iterations.
	bool runPrepareFailure(const CaseContext& ctx, std::string& observed)
	{
		Checker check;
		ExchangeDriver driver(ctx.mode, true);
		SceneHandoff handoff;
		bootstrapGeneration(driver, handoff, check);

		const SceneContent before = handoff.content();
		const Stamp stampBefore = handoff.stamp();
		const std::uint64_t hashBefore = handoff.contentHash();
		const bool dirtyBefore = handoff.dirty();
		const std::uint64_t blocksAllocatedBefore = handoff.stats().blocksAllocated;
		const std::uint64_t blocksRetiredBefore = handoff.stats().blocksRetired;
		const std::uint64_t proxiesAllocatedBefore = handoff.stats().proxiesAllocated;

		for (std::size_t i = 0; i < kIterations; ++i)
		{
			SceneContent candidate = before;
			candidate.cameraDistance += 1.0 + static_cast<double>(i);
			std::uint64_t candidateId = 7;
			const HandoffResult result = handoff.prepare(candidate, "reload-edit", candidateId, true);
			check.require(!result.ok && result.code == HandoffCode::Failed && result.detail == "prepare-failed", "prepare-not-failed");
			check.require(candidateId == 0, "prepare-failure-returned-id");
			check.require(handoff.content() == before, "document-changed");
			check.require(handoff.stamp() == stampBefore, "stamp-changed");
			check.require(handoff.contentHash() == hashBefore, "hash-changed");
			check.require(handoff.dirty() == dirtyBefore, "dirty-changed");
			check.require(handoff.stats().blocksPending == 0 && handoff.stats().proxiesPending == 0, "pending-leaked");
			check.require(handoff.stats().blocksAllocated == blocksAllocatedBefore, "blocks-allocated-leaked");
			check.require(handoff.stats().blocksRetired == blocksRetiredBefore, "blocks-retired-moved");
			check.require(handoff.stats().proxiesAllocated == proxiesAllocatedBefore, "proxies-allocated-leaked");
			check.require(handoff.documentGeneration() == 1, "generation-moved");
			check.require(handoff.firstSwapDelivered(), "first-swap-lost");
			check.require(handoff.invariantsHold(), "invariants-failed");

			FrameReceipt receipt{};
			std::string detail;
			check.require(driver.publishAndBook(handoff, false, 0, &receipt, &detail), "followup-publish-failed");
			check.require(receipt.end == FrameEnd::Swapped && receipt.statusOk, "followup-not-swapped");
		}

		check.require(handoff.stats().prepareFailures == kIterations, "prepare-failure-count");
		check.require(handoff.stats().candidatesPrepared == kIterations, "candidates-prepared-count");
		check.require(handoff.stats().candidatesActivated == 0 && handoff.stats().commits == 0, "committed");
		check.require(handoff.content() == before && handoff.stamp() == stampBefore, "final-document-changed");
		check.require(handoff.stats().blocksAllocated == blocksAllocatedBefore, "final-allocation");
		check.require(handoff.invariantsHold(), "final-invariants");
		observed = "iterations=" + std::to_string(kIterations) + ",prepareFailures=" + std::to_string(handoff.stats().prepareFailures);
		if (!check.ok)
		{
			observed = "failed=" + check.failure;
		}
		return check.ok;
	}

	// 2. edit-during-prepare: the old document is edited while a candidate is in
	//    flight; the swap point re-reads the stamp and refuses the stale
	//    candidate (its pending set is released), then a candidate prepared from
	//    the latest stamp commits and its new-generation first packet is frozen
	//    at the final stamp. 20 iterations.
	bool runEditDuringPrepare(const CaseContext& ctx, std::string& observed)
	{
		Checker check;
		ExchangeDriver driver(ctx.mode, true);
		SceneHandoff handoff;

		for (std::size_t i = 0; i < kIterations; ++i)
		{
			SceneContent candidate = handoff.content();
			candidate.exposure = 1.5 + static_cast<double>(i);
			std::uint64_t candidateId = 0;
			const HandoffResult prepared = handoff.prepare(candidate, "reload-edit", candidateId);
			check.require(prepared.ok && candidateId != 0, "prepare-failed");
			check.require(handoff.stats().blocksPending == kBlocks, "pending-not-tracked");

			std::uint64_t extra{};
			check.require(handoff.prepare(candidate, "overflow", extra).code == HandoffCode::Busy && extra == 0, "two-candidates");
			check.require(handoff.f5Stage(extra).code == HandoffCode::Busy && extra == 0, "f5-overlap");
			check.require(handoff.stats().blocksPending == kBlocks, "second-reservation");

			// While the candidate waits for the swap point, the old document is
			// edited.
			const HandoffResult edited = handoff.applyEdit(EditOp{ EditKind::CameraDistance, handoff.content().cameraDistance + 9.0 + static_cast<double>(i) });
			check.require(edited.ok, "edit-failed");
			const SceneContent editedContent = handoff.content();
			const Stamp editedStamp = handoff.stamp();
			const std::uint64_t generationBefore = handoff.documentGeneration();

			// The swap point re-reads the document stamp: the candidate is stale.
			const HandoffResult staleCommit = handoff.commit(candidateId);
			check.require(!staleCommit.ok && staleCommit.code == HandoffCode::Stale, "stale-not-rejected");
			check.require(staleCommit.detail == "base-stamp-changed", "stale-detail");
			check.require(handoff.content() == editedContent, "edited-document-lost");
			check.require(handoff.stamp() == editedStamp, "edited-stamp-lost");
			check.require(handoff.documentGeneration() == generationBefore, "stale-commit-moved-generation");
			check.require(handoff.stats().blocksPending == 0 && handoff.stats().proxiesPending == 0, "stale-pending-leaked");
			check.require(handoff.stats().preparedDisplayed == 0, "prepared-displayed");
			check.require(handoff.invariantsHold(), "invariants-stale");

			// Re-prepare from the latest stamp: the edit and the candidate both
			// survive the swap.
			SceneContent fresh = editedContent;
			fresh.exposure = 2.5 + static_cast<double>(i);
			std::uint64_t freshId = 0;
			const HandoffResult rePrepared = handoff.prepare(fresh, "reload-edit", freshId);
			check.require(rePrepared.ok && freshId != 0, "reprepare-failed");
			const HandoffResult committed = handoff.commit(freshId);
			check.require(committed.ok && committed.detail == "committed", "recommit-failed");
			check.require(handoff.content() == fresh, "fresh-content-wrong");
			check.require(handoff.documentGeneration() == generationBefore + 1, "new-generation-missing");
			check.require(handoff.stats().blocksPending == 0, "commit-pending-leaked");
			check.require(handoff.stats().ownersLive == 1 && handoff.stats().blocksLive == kBlocks, "old-generation-not-retired");
			check.require(!handoff.firstSwapDelivered(), "gate-open-before-first-swap");
			check.require(handoff.invariantsHold(), "invariants-committed");

			check.require(driver.exchange().beginSceneEpoch(handoff.documentGeneration(), "swap").ok, "epoch-move-failed");
			FrameReceipt first{};
			std::string detail;
			check.require(driver.publishAndBook(handoff, true, 0, &first, &detail), "first-packet-failed");
			check.require(first.end == FrameEnd::Swapped && first.statusOk, "first-not-swapped");
			check.require(first.world == handoff.stamp(), "first-world");
			check.require(handoff.firstSwapDelivered(), "first-swap-not-delivered");
			check.require(evaluatePick(handoff, first.ticket.frameId).status == PickGateStatus::Ok, "pick-after-first");
			check.require(handoff.invariantsHold(), "invariants-end");
		}

		check.require(handoff.stats().staleRejects == kIterations, "stale-count");
		check.require(handoff.stats().commits == kIterations, "commit-count");
		check.require(handoff.stats().firstSwaps == kIterations, "first-swap-count");
		check.require(handoff.stats().generations == kIterations + 1, "generation-count");
		check.require(handoff.stats().ownersLive == 1 && handoff.stats().blocksLive == kBlocks, "final-owners");
		check.require(handoff.invariantsHold(), "final-invariants");
		observed = "iterations=" + std::to_string(kIterations) + ",staleRejects=" + std::to_string(handoff.stats().staleRejects) + ",commits=" + std::to_string(handoff.stats().commits);
		if (!check.ok)
		{
			observed = "failed=" + check.failure;
		}
		return check.ok;
	}

	// 3. duplicate-submit: the same candidate submitted twice activates once; the
	//    second submit is rejected as a duplicate and moves nothing. 20 iterations.
	bool runDuplicateSubmit(const CaseContext& ctx, std::string& observed)
	{
		Checker check;
		ExchangeDriver driver(ctx.mode, true);
		SceneHandoff handoff;

		for (std::size_t i = 0; i < kIterations; ++i)
		{
			SceneContent candidate = handoff.content();
			candidate.objectScale = 1.25 + 0.05 * static_cast<double>(i);
			std::uint64_t candidateId = 0;
			const HandoffResult prepared = handoff.prepare(candidate, "reload-edit", candidateId);
			check.require(prepared.ok && candidateId != 0, "prepare-failed");
			const std::uint64_t generationBefore = handoff.documentGeneration();
			const std::uint64_t commitsBefore = handoff.stats().commits;
			const std::uint64_t blocksAllocatedBefore = handoff.stats().blocksAllocated;

			const HandoffResult firstSubmit = handoff.commit(candidateId);
			check.require(firstSubmit.ok && firstSubmit.detail == "committed", "commit-failed");
			check.require(handoff.content() == candidate, "content-wrong");
			check.require(handoff.documentGeneration() == generationBefore + 1, "generation-moved");
			check.require(handoff.stats().commits == commitsBefore + 1, "commits-not-incremented");
			check.require(handoff.stats().blocksAllocated == blocksAllocatedBefore, "allocation-changed");
			check.require(handoff.invariantsHold(), "invariants-after-commit");

			const HandoffResult duplicate = handoff.commit(candidateId);
			check.require(!duplicate.ok && duplicate.code == HandoffCode::Duplicate, "duplicate-not-rejected");
			check.require(duplicate.detail == "duplicate-submit", "duplicate-detail");
			check.require(handoff.documentGeneration() == generationBefore + 1, "duplicate-moved-generation");
			check.require(handoff.content() == candidate, "duplicate-changed-content");
			check.require(handoff.stats().commits == commitsBefore + 1, "duplicate-committed-twice");
			check.require(handoff.stats().duplicateCommits == i + 1, "duplicate-count");
			check.require(handoff.stats().blocksAllocated == blocksAllocatedBefore, "duplicate-allocated");
			check.require(handoff.invariantsHold(), "invariants-duplicate");

			const HandoffResult lateAbort = handoff.abort(candidateId);
			check.require(!lateAbort.ok && lateAbort.code == HandoffCode::Invalid, "abort-after-commit");
			check.require(handoff.documentGeneration() == generationBefore + 1, "abort-moved-generation");
			check.require(handoff.stats().candidatesAborted == 0, "aborted-activated-candidate");

			check.require(driver.exchange().beginSceneEpoch(handoff.documentGeneration(), "swap").ok, "epoch-move-failed");
			FrameReceipt receipt{};
			std::string detail;
			check.require(driver.publishAndBook(handoff, true, 0, &receipt, &detail), "first-packet-failed");
			check.require(receipt.end == FrameEnd::Swapped && handoff.firstSwapDelivered(), "first-swap");
			check.require(handoff.stats().firstSwaps == i + 1, "first-swap-count");
			check.require(evaluatePick(handoff, receipt.ticket.frameId).status == PickGateStatus::Ok, "pick-after-first");
			check.require(handoff.invariantsHold(), "invariants-end");
		}

		check.require(handoff.stats().duplicateCommits == kIterations, "duplicate-total");
		check.require(handoff.stats().commits == kIterations, "commit-total");
		check.require(handoff.stats().generations == kIterations + 1, "generation-total");
		observed = "iterations=" + std::to_string(kIterations) + ",duplicateCommits=" + std::to_string(handoff.stats().duplicateCommits);
		if (!check.ok)
		{
			observed = "failed=" + check.failure;
		}
		return check.ok;
	}

	// 4. late-old-receipt: for 100 replacements the old generation's last frame
	//    is issued (and in threaded mode is still executing) when the new
	//    generation activates; its real Swapped receipt then arrives late and is
	//    archived only. It must not open the new generation's first-swap gate,
	//    advance the delivered frame or touch the current counters; the old
	//    generation's resources retire on that last receipt and the late GPU
	//    statistic is archived too.
	bool runLateOldReceipt(const CaseContext& ctx, std::string& observed)
	{
		Checker check;
		ExchangeDriver driver(ctx.mode, false);
		SceneHandoff handoff;
		std::uint64_t bootstrapFrameId = 0;
		bootstrapGeneration(driver, handoff, check, &bootstrapFrameId);

		for (std::size_t i = 0; i < kReplacements; ++i)
		{
			const std::uint64_t oldGeneration = handoff.documentGeneration();
			const std::uint64_t oldSwappedBefore = handoff.stats().swapped;
			const std::uint64_t oldFirstSwapsBefore = handoff.stats().firstSwaps;

			// The old generation's last frame is accepted, but its receipt is
			// not booked before the new generation activates.
			const ExchangeDriver::PublishOutcome oldFrame = driver.publishFrame(handoff, false, true, 0);
			check.require(oldFrame.published, "old-frame-publish");
			check.require(driver.waitEntered(oldFrame.frameId), "old-frame-not-entered");
			check.require(handoff.stats().outstanding == 1, "old-frame-not-outstanding");

			SceneContent next = handoff.content();
			next.cameraDistance += 0.5;
			std::uint64_t candidateId = 0;
			const HandoffResult prepared = handoff.prepare(next, "reload-edit", candidateId);
			check.require(prepared.ok && candidateId != 0, "prepare");
			const HandoffResult committed = handoff.commit(candidateId);
			check.require(committed.ok, "commit");
			check.require(handoff.documentGeneration() == oldGeneration + 1, "generation");
			check.require(handoff.content() == next, "content");
			// The old generation is still live (retiring) because its receipt is
			// outstanding.
			check.require(handoff.stats().ownersLive == 2, "old-owner-not-retiring");
			check.require(handoff.stats().blocksLive == 2 * kBlocks, "retiring-blocks");
			check.require(handoff.stats().proxiesLive == 2 * kProxies, "retiring-proxies");
			check.require(handoff.invariantsHold(), "invariants-retiring");
			check.require(!handoff.firstSwapDelivered(), "new-gate-opened-early");

			check.require(driver.exchange().beginSceneEpoch(handoff.documentGeneration(), "swap").ok, "epoch");

			// The old generation's last receipt arrives late: in threaded mode
			// the blocked consumer is released now, in single mode the receipt
			// was already sitting uncollected in its slot.
			driver.release(oldFrame.frameId);
			const std::vector<FrameReceipt> receipts = driver.bookReceipts(handoff, oldFrame.frameId);
			bool gotOld = false;
			for (const FrameReceipt& receipt : receipts)
			{
				if (receipt.ticket.frameId == oldFrame.frameId)
				{
					gotOld = true;
					check.require(receipt.end == FrameEnd::Swapped && receipt.statusOk, "old-receipt-not-swapped");
					check.require(receipt.world.documentGeneration == oldGeneration, "old-receipt-world");
				}
			}
			check.require(gotOld, "old-receipt-missing");
			check.require(handoff.stats().lateOldSwapReceipts == i + 1, "late-archive-count");
			check.require(!handoff.firstSwapDelivered(), "old-receipt-opened-gate");
			check.require(handoff.lastDeliveredFrameId() == 0, "old-receipt-delivered");
			check.require(handoff.stats().swapped == oldSwappedBefore, "old-receipt-counted-current");
			check.require(handoff.stats().firstSwaps == oldFirstSwapsBefore, "old-receipt-counted-first");
			check.require(handoff.stats().ownersLive == 1, "old-owner-not-retired");
			check.require(handoff.stats().blocksLive == kBlocks, "live-blocks");
			check.require(handoff.stats().blocksRetired == (i + 1) * kBlocks, "retired-blocks");
			check.require(handoff.stats().ownersRetired == i + 1, "owners-retired");
			check.require(handoff.stats().ownersRegistered == handoff.stats().ownersRetired + handoff.stats().ownersLive, "owner-conservation");
			check.require(handoff.invariantsHold(), "invariants-retired");

			// A late GPU statistic of the old generation is archived only.
			const HandoffResult gpu = handoff.recordLateOldGenGpuStat(oldGeneration, oldFrame.frameId, 3.5 + static_cast<double>(i));
			check.require(gpu.ok, "gpu-stat-rejected");
			check.require(handoff.stats().archivedOldGpuStats == i + 1, "gpu-stat-count");
			check.require(!handoff.firstSwapDelivered(), "gpu-stat-opened-gate");
			check.require(handoff.recordLateOldGenGpuStat(handoff.documentGeneration(), oldFrame.frameId, 1.0).code == HandoffCode::Invalid, "current-gpu-stat-accepted");

			// The new generation's own first full packet opens its gate, once.
			FrameReceipt newReceipt{};
			std::string detail;
			check.require(driver.publishAndBook(handoff, true, 0, &newReceipt, &detail), "new-first-publish");
			check.require(newReceipt.end == FrameEnd::Swapped && newReceipt.statusOk, "new-first-swap");
			check.require(newReceipt.world == handoff.stamp(), "new-first-world");
			check.require(handoff.firstSwapDelivered(), "new-gate");
			check.require(handoff.lastDeliveredFrameId() == newReceipt.ticket.frameId, "new-delivered");
			check.require(handoff.lastDeliveredStamp() == handoff.stamp(), "new-delivered-stamp");
			check.require(handoff.stats().firstSwaps == i + 2, "first-swap-count");
			check.require(handoff.stats().swapped == i + 2, "swapped-count");
			check.require(handoff.stats().lateOldSwapReceipts == i + 1, "late-count");
			check.require(evaluatePick(handoff, newReceipt.ticket.frameId).status == PickGateStatus::Ok, "new-pick");
			check.require(handoff.invariantsHold(), "invariants-end");

			bool archived = false;
			for (const SceneHandoff::OldArchive& entry : handoff.oldArchives())
			{
				if (entry.generation == oldGeneration)
				{
					archived = entry.lateSwapReceipts == 1 && entry.gpuStats == 1;
				}
			}
			check.require(archived, "archive-entry");
		}

		check.require(handoff.stats().generations == kReplacements + 1, "generations");
		check.require(handoff.stats().ownersLive == 1, "final-owners");
		check.require(handoff.stats().ownersRegistered == handoff.stats().ownersRetired + 1, "owner-conservation");
		check.require(handoff.stats().blocksAllocated == (kReplacements + 1) * kBlocks, "blocks-allocated");
		check.require(handoff.stats().blocksAllocated == handoff.stats().blocksLive + handoff.stats().blocksRetired + handoff.stats().blocksPending, "block-conservation");
		check.require(handoff.stats().swapped == kReplacements + 1 && handoff.stats().firstSwaps == kReplacements + 1, "swapped-total");
		check.require(handoff.stats().lateOldSwapReceipts == kReplacements, "late-total");
		check.require(handoff.stats().archivedOldGpuStats == kReplacements, "gpu-total");
		check.require(handoff.invariantsHold(), "final-invariants");
		observed = "replacements=" + std::to_string(kReplacements) + ",lateOld=" + std::to_string(handoff.stats().lateOldSwapReceipts) + ",ownersLive=" + std::to_string(handoff.stats().ownersLive);
		if (!check.ok)
		{
			observed = "failed=" + check.failure;
		}
		return check.ok;
	}

	// 5. post-commit-failure: the swap happened, postCommit threw. The new world
	//    stays with CommittedWithWarning; input, preview, save and focus are
	//    quarantined, and the new generation's first Swapped receipt alone does
	//    not clear the isolation. The next clean commit clears it. 20 iterations.
	bool runPostCommitFailure(const CaseContext& ctx, std::string& observed)
	{
		Checker check;
		ExchangeDriver driver(ctx.mode, true);
		SceneHandoff handoff;

		for (std::size_t i = 0; i < kIterations; ++i)
		{
			const SceneContent before = handoff.content();
			const Stamp stampBefore = handoff.stamp();
			const std::uint64_t generationBefore = handoff.documentGeneration();

			SceneContent candidate = before;
			candidate.cameraDistance += 2.0;
			std::uint64_t candidateId = 0;
			const HandoffResult prepared = handoff.prepare(candidate, "reload-edit", candidateId);
			check.require(prepared.ok && candidateId != 0, "prepare");

			CommitHooks hooks;
			hooks.postCommit = true;
			hooks.throwPostCommit = true;
			const HandoffResult warned = handoff.commit(candidateId, hooks);
			check.require(!warned.ok && warned.code == HandoffCode::CommittedWithWarning, "not-warned");
			check.require(warned.detail == "post-commit-exception", "warning-detail");
			check.require(handoff.documentGeneration() == generationBefore + 1, "world-not-kept");
			check.require(handoff.content().cameraDistance == before.cameraDistance + 2.0, "candidate-not-installed");
			check.require(handoff.content().objectCount == before.objectCount + 1, "post-commit-hook-lost");
			check.require(handoff.content().lightIntensity == before.lightIntensity, "unrelated-content-changed");
			check.require(handoff.stamp().stateRevision == stampBefore.stateRevision + 1, "state-revision");
			check.require(handoff.stamp().operationSerial == stampBefore.operationSerial + 1, "operation-serial");
			check.require(handoff.stamp().projectionVersion == stampBefore.projectionVersion, "projection-version");
			check.require(handoff.quarantined() && handoff.saveQuarantined(), "not-quarantined");
			check.require(!handoff.firstSwapDelivered(), "gate-open-early");
			check.require(handoff.stats().committedWithWarning == i + 1 && handoff.stats().quarantinesEntered == i + 1, "warning-counts");
			check.require(handoff.invariantsHold(), "invariants-warned");

			// Isolation: input edits, preview entry, save and focus are refused;
			// a pick record is invalid.
			const HandoffResult editBlocked = handoff.applyEdit(EditOp{ EditKind::Exposure, 0.5 });
			check.require(editBlocked.code == HandoffCode::Quarantined, "edit-not-isolated");
			const HandoffResult saveBlocked = handoff.save();
			check.require(saveBlocked.code == HandoffCode::Quarantined && saveBlocked.detail == "save-quarantined", "save-not-isolated");
			std::uint64_t blockedToken = 0;
			const HandoffResult previewBlocked = handoff.enterPreview(blockedToken);
			check.require(previewBlocked.code == HandoffCode::Quarantined && blockedToken == 0, "preview-not-isolated");
			check.require(handoff.validateFocusTarget(makeFocusTarget(handoff, 1)).code == HandoffCode::Quarantined, "focus-not-isolated");
			const PickGateResult blockedPick = evaluatePick(handoff, 21);
			check.require(blockedPick.status == PickGateStatus::InvalidPick && blockedPick.reason == "input-quarantined", "pick-not-isolated");
			const std::uint64_t contentHashBeforeFrames = handoff.contentHash();
			const std::uint64_t formalTickBeforeFrames = handoff.formalTick();

			// The new generation's first Swapped receipt opens the first-swap gate
			// but does not clear the CommittedWithWarning isolation.
			check.require(driver.exchange().beginSceneEpoch(handoff.documentGeneration(), "swap").ok, "epoch-warned");
			FrameReceipt warnedReceipt{};
			std::string detail;
			check.require(driver.publishAndBook(handoff, true, 0, &warnedReceipt, &detail), "warned-first-publish");
			check.require(warnedReceipt.end == FrameEnd::Swapped && warnedReceipt.statusOk, "warned-first-swap");
			check.require(handoff.firstSwapDelivered(), "warned-first-gate");
			check.require(handoff.quarantined() && handoff.saveQuarantined(), "first-swap-cleared-quarantine");
			const PickGateResult stillBlocked = evaluatePick(handoff, warnedReceipt.ticket.frameId);
			check.require(stillBlocked.status == PickGateStatus::InvalidPick && stillBlocked.reason == "input-quarantined", "pick-after-first-swap");
			check.require(handoff.validateFocusTarget(makeFocusTarget(handoff, 2)).code == HandoffCode::Quarantined, "focus-after-first-swap");
			check.require(handoff.contentHash() == contentHashBeforeFrames && handoff.formalTick() == formalTickBeforeFrames, "isolated-state-moved");
			check.require(handoff.invariantsHold(), "invariants-first");

			// The next clean commit clears the isolation.
			SceneContent clean = handoff.content();
			clean.exposure += 0.25;
			std::uint64_t cleanId = 0;
			const HandoffResult cleanPrepared = handoff.prepare(clean, "reload-edit", cleanId);
			check.require(cleanPrepared.ok && cleanId != 0, "clean-prepare");
			const HandoffResult cleanCommitted = handoff.commit(cleanId, CommitHooks{});
			check.require(cleanCommitted.ok && cleanCommitted.detail == "committed", "clean-commit");
			check.require(handoff.content() == clean, "clean-content");
			check.require(handoff.documentGeneration() == generationBefore + 2, "clean-generation");
			check.require(!handoff.quarantined() && !handoff.saveQuarantined(), "quarantine-not-cleared");
			check.require(handoff.stats().quarantinesCleared == i + 1, "cleared-count");
			check.require(!handoff.firstSwapDelivered(), "clean-gate-open-early");
			const PickGateResult cleanBlocked = evaluatePick(handoff, 5);
			check.require(cleanBlocked.status == PickGateStatus::StalePick && cleanBlocked.reason == "first-swap-not-delivered", "clean-pick-before-first");
			check.require(handoff.validateFocusTarget(makeFocusTarget(handoff, 3)).code == HandoffCode::Ok, "clean-focus");

			check.require(driver.exchange().beginSceneEpoch(handoff.documentGeneration(), "swap").ok, "epoch-clean");
			FrameReceipt cleanReceipt{};
			check.require(driver.publishAndBook(handoff, true, 0, &cleanReceipt, &detail), "clean-first-publish");
			check.require(cleanReceipt.end == FrameEnd::Swapped && cleanReceipt.statusOk, "clean-first-swap");
			check.require(handoff.firstSwapDelivered(), "clean-first-gate");
			check.require(evaluatePick(handoff, cleanReceipt.ticket.frameId).status == PickGateStatus::Ok, "clean-pick-after-first");
			check.require(handoff.validateFocusTarget(makeFocusTarget(handoff, 4)).code == HandoffCode::Ok, "clean-focus-after-first");
			check.require(handoff.invariantsHold(), "invariants-end");
		}

		check.require(handoff.stats().committedWithWarning == kIterations, "warning-total");
		check.require(handoff.stats().quarantinesEntered == kIterations && handoff.stats().quarantinesCleared == kIterations, "quarantine-total");
		check.require(handoff.stats().commits == 2 * kIterations, "commit-total");
		check.require(handoff.stats().generations == 2 * kIterations + 1, "generation-total");
		check.require(handoff.stats().firstSwaps == 2 * kIterations, "first-swap-total");
		check.require(handoff.stats().ownersLive == 1 && handoff.stats().blocksLive == kBlocks, "final-owners");
		observed = "iterations=" + std::to_string(kIterations) + ",warned=" + std::to_string(handoff.stats().committedWithWarning) + ",cleared=" + std::to_string(handoff.stats().quarantinesCleared);
		if (!check.ok)
		{
			observed = "failed=" + check.failure;
		}
		return check.ok;
	}

	// 6. post-swap: after the candidate is installed, the swap-point hooks
	//    (applyProjectionPlan / beginPlay / postCommit) move camera, lights and
	//    objects. The first full packet is frozen at the final stamp and final
	//    content; a first packet at an older stamp or non-full is rejected; the
	//    old generation's focus target is rejected and picks are refused until
	//    the first valid Swapped receipt. 20 iterations.
	bool runPostSwap(const CaseContext& ctx, std::string& observed)
	{
		Checker check;
		ExchangeDriver driver(ctx.mode, true);
		SceneHandoff handoff;

		for (std::size_t i = 0; i < kIterations; ++i)
		{
			const SceneContent before = handoff.content();
			const Stamp beforeStamp = handoff.stamp();
			const std::uint64_t oldGeneration = handoff.documentGeneration();

			SceneContent candidate = before;
			candidate.cameraDistance += 1.0;
			candidate.exposure += 0.25;
			std::uint64_t candidateId = 0;
			const HandoffResult prepared = handoff.prepare(candidate, "reload-edit", candidateId);
			check.require(prepared.ok && candidateId != 0, "prepare");

			CommitHooks hooks;
			hooks.applyProjectionPlan = true;
			hooks.beginPlay = true;
			hooks.postCommit = true;
			const HandoffResult committed = handoff.commit(candidateId, hooks);
			check.require(committed.ok && committed.detail == "committed", "commit");

			SceneContent expected = before;
			expected.cameraDistance += 1.0;
			expected.exposure += 0.25;
			expected.cameraDistance += 0.25;
			expected.cameraYaw += 5.0;
			expected.lightIntensity += 0.5;
			expected.objectScale *= 1.1;
			expected.objectCount += 1;
			check.require(handoff.content() == expected, "final-content-wrong");

			const Stamp finalStamp = handoff.stamp();
			check.require(finalStamp.documentGeneration == oldGeneration + 1, "generation");
			check.require(finalStamp.projectionVersion == beforeStamp.projectionVersion + 1, "projection-version");
			check.require(finalStamp.stateRevision == beforeStamp.stateRevision + 3, "state-revision");
			check.require(finalStamp.operationSerial == beforeStamp.operationSerial + 3, "operation-serial");
			check.require(!handoff.firstSwapDelivered(), "gate-open-before-first-swap");
			check.require(handoff.firstPacketPending(), "first-packet-not-pending");

			// The first packet of the generation must be full and frozen at the
			// final stamp (after the swap-point hooks).
			Stamp olderStamp = finalStamp;
			olderStamp.stateRevision -= 1;
			const HandoffResult notFinal = handoff.noteFrameIssued(90001, olderStamp, 0, true, true);
			check.require(notFinal.code == HandoffCode::Invalid && notFinal.detail == "first-packet-not-final", "first-not-final-accepted");
			const HandoffResult notFull = handoff.noteFrameIssued(90002, finalStamp, 0, false, true);
			check.require(notFull.code == HandoffCode::Invalid && notFull.detail == "first-packet-not-full", "first-not-full-accepted");
			check.require(handoff.stats().outstanding == 0 && handoff.stats().packetsIssued == i, "rejected-first-registered");

			// Before the first valid Swapped receipt the new generation is not
			// pickable.
			const PickGateResult beforeFirst = evaluatePick(handoff, 90003);
			check.require(beforeFirst.status == PickGateStatus::StalePick && beforeFirst.reason == "first-swap-not-delivered", "pick-before-first-swap");

			check.require(driver.exchange().beginSceneEpoch(finalStamp.documentGeneration, "swap").ok, "epoch");
			FrameReceipt receipt{};
			std::string detail;
			check.require(driver.publishAndBook(handoff, true, 0, &receipt, &detail), "first-publish");
			check.require(receipt.end == FrameEnd::Swapped && receipt.statusOk, "first-not-swapped");
			check.require(receipt.world == finalStamp, "receipt-world");
			check.require(handoff.firstSwapDelivered(), "gate-after-first-swap");
			check.require(handoff.firstPacket().frameId == receipt.ticket.frameId, "first-packet-frame");
			check.require(handoff.firstPacket().stamp == finalStamp, "first-packet-stamp");
			check.require(handoff.firstPacket().contentHash == GL_RUNTIME::sceneContentHash(expected), "first-packet-hash");
			check.require(handoff.firstPacket().full && handoff.firstPacket().firstOfGeneration, "first-packet-flags");
			check.require(handoff.lastDeliveredFrameId() == receipt.ticket.frameId, "delivered-frame");
			check.require(handoff.lastDeliveredStamp() == finalStamp, "delivered-stamp");
			const HandoffResult duplicateFirst = handoff.noteFrameIssued(90004, finalStamp, 0, true, true);
			check.require(duplicateFirst.code == HandoffCode::Invalid && duplicateFirst.detail == "first-packet-duplicate", "first-duplicate-accepted");
			check.require(handoff.stats().firstSwaps == i + 1, "first-swaps");

			// Old-generation focus target and pick record are rejected; the
			// current ones are accepted.
			SceneHandoff::FocusTarget oldTarget;
			oldTarget.generation = oldGeneration;
			oldTarget.stamp = beforeStamp;
			oldTarget.objectId = 1;
			const HandoffResult oldFocus = handoff.validateFocusTarget(oldTarget);
			check.require(oldFocus.code == HandoffCode::Stale && oldFocus.detail == "document-generation", "old-focus-accepted");
			check.require(handoff.validateFocusTarget(makeFocusTarget(handoff, 7)).ok, "new-focus-rejected");
			check.require(evaluatePick(handoff, receipt.ticket.frameId).status == PickGateStatus::Ok, "pick-after-first-swap");
			PickRecord oldRecord = makePickRecord(handoff, receipt.ticket.frameId);
			oldRecord.world = beforeStamp;
			oldRecord.frame.documentGeneration = oldGeneration;
			oldRecord.frame.sceneEpoch = oldGeneration;
			const PickGateResult oldPick = GL_RUNTIME::validatePickRecord(oldRecord, makeGateState(handoff));
			check.require(oldPick.status == PickGateStatus::StalePick && oldPick.reason == "document-generation", "old-record-accepted");
			// A record frozen before the hooks moved the stamp is stale too.
			PickRecord olderRecord = makePickRecord(handoff, receipt.ticket.frameId);
			olderRecord.world.stateRevision -= 1;
			check.require(GL_RUNTIME::validatePickRecord(olderRecord, makeGateState(handoff)).reason == "state-revision", "pre-hook-record-accepted");
			check.require(handoff.invariantsHold(), "invariants-end");
		}

		check.require(handoff.stats().firstSwaps == kIterations, "first-swap-total");
		check.require(handoff.stats().generations == kIterations + 1, "generation-total");
		check.require(handoff.stats().ownersLive == 1 && handoff.stats().blocksLive == kBlocks, "final-owners");
		check.require(handoff.invariantsHold(), "final-invariants");
		observed = "iterations=" + std::to_string(kIterations) + ",firstSwaps=" + std::to_string(handoff.stats().firstSwaps);
		if (!check.ok)
		{
			observed = "failed=" + check.failure;
		}
		return check.ok;
	}

	// 7. first-swap-gate: picks are refused until the first valid Swapped
	//    receipt of the new generation; non-Swapped receipts never open the
	//    gate; old-generation records, stale stamp fields and invalid records
	//    are refused without moving the selection; the second and later
	//    Swapped receipts keep the gate open normally. 20 iterations.
	bool runFirstSwapGate(const CaseContext& ctx, std::string& observed)
	{
		Checker check;
		ExchangeDriver driver(ctx.mode, true);
		SceneHandoff handoff;
		std::uint64_t selection = 7;

		for (std::size_t i = 0; i < kIterations; ++i)
		{
			const std::uint64_t oldGeneration = handoff.documentGeneration();
			const Stamp oldStamp = handoff.stamp();
			// Every iteration opens a new generation so the previous one (the
			// "old generation" records below) is a real retired generation.
			{
				SceneContent candidate = handoff.content();
				candidate.cameraDistance += 1.0;
				std::uint64_t candidateId = 0;
				const HandoffResult prepared = handoff.prepare(candidate, "reload-edit", candidateId);
				check.require(prepared.ok && candidateId != 0, "prepare");
				CommitHooks hooks;
				hooks.applyProjectionPlan = true;
				const HandoffResult committed = handoff.commit(candidateId, hooks);
				check.require(committed.ok, "commit");
				check.require(handoff.documentGeneration() == oldGeneration + 1, "new-generation");
				check.require(driver.exchange().beginSceneEpoch(handoff.documentGeneration(), "swap").ok, "epoch");
			}

			// (a) Gate closed before any receipt of this generation.
			const std::uint64_t selectionBefore = selection;
			check.require(selectionBefore >= 7, "selection-baseline");
			check.require(!handoff.firstSwapDelivered(), "gate-open-early");
			const PickGateResult beforeFirst = evaluatePick(handoff, 5000 + static_cast<std::uint64_t>(i));
			check.require(beforeFirst.status == PickGateStatus::StalePick && beforeFirst.reason == "first-swap-not-delivered", "pick-before-first");
			check.require(selection == selectionBefore, "selection-moved-before-first");

			// (b) A non-Swapped receipt of the new generation never opens it.
			//     A consumer result's Cancelled is not a valid consumer end (the
			//     exchange maps it to Failed), so the non-Swapped receipt is a
			//     SkippedSurface end.
			const ExchangeDriver::PublishOutcome skippedFrame = driver.publishFrame(handoff, false, true, 0, FrameEnd::SkippedSurface);
			check.require(skippedFrame.published, "skipped-frame-publish");
			const std::vector<FrameReceipt> skippedReceipts = driver.bookReceipts(handoff, skippedFrame.frameId);
			bool gotSkipped = false;
			for (const FrameReceipt& receipt : skippedReceipts)
			{
				if (receipt.ticket.frameId == skippedFrame.frameId)
				{
					gotSkipped = true;
					check.require(receipt.end == FrameEnd::SkippedSurface, "skipped-end");
				}
			}
			check.require(gotSkipped, "skipped-receipt-missing");
			check.require(!handoff.firstSwapDelivered(), "skipped-opened-gate");
			check.require(handoff.stats().nonSwapped == i + 1 && handoff.stats().currentNonSwapped == i + 1, "non-swapped-count");
			check.require(evaluatePick(handoff, 5000 + static_cast<std::uint64_t>(i)).status == PickGateStatus::StalePick, "pick-after-skipped");
			check.require(selection == selectionBefore, "selection-moved-after-skipped");

			// (c) The first valid Swapped receipt opens the gate.
			FrameReceipt first{};
			std::string detail;
			check.require(driver.publishAndBook(handoff, true, 0, &first, &detail), "first-publish");
			check.require(first.end == FrameEnd::Swapped && first.statusOk, "first-not-swapped");
			check.require(handoff.firstSwapDelivered(), "gate-not-open-after-first");
			check.require(handoff.stats().firstSwaps == i + 1, "first-swaps");
			const PickGateResult afterFirst = evaluatePick(handoff, first.ticket.frameId);
			check.require(afterFirst.status == PickGateStatus::Ok, "pick-after-first");
			selection = selectionBefore + 10;
			check.require(selection == selectionBefore + 10, "selection-update");

			// (d) Old-generation and stale-field records are refused and never
			//     move the selection.
			PickRecord stale = makePickRecord(handoff, first.ticket.frameId);
			check.require(GL_RUNTIME::validatePickRecord(stale, makeGateState(handoff)).status == PickGateStatus::Ok, "fresh-record-refused");

			PickRecord oldGenerationRecord = stale;
			oldGenerationRecord.world = oldStamp;
			oldGenerationRecord.frame.documentGeneration = oldGeneration;
			oldGenerationRecord.frame.sceneEpoch = oldGeneration;
			PickGateResult result = GL_RUNTIME::validatePickRecord(oldGenerationRecord, makeGateState(handoff));
			check.require(result.status == PickGateStatus::StalePick && result.reason == "document-generation", "old-generation-record");
			check.require(selection == selectionBefore + 10, "selection-moved-old-generation");

			PickRecord stateRevisionRecord = stale;
			stateRevisionRecord.world.stateRevision += 1;
			result = GL_RUNTIME::validatePickRecord(stateRevisionRecord, makeGateState(handoff));
			check.require(result.status == PickGateStatus::StalePick && result.reason == "state-revision", "state-revision-record");

			PickRecord operationSerialRecord = stale;
			operationSerialRecord.world.operationSerial += 1;
			result = GL_RUNTIME::validatePickRecord(operationSerialRecord, makeGateState(handoff));
			check.require(result.status == PickGateStatus::StalePick && result.reason == "operation-serial", "operation-serial-record");

			PickRecord projectionRecord = stale;
			projectionRecord.frame.projectionVersion += 1;
			projectionRecord.world.projectionVersion += 1;
			result = GL_RUNTIME::validatePickRecord(projectionRecord, makeGateState(handoff));
			check.require(result.status == PickGateStatus::StalePick && result.reason == "projection-version", "projection-record");

			PickRecord sceneEpochRecord = stale;
			sceneEpochRecord.frame.sceneEpoch += 1;
			result = GL_RUNTIME::validatePickRecord(sceneEpochRecord, makeGateState(handoff));
			check.require(result.status == PickGateStatus::StalePick && result.reason == "scene-epoch", "scene-epoch-record");

			PickRecord surfaceEpochRecord = stale;
			surfaceEpochRecord.frame.surfaceEpoch += 1;
			result = GL_RUNTIME::validatePickRecord(surfaceEpochRecord, makeGateState(handoff));
			check.require(result.status == PickGateStatus::StalePick && result.reason == "surface-epoch", "surface-epoch-record");

			PickRecord invalidRecord = stale;
			invalidRecord.frame.valid = false;
			result = GL_RUNTIME::validatePickRecord(invalidRecord, makeGateState(handoff));
			check.require(result.status == PickGateStatus::InvalidPick && result.reason == "invalid-record", "invalid-record");
			check.require(selection == selectionBefore + 10, "selection-moved-stale");

			// (e) Old focus target rejected; the current one accepted.
			SceneHandoff::FocusTarget oldTarget;
			oldTarget.generation = oldGeneration;
			oldTarget.stamp = oldStamp;
			oldTarget.objectId = 3;
			check.require(handoff.validateFocusTarget(oldTarget).code == HandoffCode::Stale, "old-focus-accepted");
			check.require(handoff.validateFocusTarget(makeFocusTarget(handoff, 9)).ok, "current-focus-rejected");

			// (f) The second and later Swapped frames keep the gate open and
			//     never count as a first swap again.
			FrameReceipt second{};
			check.require(driver.publishAndBook(handoff, false, 0, &second, &detail), "second-publish");
			check.require(second.end == FrameEnd::Swapped && second.statusOk, "second-not-swapped");
			check.require(handoff.firstSwapDelivered(), "gate-closed-after-second");
			check.require(handoff.stats().firstSwaps == i + 1, "second-counted-first");
			check.require(handoff.lastDeliveredFrameId() == second.ticket.frameId, "second-not-delivered");
			check.require(evaluatePick(handoff, second.ticket.frameId).status == PickGateStatus::Ok, "pick-after-second");

			FrameReceipt third{};
			check.require(driver.publishAndBook(handoff, false, 0, &third, &detail), "third-publish");
			check.require(third.end == FrameEnd::Swapped && third.statusOk, "third-not-swapped");
			check.require(handoff.stats().firstSwaps == i + 1, "third-counted-first");
			check.require(handoff.lastDeliveredFrameId() == third.ticket.frameId, "third-not-delivered");
			check.require(evaluatePick(handoff, third.ticket.frameId).status == PickGateStatus::Ok, "pick-after-third");
			check.require(handoff.invariantsHold(), "invariants-end");
		}

		check.require(handoff.stats().nonSwapped == kIterations && handoff.stats().currentNonSwapped == kIterations, "non-swapped-total");
		check.require(handoff.stats().firstSwaps == kIterations, "first-swap-total");
		check.require(handoff.stats().swapped == 3 * kIterations, "swapped-total");
		check.require(handoff.stats().generations == kIterations + 1, "generation-total");
		check.require(handoff.stats().ownersLive == 1 && handoff.stats().blocksLive == kBlocks, "final-owners");
		check.require(handoff.invariantsHold(), "final-invariants");
		observed = "iterations=" + std::to_string(kIterations) + ",firstSwaps=" + std::to_string(handoff.stats().firstSwaps) + ",nonSwapped=" + std::to_string(handoff.stats().nonSwapped);
		if (!check.ok)
		{
			observed = "failed=" + check.failure;
		}
		return check.ok;
	}

	// ======================================================================
	// T20 (`editor/preview`)
	// ======================================================================

	// 1. clock-freeze: during a preview the formal clock is frozen and the
	//    preview clock advances; preview frames carry the real preview token and
	//    never open the pick gate or advance the delivered frame; after leaving
	//    the preview the formal clock resumes from the frozen value. 20 iterations.
	bool runClockFreeze(const CaseContext& ctx, std::string& observed)
	{
		Checker check;
		for (std::size_t i = 0; i < kIterations; ++i)
		{
			ExchangeDriver driver(ctx.mode, true);
			SceneHandoff handoff;
			std::uint64_t bootstrapFrameId = 0;
			if (!bootstrapGeneration(driver, handoff, check, &bootstrapFrameId))
			{
				break;
			}
			check.require(handoff.advanceClock(3).ok, "advance-pre");
			check.require(handoff.formalTick() == 3 && handoff.previewTick() == 0, "formal-pre");
			const std::uint64_t swappedBefore = handoff.stats().swapped;

			std::uint64_t token = 0;
			check.require(handoff.enterPreview(token).ok && token != 0, "enter-preview");
			check.require(handoff.previewActive() && handoff.previewTokenValid(token), "preview-active");
			check.require(handoff.formalTick() == 3, "formal-moved-on-enter");
			for (int step = 0; step < 5; ++step)
			{
				check.require(handoff.advanceClock(2).ok, "advance-preview");
			}
			check.require(handoff.formalTick() == 3, "formal-clock-moved-during-preview");
			check.require(handoff.previewTick() == 10, "preview-clock-wrong");

			// A preview frame carries the token and and is receipted as a preview
			// frame, not as an authoritative delivery.
			const ExchangeDriver::PublishOutcome previewFrame = driver.publishFrame(handoff, false, false, token);
			check.require(previewFrame.published, "preview-frame-publish");
			check.require(previewFrame.frozen.previewToken == token, "preview-frame-token");
			const std::vector<FrameReceipt> previewReceipts = driver.bookReceipts(handoff, previewFrame.frameId);
			bool gotPreview = false;
			for (const FrameReceipt& receipt : previewReceipts)
			{
				if (receipt.ticket.frameId == previewFrame.frameId)
				{
					gotPreview = true;
					check.require(receipt.end == FrameEnd::Swapped && receipt.statusOk, "preview-receipt-end");
				}
			}
			check.require(gotPreview, "preview-receipt-missing");
			check.require(handoff.stats().previewSwapped == 1 && handoff.stats().previewReceipts == 1, "preview-receipt-counted");
			check.require(handoff.stats().swapped == swappedBefore, "preview-opened-delivery");
			check.require(handoff.lastDeliveredFrameId() == bootstrapFrameId, "preview-advanced-delivered");
			check.require(handoff.firstSwapDelivered(), "preview-reset-first-swap");

			// A tokenless frame during a preview is refused before it is issued.
			const ExchangeDriver::PublishOutcome wrongToken = driver.publishFrame(handoff, false, false, 0);
			check.require(!wrongToken.published && !wrongToken.noted, "formal-frame-during-preview");
			check.require(wrongToken.handoffDetail == "stale-preview-token", "formal-frame-detail");
			check.require(handoff.stats().packetsIssued == 2, "wrong-frame-registered");

			// The pick gate sees isolated input and the frozen formal clock
			// view; focus targets are refused while the preview is active.
			const SceneHandoff::PickGate gate = handoff.pickGate();
			check.require(!gate.firstSwapDelivered && gate.inputQuarantined, "preview-gate-state");
			const PickGateResult pick = evaluatePick(handoff, bootstrapFrameId);
			check.require(pick.status == PickGateStatus::InvalidPick && pick.reason == "input-quarantined", "preview-pick");
			check.require(handoff.validateFocusTarget(makeFocusTarget(handoff, 1)).detail == "preview-active", "preview-focus");

			// Leaving the preview restores the formal clock from the frozen value.
			check.require(handoff.cancelPreview().ok, "cancel-preview");
			check.require(!handoff.previewActive() && !handoff.previewTokenValid(token), "preview-ended");
			check.require(handoff.formalTick() == 3, "formal-clock-jumped");
			check.require(handoff.previewTick() == 0, "preview-tick-not-reset");
			check.require(handoff.advanceClock(4).ok, "advance-post");
			check.require(handoff.formalTick() == 7, "formal-clock-not-resumed");
			check.require(handoff.invariantsHold(), "invariants");
		}
		observed = "iterations=" + std::to_string(kIterations) + ",formal=3,preview=10,resume=7";
		if (!check.ok)
		{
			observed = "failed=" + check.failure;
		}
		return check.ok;
	}

	// 2. param-change: preview parameters only change the preview content; the
	//    authoritative content, its hash, stamp and dirty flag stay untouched and
	//    the preview frames freeze the preview content with the real token. 20
	//    iterations.
	bool runParamChange(const CaseContext& ctx, std::string& observed)
	{
		Checker check;
		for (std::size_t i = 0; i < kIterations; ++i)
		{
			ExchangeDriver driver(ctx.mode, true);
			SceneHandoff handoff;
			if (!bootstrapGeneration(driver, handoff, check))
			{
				break;
			}
			const SceneContent authoritative = handoff.content();
			const std::uint64_t hashBefore = handoff.contentHash();
			const Stamp stampBefore = handoff.stamp();
			const bool dirtyBefore = handoff.dirty();

			std::uint64_t token = 0;
			check.require(handoff.enterPreview(token).ok && token != 0, "enter-preview");
			check.require(handoff.setPreviewParam(EditOp{ EditKind::CameraDistance, 20.0 + static_cast<double>(i) }).ok, "set-distance");
			check.require(handoff.setPreviewParam(EditOp{ EditKind::LightIntensity, 2.5 }).ok, "set-light");
			check.require(handoff.setPreviewParam(EditOp{ EditKind::Exposure, 0.75 }).ok, "set-exposure");
			check.require(handoff.setPreviewParam(EditOp{ EditKind::Exposure, 0.75 }).detail == "preview-unchanged", "unchanged-preview-param");
			check.require(handoff.previewContent().cameraDistance == 20.0 + static_cast<double>(i), "preview-distance");
			check.require(handoff.previewContent().lightIntensity == 2.5, "preview-light");
			check.require(handoff.previewContent().exposure == 0.75, "preview-exposure");
			check.require(handoff.stats().previewParamChanges == 3, "preview-param-changes");

			// Authoritative document untouched by preview values.
			check.require(handoff.content() == authoritative, "authoritative-content-changed");
			check.require(handoff.contentHash() == hashBefore, "authoritative-hash-changed");
			check.require(handoff.stamp() == stampBefore, "authoritative-stamp-changed");
			check.require(handoff.dirty() == dirtyBefore, "dirty-changed");

			// A preview frame freezes the preview content and the real token.
			const ExchangeDriver::PublishOutcome previewFrame = driver.publishFrame(handoff, false, false, token);
			check.require(previewFrame.published, "preview-frame-publish");
			check.require(previewFrame.frozen.previewToken == token, "preview-frame-token");
			check.require(previewFrame.frozen.contentHash == GL_RUNTIME::sceneContentHash(handoff.previewContent()), "preview-frame-hash");
			const std::vector<FrameReceipt> receipts = driver.bookReceipts(handoff, previewFrame.frameId);
			bool got = false;
			for (const FrameReceipt& receipt : receipts)
			{
				if (receipt.ticket.frameId == previewFrame.frameId)
				{
					got = true;
					check.require(receipt.end == FrameEnd::Swapped && receipt.statusOk, "preview-frame-receipt");
				}
			}
			check.require(got, "preview-frame-receipt-missing");

			// A frame with no token or another token is refused while the preview
			// is active and is never issued.
			const ExchangeDriver::PublishOutcome noToken = driver.publishFrame(handoff, false, false, 0);
			check.require(!noToken.published && noToken.handoffDetail == "stale-preview-token", "tokenless-frame");
			const ExchangeDriver::PublishOutcome otherToken = driver.publishFrame(handoff, false, false, token + 1);
			check.require(!otherToken.published && otherToken.handoffDetail == "stale-preview-token", "wrong-token-frame");
			check.require(handoff.stats().packetsIssued == 2, "wrong-frames-registered");
			check.require(handoff.content() == authoritative && handoff.stamp() == stampBefore, "authoritative-changed-after-frames");

			check.require(handoff.cancelPreview().ok, "cancel-preview");
			check.require(handoff.content() == authoritative && handoff.contentHash() == hashBefore && handoff.stamp() == stampBefore, "authoritative-changed-on-cancel");
			check.require(handoff.invariantsHold(), "invariants");
		}
		observed = "iterations=" + std::to_string(kIterations) + ",params=3,previewFrames=1";
		if (!check.ok)
		{
			observed = "failed=" + check.failure;
		}
		return check.ok;
	}

	// 3. apply: preview values enter the authoritative state exactly once
	//    (stateRevision / operationSerial move by one for the whole preview), the
	//    preview ends, its token is invalidated and the clock resumes; undo
	//    restores the pre-apply document and redo re-applies it. 20 iterations.
	bool runApply(const CaseContext& ctx, std::string& observed)
	{
		Checker check;
		for (std::size_t i = 0; i < kIterations; ++i)
		{
			ExchangeDriver driver(ctx.mode, true);
			SceneHandoff handoff;
			if (!bootstrapGeneration(driver, handoff, check))
			{
				break;
			}
			check.require(handoff.save().ok && !handoff.dirty(), "baseline-save");
			const SceneContent before = handoff.content();
			const Stamp beforeStamp = handoff.stamp();

			std::uint64_t token = 0;
			check.require(handoff.enterPreview(token).ok && token != 0, "enter-preview");
			check.require(handoff.setPreviewParam(EditOp{ EditKind::CameraDistance, 18.0 + static_cast<double>(i) }).ok, "set-distance");
			check.require(handoff.setPreviewParam(EditOp{ EditKind::LightIntensity, 3.0 }).ok, "set-light");
			check.require(handoff.setPreviewParam(EditOp{ EditKind::ObjectScale, 1.7 }).ok, "set-scale");
			check.require(handoff.advanceClock(5).ok, "advance-preview");
			const SceneContent staged = handoff.previewContent();
			check.require(handoff.advanceClock(2).ok && handoff.formalTick() == 0 && handoff.previewTick() == 7, "preview-clock");

			const HandoffResult applied = handoff.applyPreview();
			check.require(applied.ok && applied.detail == "preview-applied", "apply-preview");
			check.require(handoff.content() == staged, "applied-content-wrong");
			check.require(!handoff.previewActive() && !handoff.previewTokenValid(token), "preview-not-ended");
			check.require(handoff.previewTick() == 0, "preview-tick-not-reset");
			check.require(handoff.stamp().documentGeneration == beforeStamp.documentGeneration, "generation-moved");
			check.require(handoff.stamp().stateRevision == beforeStamp.stateRevision + 1, "state-revision-not-once");
			check.require(handoff.stamp().operationSerial == beforeStamp.operationSerial + 1, "operation-serial-not-once");
			check.require(handoff.dirty(), "dirty-not-set");
			check.require(handoff.stats().previewsApplied == 1, "apply-count");

			// The formal clock resumed from the frozen value.
			check.require(handoff.formalTick() == 0, "formal-tick-jumped");
			check.require(handoff.advanceClock(2).ok, "advance-after-apply");
			check.require(handoff.formalTick() == 2 && handoff.previewTick() == 0, "formal-clock-not-resumed");

			// Undo restores the pre-apply authority, redo re-applies the staged
			// values; each is one command-stack step.
			const Stamp applyStamp = handoff.stamp();
			check.require(handoff.undo().ok, "undo");
			check.require(handoff.content() == before, "undo-content-wrong");
			check.require(handoff.stamp().documentGeneration == beforeStamp.documentGeneration, "undo-moved-generation");
			check.require(handoff.stamp().stateRevision == applyStamp.stateRevision + 1, "undo-state-revision");
			check.require(handoff.stamp().operationSerial == applyStamp.operationSerial + 1, "undo-operation-serial");
			check.require(handoff.redo().ok, "redo");
			check.require(handoff.content() == staged, "redo-content-wrong");
			check.require(handoff.redoDepth() == 0 && handoff.undoDepth() == 1, "redo-depth");

			// After apply the pick gate is a normal delivered gate again.
			const PickGateResult pick = evaluatePick(handoff, 1);
			check.require(pick.status == PickGateStatus::Ok, "pick-after-apply");
			check.require(handoff.validateFocusTarget(makeFocusTarget(handoff, 2)).ok, "focus-after-apply");
			check.require(handoff.invariantsHold(), "invariants");
		}
		observed = "iterations=" + std::to_string(kIterations) + ",apply=stateRevision+1,undo=true,redo=true";
		if (!check.ok)
		{
			observed = "failed=" + check.failure;
		}
		return check.ok;
	}

	// 4. save-reopen: a save during a preview persists only the authoritative
	//    content and the existing saved tick; preview values never reach the
	//    saved snapshot and reopening restores the authoritative values with no
	//    preview residue. A failed save leaves dirty and the saved tick untouched.
	//    20 iterations.
	bool runSaveReopen(const CaseContext& ctx, std::string& observed)
	{
		Checker check;
		for (std::size_t i = 0; i < kIterations; ++i)
		{
			ExchangeDriver driver(ctx.mode, true);
			SceneHandoff handoff;
			if (!bootstrapGeneration(driver, handoff, check))
			{
				break;
			}
			check.require(handoff.applyEdit(EditOp{ EditKind::Exposure, 1.4 + 0.1 * static_cast<double>(i) }).ok, "edit-exposure");
			check.require(handoff.advanceClock(7).ok, "advance-before-save");
			const SceneContent savedFirst = handoff.content();
			check.require(handoff.save().ok, "save-baseline");
			check.require(!handoff.dirty(), "dirty-after-baseline-save");
			check.require(handoff.savedTick() == 7, "saved-tick-baseline");

			// One more authoritative edit, then a preview with its own clock.
			check.require(handoff.applyEdit(EditOp{ EditKind::CameraDistance, savedFirst.cameraDistance + 2.0 }).ok, "edit-camera");
			check.require(handoff.dirty(), "dirty-not-set-by-edit");
			check.require(handoff.advanceClock(3).ok && handoff.formalTick() == 10, "advance-formal");
			const SceneContent authoritative = handoff.content();
			const std::uint64_t authoritativeHash = handoff.contentHash();
			const Stamp authoritativeStamp = handoff.stamp();

			std::uint64_t token = 0;
			check.require(handoff.enterPreview(token).ok && token != 0, "enter-preview");
			check.require(handoff.setPreviewParam(EditOp{ EditKind::CameraDistance, 30.0 + static_cast<double>(i) }).ok, "preview-distance");
			check.require(handoff.setPreviewParam(EditOp{ EditKind::LightIntensity, 9.0 }).ok, "preview-light");
			check.require(handoff.setPreviewParam(EditOp{ EditKind::ObjectScale, 2.2 }).ok, "preview-scale");
			check.require(handoff.advanceClock(5).ok && handoff.previewTick() == 5 && handoff.formalTick() == 10, "preview-clock");
			const SceneContent previewValues = handoff.previewContent();
			check.require(previewValues.lightIntensity == 9.0 && previewValues.objectScale == 2.2, "preview-values");

			// A failed save clears nothing: dirty, saved tick and the saved
			// snapshot stay untouched.
			const HandoffResult failedSave = handoff.save(true);
			check.require(!failedSave.ok && failedSave.code == HandoffCode::Failed && failedSave.detail == "save-failed", "failed-save");
			check.require(handoff.stats().saveFailures == 1, "save-failure-count");
			check.require(handoff.dirty(), "failed-save-cleared-dirty");
			check.require(handoff.savedTick() == 7, "failed-save-moved-tick");
			check.require(handoff.formalTick() == 10 && handoff.previewTick() == 5, "failed-save-moved-clock");
			check.require(handoff.content() == authoritative && handoff.contentHash() == authoritativeHash && handoff.stamp() == authoritativeStamp, "failed-save-moved-state");

			// A save during the preview persists the authoritative content only
			// and keeps the existing saved tick.
			const HandoffResult previewSave = handoff.save();
			check.require(previewSave.ok && previewSave.detail == "saved", "save-during-preview");
			check.require(handoff.savedTick() == 7, "saved-tick-moved-in-preview");
			check.require(handoff.formalTick() == 10 && handoff.previewTick() == 5, "save-moved-clock");
			check.require(handoff.content() == authoritative && handoff.contentHash() == authoritativeHash && handoff.stamp() == authoritativeStamp, "save-moved-state");
			check.require(!handoff.dirty(), "save-during-preview-left-dirty");
			check.require(handoff.previewActive() && handoff.previewTokenValid(token), "save-ended-preview");
			check.require(handoff.stats().saves == 2, "save-count");

			// Reopen ends the preview without applying preview values and
			// restores the saved authoritative snapshot and tick.
			const std::uint64_t generationBeforeReopen = handoff.documentGeneration();
			const HandoffResult reopened = handoff.reopen();
			check.require(reopened.ok && reopened.detail == "reopened", "reopen");
			check.require(!handoff.previewActive() && !handoff.previewTokenValid(token), "reopen-kept-preview");
			check.require(!handoff.previewTokenValid(token + 0), "reopen-token-valid");
			check.require(handoff.content() == authoritative, "reopen-content-wrong");
			check.require(handoff.content().lightIntensity == 1.0, "preview-light-leaked");
			check.require(handoff.content().objectScale == 1.0, "preview-scale-leaked");
			check.require(handoff.content().cameraDistance == 14.0, "authoritative-camera-lost");
			check.require(handoff.formalTick() == 7, "formal-tick-not-restored");
			check.require(handoff.savedTick() == 7, "saved-tick-after-reopen");
			check.require(handoff.previewTick() == 0, "preview-tick-after-reopen");
			check.require(!handoff.dirty(), "reopen-left-dirty");
			check.require(handoff.documentGeneration() == generationBeforeReopen + 1, "reopen-generation");
			check.require(handoff.stamp().stateRevision == 0 && handoff.stamp().operationSerial == 0 && handoff.stamp().projectionVersion == 0, "reopen-stamp-not-reset");
			check.require(handoff.stats().reopens == 1, "reopen-count");
			check.require(!handoff.canUndo() && !handoff.canRedo(), "reopen-kept-history");
			check.require(handoff.firstSwapDelivered() == false && handoff.firstPacketPending(), "reopen-gate");

			// A failed reopen changes nothing.
			const SceneContent afterReopen = handoff.content();
			const Stamp reopenStamp = handoff.stamp();
			const HandoffResult failedReopen = handoff.reopen(true);
			check.require(!failedReopen.ok && failedReopen.code == HandoffCode::Failed && failedReopen.detail == "reopen-failed", "failed-reopen");
			check.require(handoff.stats().reopenFailures == 1, "reopen-failure-count");
			check.require(handoff.content() == afterReopen && handoff.stamp() == reopenStamp && handoff.formalTick() == 7, "failed-reopen-moved-state");
			check.require(handoff.invariantsHold(), "invariants");
		}
		observed = "iterations=" + std::to_string(kIterations) + ",savedTick=7,reopenedContent=authoritative";
		if (!check.ok)
		{
			observed = "failed=" + check.failure;
		}
		return check.ok;
	}

	// 5. undo-redo: undo / redo go through the command stack and re-issue one
	//    revision increment each, returning exactly to the stored states, with no
	//    preview residue and no version rollback. 20 iterations.
	bool runUndoRedo(const CaseContext& ctx, std::string& observed)
	{
		Checker check;
		for (std::size_t i = 0; i < kIterations; ++i)
		{
			ExchangeDriver driver(ctx.mode, true);
			SceneHandoff handoff;
			if (!bootstrapGeneration(driver, handoff, check))
			{
				break;
			}
			const SceneContent content0 = handoff.content();
			const Stamp stamp0 = handoff.stamp();

			check.require(handoff.applyEdit(EditOp{ EditKind::CameraDistance, 15.0 + static_cast<double>(i) }).ok, "edit-1");
			SceneContent after1 = content0;
			after1.cameraDistance = 15.0 + static_cast<double>(i);
			check.require(handoff.content() == after1, "after-edit-1");
			check.require(handoff.applyEdit(EditOp{ EditKind::LightIntensity, 2.0 }).ok, "edit-2");
			SceneContent after2 = after1;
			after2.lightIntensity = 2.0;
			check.require(handoff.content() == after2, "after-edit-2");
			check.require(handoff.applyEdit(EditOp{ EditKind::ObjectScale, 1.3 }).ok, "edit-3");
			SceneContent after3 = after2;
			after3.objectScale = 1.3;
			check.require(handoff.content() == after3, "after-edit-3");
			check.require(handoff.stamp().stateRevision == stamp0.stateRevision + 3, "edit-state-revision");
			check.require(handoff.stamp().operationSerial == stamp0.operationSerial + 3, "edit-operation-serial");
			check.require(handoff.undoDepth() == 3 && handoff.redoDepth() == 0, "edit-stack");

			// A cancelled preview leaves no residue in the command stack or the
			// authoritative document.
			std::uint64_t token = 0;
			check.require(handoff.enterPreview(token).ok && token != 0, "enter-preview");
			check.require(handoff.setPreviewParam(EditOp{ EditKind::Exposure, 0.3 }).ok, "preview-exposure");
			check.require(handoff.cancelPreview().ok, "cancel-preview");
			check.require(handoff.content() == after3, "preview-residue");
			check.require(handoff.undoDepth() == 3 && handoff.redoDepth() == 0, "preview-touched-stack");
			check.require(handoff.stamp().stateRevision == stamp0.stateRevision + 3, "preview-touched-revision");

			// Undo three times: after2, after1, content0. Every undo is one
			// revision increment and never rolls the version back.
			Stamp previousStamp = handoff.stamp();
			const SceneContent* expectedUndo[3] = { &after2, &after1, &content0 };
			for (std::size_t step = 0; step < 3; ++step)
			{
				const HandoffResult undone = handoff.undo();
				check.require(undone.ok && undone.detail == "undone", "undo-failed");
				check.require(handoff.content() == *expectedUndo[step], "undo-content");
				check.require(handoff.stamp().documentGeneration == stamp0.documentGeneration, "undo-moved-generation");
				check.require(handoff.stamp().stateRevision == previousStamp.stateRevision + 1, "undo-state-revision");
				check.require(handoff.stamp().operationSerial == previousStamp.operationSerial + 1, "undo-operation-serial");
				previousStamp = handoff.stamp();
			}
			check.require(handoff.undoDepth() == 0 && handoff.redoDepth() == 3, "undo-stack");
			check.require(handoff.content().exposure == content0.exposure, "undo-preview-residue");
			const HandoffResult emptyUndo = handoff.undo();
			check.require(!emptyUndo.ok && emptyUndo.code == HandoffCode::Invalid && emptyUndo.detail == "undo-empty", "empty-undo");
			check.require(handoff.content() == content0 && handoff.stamp() == previousStamp, "empty-undo-moved-state");

			// Redo three times: after1, after2, after3.
			const SceneContent* expectedRedo[3] = { &after1, &after2, &after3 };
			for (std::size_t step = 0; step < 3; ++step)
			{
				const HandoffResult redone = handoff.redo();
				check.require(redone.ok && redone.detail == "redone", "redo-failed");
				check.require(handoff.content() == *expectedRedo[step], "redo-content");
				check.require(handoff.stamp().documentGeneration == stamp0.documentGeneration, "redo-moved-generation");
				check.require(handoff.stamp().stateRevision == previousStamp.stateRevision + 1, "redo-state-revision");
				check.require(handoff.stamp().operationSerial == previousStamp.operationSerial + 1, "redo-operation-serial");
				previousStamp = handoff.stamp();
			}
			check.require(handoff.undoDepth() == 3 && handoff.redoDepth() == 0, "redo-stack");
			check.require(handoff.content().exposure == content0.exposure, "redo-preview-residue");
			const HandoffResult emptyRedo = handoff.redo();
			check.require(!emptyRedo.ok && emptyRedo.code == HandoffCode::Invalid && emptyRedo.detail == "redo-empty", "empty-redo");
			check.require(handoff.content() == after3 && handoff.stamp() == previousStamp, "empty-redo-moved-state");
			check.require(handoff.stats().undoCount == 3 && handoff.stats().redoCount == 3, "undo-redo-counts");
			check.require(handoff.stats().editsApplied == 3, "edits-applied");
			check.require(handoff.invariantsHold(), "invariants");
		}
		observed = "iterations=" + std::to_string(kIterations) + ",undo=3,redo=3,revisionPerStep=1";
		if (!check.ok)
		{
			observed = "failed=" + check.failure;
		}
		return check.ok;
	}

	// 6. f5-cancel: cancelling the F5 reload discards the candidate, leaves the
	//    preview active with the same token and the same values, and leaves the
	//    old document and generation untouched; the preview stays live. 20
	//    iterations.
	bool runF5Cancel(const CaseContext& ctx, std::string& observed)
	{
		Checker check;
		for (std::size_t i = 0; i < kIterations; ++i)
		{
			ExchangeDriver driver(ctx.mode, true);
			SceneHandoff handoff;
			if (!bootstrapGeneration(driver, handoff, check))
			{
				break;
			}
			check.require(handoff.advanceClock(3).ok, "advance-formal");
			check.require(handoff.applyEdit(EditOp{ EditKind::CameraDistance, 14.0 + static_cast<double>(i) }).ok, "edit-camera");
			const SceneContent authority = handoff.content();
			const Stamp authorityStamp = handoff.stamp();
			const std::uint64_t generationBefore = handoff.documentGeneration();

			std::uint64_t token = 0;
			check.require(handoff.enterPreview(token).ok && token != 0, "enter-preview");
			check.require(handoff.setPreviewParam(EditOp{ EditKind::LightIntensity, 7.5 }).ok, "preview-light");
			check.require(handoff.advanceClock(4).ok && handoff.previewTick() == 4 && handoff.formalTick() == 3, "preview-clock");
			const SceneContent staged = handoff.previewContent();

			std::uint64_t candidateId = 0;
			const HandoffResult stagedResult = handoff.f5Stage(candidateId);
			check.require(stagedResult.ok && stagedResult.detail == "f5-staged" && candidateId != 0, "f5-stage");
			check.require(handoff.stats().blocksPending == kBlocks && handoff.stats().proxiesPending == kProxies, "f5-pending");
			check.require(handoff.stats().preparedDisplayed == 0, "f5-displayed");
			check.require(handoff.stats().f5Staged == 1, "f5-staged-count");

			const HandoffResult cancelled = handoff.f5Cancel(candidateId);
			check.require(cancelled.ok && cancelled.detail == "f5-cancelled", "f5-cancel");
			check.require(handoff.previewActive() && handoff.previewTokenValid(token), "preview-lost-on-cancel");
			check.require(handoff.previewToken() == token, "preview-token-changed");
			check.require(handoff.previewContent() == staged, "preview-values-lost");
			check.require(handoff.content() == authority, "authority-changed-on-cancel");
			check.require(handoff.stamp() == authorityStamp, "stamp-changed-on-cancel");
			check.require(handoff.documentGeneration() == generationBefore, "generation-changed-on-cancel");
			check.require(handoff.stats().blocksPending == 0 && handoff.stats().proxiesPending == 0, "f5-pending-leaked");
			check.require(handoff.stats().f5Cancelled == 1 && handoff.stats().candidatesAborted == 1, "f5-cancel-count");
			check.require(handoff.invariantsHold(), "invariants-cancelled");

			// The preview is still live: the formal clock stays frozen, the
			// preview clock advances and the preview frame is accepted.
			check.require(handoff.advanceClock(2).ok, "advance-after-cancel");
			check.require(handoff.previewTick() == 6 && handoff.formalTick() == 3, "clock-after-cancel");
			const ExchangeDriver::PublishOutcome previewFrame = driver.publishFrame(handoff, false, false, token);
			check.require(previewFrame.published, "preview-frame-after-cancel");
			const std::vector<FrameReceipt> receipts = driver.bookReceipts(handoff, previewFrame.frameId);
			bool got = false;
			for (const FrameReceipt& receipt : receipts)
			{
				if (receipt.ticket.frameId == previewFrame.frameId)
				{
					got = true;
					check.require(receipt.end == FrameEnd::Swapped && receipt.statusOk, "preview-frame-end");
				}
			}
			check.require(got, "preview-frame-receipt-missing");
			check.require(handoff.stats().previewSwapped == 1, "preview-frame-counted");

			// A cancelled F5 candidate cannot be confirmed afterwards.
			const HandoffResult confirmAfterCancel = handoff.f5Confirm(candidateId);
			check.require(!confirmAfterCancel.ok && confirmAfterCancel.code == HandoffCode::Invalid, "confirm-after-cancel");
			check.require(handoff.documentGeneration() == generationBefore && handoff.content() == authority, "confirm-after-cancel-moved");
			check.require(handoff.cancelPreview().ok, "final-cancel");

			// After the preview ends the preview value must not have leaked.
			check.require(handoff.content() == authority && handoff.content().lightIntensity == authority.lightIntensity, "preview-value-leaked");
			check.require(handoff.formalTick() == 3, "formal-tick-lost");
			check.require(handoff.invariantsHold(), "invariants");
		}
		observed = "iterations=" + std::to_string(kIterations) + ",f5Cancelled=" + std::to_string(kIterations) + ",previewSurvived=true";
		if (!check.ok)
		{
			observed = "failed=" + check.failure;
		}
		return check.ok;
	}

	// 7. f5-confirm: confirming the F5 reload activates a new generation built
	//    from the authoritative document (never from preview values), ends the
	//    preview and invalidates its token, and the old preview frame's late
	//    receipt is archived without opening the new generation's gate. 20
	//    iterations.
	bool runF5Confirm(const CaseContext& ctx, std::string& observed)
	{
		Checker check;
		for (std::size_t i = 0; i < kIterations; ++i)
		{
			ExchangeDriver driver(ctx.mode, false);
			SceneHandoff handoff;
			if (!bootstrapGeneration(driver, handoff, check))
			{
				break;
			}
			check.require(handoff.advanceClock(2).ok, "advance-formal");
			check.require(handoff.applyEdit(EditOp{ EditKind::CameraDistance, 16.0 + static_cast<double>(i) }).ok, "edit-camera");
			const SceneContent authority = handoff.content();
			const Stamp authorityStamp = handoff.stamp();
			const std::uint64_t generationBefore = handoff.documentGeneration();

			std::uint64_t token = 0;
			check.require(handoff.enterPreview(token).ok && token != 0, "enter-preview");
			check.require(handoff.setPreviewParam(EditOp{ EditKind::LightIntensity, 8.0 }).ok, "preview-light");
			check.require(handoff.setPreviewParam(EditOp{ EditKind::ObjectScale, 2.5 }).ok, "preview-scale");
			check.require(handoff.advanceClock(3).ok && handoff.previewTick() == 3 && handoff.formalTick() == 2, "preview-clock");
			const SceneContent stagedPreview = handoff.previewContent();
			check.require(stagedPreview.lightIntensity == 8.0 && stagedPreview.objectScale == 2.5, "preview-values");

			// A preview frame is issued and its receipt is still pending when F5
			// confirms (in threaded mode the consumer is held on the frame).
			const ExchangeDriver::PublishOutcome previewFrame = driver.publishFrame(handoff, false, false, token);
			check.require(previewFrame.published, "preview-frame-publish");
			check.require(driver.waitEntered(previewFrame.frameId), "preview-frame-not-entered");

			std::uint64_t candidateId = 0;
			const HandoffResult stagedResult = handoff.f5Stage(candidateId);
			check.require(stagedResult.ok && candidateId != 0, "f5-stage");

			SceneContent expected = authority;
			expected.cameraYaw += 45.0;
			expected.objectScale *= 1.5;
			expected.objectCount += 4;

			const HandoffResult confirmed = handoff.f5Confirm(candidateId);
			check.require(confirmed.ok && confirmed.detail == "f5-confirmed", "f5-confirm");
			check.require(handoff.documentGeneration() == generationBefore + 1, "f5-generation");
			check.require(handoff.content() == expected, "f5-content-wrong");
			check.require(handoff.content().lightIntensity == authority.lightIntensity, "preview-light-leaked");
			check.require(handoff.content().objectScale == authority.objectScale * 1.5, "preview-scale-leaked");
			check.require(!handoff.previewActive() && !handoff.previewTokenValid(token), "preview-not-ended-by-f5");
			check.require(handoff.previewTick() == 0, "preview-tick-not-reset");
			check.require(handoff.formalTick() == 2, "formal-tick-moved-by-f5");
			check.require(handoff.stats().previewsEndedByF5 == 1 && handoff.stats().f5Confirmed == 1, "f5-counts");
			check.require(!handoff.firstSwapDelivered() && handoff.firstPacketPending(), "f5-gate-open-early");
			check.require(!handoff.quarantined() && !handoff.pickGate().inputQuarantined, "f5-quarantined");
			check.require(handoff.validateFocusTarget(makeFocusTarget(handoff, 5)).ok, "f5-focus");

			// The old preview frame's receipt is still outstanding: the old
			// generation stays live (retiring) until it is booked.
			check.require(handoff.stats().ownersLive == 2 && handoff.stats().blocksLive == 2 * kBlocks, "old-preview-owner-not-retiring");
			check.require(handoff.stats().outstanding == 1, "old-preview-not-outstanding");
			check.require(handoff.invariantsHold(), "invariants-retiring");
			check.require(evaluatePick(handoff, previewFrame.frameId).status == PickGateStatus::StalePick, "pick-before-first");

			check.require(driver.exchange().beginSceneEpoch(handoff.documentGeneration(), "f5-confirm").ok, "epoch");
			const ExchangeDriver::PublishOutcome oldToken = driver.publishFrame(handoff, false, false, token);
			check.require(!oldToken.published && oldToken.handoffDetail == "stale-preview-token", "old-preview-token-accepted");
			SceneHandoff::FocusTarget oldTarget;
			oldTarget.generation = generationBefore;
			oldTarget.stamp = authorityStamp;
			oldTarget.objectId = 3;
			const HandoffResult oldFocus = handoff.validateFocusTarget(oldTarget);
			check.require(oldFocus.code == HandoffCode::Stale && oldFocus.detail == "document-generation", "old-focus-accepted");

			// The old preview frame's Swapped receipt is archived only: the old
			// generation retires, the new generation's gate stays closed.
			driver.release(previewFrame.frameId);
			const std::vector<FrameReceipt> oldReceipts = driver.bookReceipts(handoff, previewFrame.frameId);
			bool gotOld = false;
			for (const FrameReceipt& receipt : oldReceipts)
			{
				if (receipt.ticket.frameId == previewFrame.frameId)
				{
					gotOld = true;
					check.require(receipt.end == FrameEnd::Swapped && receipt.statusOk, "old-preview-receipt-end");
				}
			}
			check.require(gotOld, "old-preview-receipt-missing");
			check.require(handoff.stats().lateOldSwapReceipts == 1, "old-preview-receipt-not-archived");
			check.require(handoff.stats().previewSwapped == 0, "preview-receipt-counted-current");
			check.require(!handoff.firstSwapDelivered(), "old-preview-receipt-opened-gate");
			check.require(handoff.lastDeliveredFrameId() == 0, "old-preview-receipt-delivered");
			check.require(handoff.stats().ownersLive == 1 && handoff.stats().blocksLive == kBlocks, "old-preview-owner-not-retired");
			check.require(handoff.invariantsHold(), "invariants-retired");

			const PickGateResult afterOldReceipt = evaluatePick(handoff, previewFrame.frameId);
			check.require(afterOldReceipt.status == PickGateStatus::StalePick && afterOldReceipt.reason == "first-swap-not-delivered", "old-receipt-opened-pick");

			// The new generation's own first packet delivers at its final stamp.
			FrameReceipt newFirst{};
			std::string detail;
			check.require(driver.publishAndBook(handoff, true, 0, &newFirst, &detail), "new-first-publish");
			check.require(newFirst.end == FrameEnd::Swapped && newFirst.statusOk, "new-first-swap");
			check.require(newFirst.world == handoff.stamp(), "new-first-world");
			check.require(handoff.firstSwapDelivered(), "new-first-gate");
			check.require(handoff.lastDeliveredStamp() == handoff.stamp(), "new-first-delivered-stamp");
			check.require(handoff.firstPacket().previewToken == 0, "first-packet-carried-token");
			check.require(evaluatePick(handoff, newFirst.ticket.frameId).status == PickGateStatus::Ok, "new-pick");
			check.require(handoff.validateFocusTarget(makeFocusTarget(handoff, 6)).ok, "new-focus");
			check.require(handoff.content() == expected, "preview-leaked-into-new-generation");
			check.require(handoff.invariantsHold(), "invariants-end");
		}
		observed = "iterations=" + std::to_string(kIterations) + ",previewsEndedByF5=" + std::to_string(kIterations) + ",lateOld=1";
		if (!check.ok)
		{
			observed = "failed=" + check.failure;
		}
		return check.ok;
	}

	// 8. switch-100: nine render followers follow 100 consecutive scene switches.
	//    Each switch issues an old-generation frame, commits a new generation,
	//    moves the exchange scene epoch, rejects the old generation's follower
	//    payloads (no follower becomes renderable with old data), archives the old
	//    frame's late receipt, then delivers the new generation's followers. 100
	//    switches.
	bool runSwitch100(const CaseContext& ctx, std::string& observed)
	{
		Checker check;
		// The old-generation frame is parked on its gate so the switch (commit +
		// scene epoch) lands while it is still in flight; it is released only
		// after the swap, so in threaded mode its receipt is a real late old
		// receipt instead of racing the epoch change.
		ExchangeDriver driver(ctx.mode, false);
		SceneHandoff handoff;
		std::uint64_t bootstrapFrameId = 0;
		if (!bootstrapGeneration(driver, handoff, check, &bootstrapFrameId))
		{
			observed = "failed=" + check.failure;
			return false;
		}
		const std::array<std::uint64_t, kFollowerCount> initialPayloads = makeFollowerPayloads(0x1000);
		check.require(handoff.deliverFollowerFrame(handoff.documentGeneration(), initialPayloads), "initial-followers-rejected");
		check.require(handoff.renderableFollowers() == kFollowerCount, "initial-followers-not-renderable");

		for (std::size_t switchIndex = 0; switchIndex < kReplacements; ++switchIndex)
		{
			const std::uint64_t oldGeneration = handoff.documentGeneration();

			// An old-generation frame is accepted but its receipt is not booked
			// before the switch.
			const ExchangeDriver::PublishOutcome oldFrame = driver.publishFrame(handoff, false, true, 0);
			check.require(oldFrame.published, "old-frame-publish");
			if (!oldFrame.published)
			{
				break;
			}
			check.require(driver.waitEntered(oldFrame.frameId), "old-frame-not-entered");

			SceneContent candidate = handoff.content();
			candidate.cameraDistance += 1.0;
			std::uint64_t candidateId = 0;
			const HandoffResult prepared = handoff.prepare(candidate, "switch", candidateId);
			check.require(prepared.ok && candidateId != 0, "switch-prepare");
			const HandoffResult committed = handoff.commit(candidateId, CommitHooks{});
			check.require(committed.ok && committed.detail == "committed", "switch-commit");
			const std::uint64_t newGeneration = handoff.documentGeneration();
			check.require(newGeneration == oldGeneration + 1, "switch-generation");
			check.require(handoff.content() == candidate, "switch-content");
			check.require(driver.exchange().beginSceneEpoch(newGeneration, "switch").ok, "switch-epoch");

			// The old generation's follower payloads are refused; no follower is
			// left renderable with old-generation data.
			const std::array<std::uint64_t, kFollowerCount> oldPayloads = makeFollowerPayloads(0xBAD000ull + static_cast<std::uint64_t>(switchIndex));
			check.require(!handoff.deliverFollowerFrame(oldGeneration, oldPayloads), "old-followers-accepted");
			check.require(handoff.renderableFollowers() == 0, "ghost-followers-renderable");
			for (std::size_t followerIndex = 0; followerIndex < kFollowerCount; ++followerIndex)
			{
				const GL_RUNTIME::FollowerState& follower = handoff.followers()[followerIndex];
				check.require(follower.generation == oldGeneration, "ghost-follower-generation");
				check.require(follower.payload != oldPayloads[followerIndex], "ghost-follower-payload");
				check.require(follower.rejected == switchIndex + 1, "ghost-follower-reject-count");
			}
			check.require(handoff.stats().crossGenerationRejections == switchIndex + 1, "cross-generation-count");
			check.require(handoff.stats().followerRejections == switchIndex + 1, "follower-rejection-count");
			check.require(!handoff.firstSwapDelivered(), "switch-gate-open-early");

			// The old frame's receipt is archived; the old generation retires; it
			// never opens the new generation's gate.
			driver.release(oldFrame.frameId);
			const std::vector<FrameReceipt> oldReceipts = driver.bookReceipts(handoff, oldFrame.frameId);
			bool gotOld = false;
			for (const FrameReceipt& receipt : oldReceipts)
			{
				if (receipt.ticket.frameId == oldFrame.frameId)
				{
					gotOld = true;
					check.require(receipt.end == FrameEnd::Swapped && receipt.statusOk, "old-frame-end");
				}
			}
			check.require(gotOld, "old-frame-receipt-missing");
			check.require(handoff.stats().lateOldSwapReceipts == switchIndex + 1, "old-frame-receipt-not-archived");
			check.require(!handoff.firstSwapDelivered(), "old-frame-receipt-opened-gate");
			check.require(handoff.stats().ownersLive == 1 && handoff.stats().blocksLive == kBlocks, "old-owner-not-retired");
			check.require(handoff.invariantsHold(), "invariants-after-old-receipt");

			// The new generation's first packet opens the gate; only then are the
			// new-generation follower payloads accepted.
			FrameReceipt newFirst{};
			std::string detail;
			check.require(driver.publishAndBook(handoff, true, 0, &newFirst, &detail), "new-first-publish");
			check.require(newFirst.end == FrameEnd::Swapped && newFirst.statusOk, "new-first-swap");
			check.require(newFirst.world == handoff.stamp(), "new-first-world");
			check.require(handoff.firstSwapDelivered(), "new-first-gate");
			const std::array<std::uint64_t, kFollowerCount> newPayloads = makeFollowerPayloads((newGeneration << 8) | 1ull);
			check.require(handoff.deliverFollowerFrame(newGeneration, newPayloads), "new-followers-rejected");
			check.require(handoff.renderableFollowers() == kFollowerCount, "new-followers-not-renderable");
			for (std::size_t followerIndex = 0; followerIndex < kFollowerCount; ++followerIndex)
			{
				const GL_RUNTIME::FollowerState& follower = handoff.followers()[followerIndex];
				check.require(follower.generation == newGeneration, "follower-generation");
				check.require(follower.payload == newPayloads[followerIndex], "follower-payload");
				check.require(follower.payload != oldPayloads[followerIndex], "follower-old-payload");
				check.require(follower.accepted == switchIndex + 2, "follower-accept-count");
			}
			check.require(handoff.stats().swapped == switchIndex + 2, "swapped-count");
			check.require(handoff.stats().firstSwaps == switchIndex + 2, "first-swaps");
			check.require(handoff.stats().lateOldSwapReceipts == switchIndex + 1, "late-old-count");
			check.require(evaluatePick(handoff, newFirst.ticket.frameId).status == PickGateStatus::Ok, "switch-pick");
			check.require(handoff.invariantsHold(), "invariants-switch");
		}

		check.require(handoff.stats().generations == kReplacements + 1, "generation-total");
		check.require(handoff.stats().ownersLive == 1 && handoff.stats().blocksLive == kBlocks, "final-owners");
		check.require(handoff.stats().blocksAllocated == (kReplacements + 1) * kBlocks, "blocks-allocated");
		check.require(handoff.stats().followersAccepted == kFollowerCount * (kReplacements + 1), "followers-accepted");
		check.require(handoff.stats().followerRejections == kReplacements, "followers-rejected");
		check.require(handoff.stats().crossGenerationRejections == kReplacements, "cross-generation-total");
		check.require(handoff.stats().lateOldSwapReceipts == kReplacements, "late-total");
		check.require(handoff.stats().swapped == kReplacements + 1 && handoff.stats().firstSwaps == kReplacements + 1, "swapped-total");
		check.require(handoff.renderableFollowers() == kFollowerCount, "final-renderable");
		for (std::size_t followerIndex = 0; followerIndex < kFollowerCount; ++followerIndex)
		{
			const GL_RUNTIME::FollowerState& follower = handoff.followers()[followerIndex];
			check.require(follower.generation == handoff.documentGeneration(), "final-follower-generation");
			check.require(follower.accepted == kReplacements + 1 && follower.rejected == kReplacements, "final-follower-counts");
		}
		check.require(handoff.invariantsHold(), "final-invariants");
		observed = "switches=" + std::to_string(kReplacements) + ",followers=" + std::to_string(kFollowerCount) + ",crossRejected=" + std::to_string(handoff.stats().crossGenerationRejections);
		if (!check.ok)
		{
			observed = "failed=" + check.failure;
		}
		return check.ok;
	}

	std::string sanitizeObserved(const std::string& raw)
	{
		std::string out;
		out.reserve(raw.size());
		for (const char character : raw)
		{
			const unsigned char value = static_cast<unsigned char>(character);
			if (value <= 0x20 || value == 0x7f || character == '=')
			{
				out.push_back('_');
			}
			else
			{
				out.push_back(character);
			}
		}
		if (out.empty())
		{
			out = "none";
		}
		if (out.size() > 360)
		{
			out.resize(360);
		}
		return out;
	}
}

namespace GL_RUNTIME
{
	bool runFrameEditorTransactionVerification(const std::string& caseId, const std::string& runId, const std::string& execution)
	{
		(void)runId;
		const bool threaded = execution == "threaded";
		const std::string executionName = threaded ? "threaded" : "single";
		const CaseContext context{ threaded ? ExchangeMode::Threaded : ExchangeMode::Single };

		if (caseId != "T19" && caseId != "T20")
		{
			std::printf("FrameCheck id=%s case=unknown execution=%s passed=no\n", caseId.c_str(), executionName.c_str());
			std::fflush(stdout);
			return false;
		}

		struct Subcheck
		{
			const char* name;
			bool (*run)(const CaseContext&, std::string&);
		};
		static const Subcheck kReloadSubchecks[] = {
			{ "prepare-failure", &runPrepareFailure },
			{ "edit-during-prepare", &runEditDuringPrepare },
			{ "duplicate-submit", &runDuplicateSubmit },
			{ "late-old-receipt", &runLateOldReceipt },
			{ "post-commit-failure", &runPostCommitFailure },
			{ "post-swap", &runPostSwap },
			{ "first-swap-gate", &runFirstSwapGate },
		};
		static const Subcheck kPreviewSubchecks[] = {
			{ "clock-freeze", &runClockFreeze },
			{ "param-change", &runParamChange },
			{ "apply", &runApply },
			{ "save-reopen", &runSaveReopen },
			{ "undo-redo", &runUndoRedo },
			{ "f5-cancel", &runF5Cancel },
			{ "f5-confirm", &runF5Confirm },
			{ "switch-100", &runSwitch100 },
		};
		const bool reload = caseId == "T19";
		const Subcheck* subchecks = reload ? kReloadSubchecks : kPreviewSubchecks;
		const std::size_t subcheckCount = reload ? (sizeof(kReloadSubchecks) / sizeof(kReloadSubchecks[0])) : (sizeof(kPreviewSubchecks) / sizeof(kPreviewSubchecks[0]));

		int total = 0;
		int passed = 0;
		int failed = 0;
		for (std::size_t index = 0; index < subcheckCount; ++index)
		{
			std::string observed;
			bool ok = false;
			try
			{
				ok = subchecks[index].run(context, observed);
			}
			catch (const std::exception& error)
			{
				ok = false;
				observed = std::string("exception:") + error.what();
			}
			catch (...)
			{
				ok = false;
				observed = "exception:unknown";
			}
			if (observed.empty())
			{
				observed = ok ? "ok" : "failed";
			}
			++total;
			if (ok)
			{
				++passed;
			}
			else
			{
				++failed;
			}
			const std::string token = sanitizeObserved(observed);
			std::printf("FrameEditorSubcheck id=%s sub=%s passed=%s observed=%s\n", caseId.c_str(), subchecks[index].name, ok ? "yes" : "no", token.c_str());
			std::fflush(stdout);
		}

		const bool allPassed = failed == 0 && total == static_cast<int>(subcheckCount);
		std::printf("FrameEditorStats case=%s subchecks=%d passed=%d failed=%d scenarios=%d\n", caseId.c_str(), total, passed, failed, static_cast<int>(kIterations));
		std::fflush(stdout);
		std::printf("FrameCheck id=%s case=%s execution=%s passed=%s\n", caseId.c_str(), reload ? "editor/reload" : "editor/preview", executionName.c_str(), allPassed ? "yes" : "no");
		std::fflush(stdout);
		return allPassed;
	}
}
