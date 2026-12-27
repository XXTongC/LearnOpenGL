#pragma once

// Multithreaded render phase 1 — M7 bounded frame exchange (07 C04, C09).
//
// Pure CPU: two frame slots, one producer lease at a time, one consumer
// callback (inline in Single mode, on a dedicated thread in Threaded mode), an
// in-order receipt stream and a bounded control channel. No GL, no GLFW, no
// scene types. The exchange is the whole GT <-> RT hand-off boundary:
//
//   GT: tryAcquire/acquire -> build -> publish(move(lease), move(packet))
//       pollReceipt / drainThrough -> takeCollected
//       requestStop -> join
//   RT (Threaded): consumer callback, one frame at a time, publication order.
//
// Slot lifecycle: Free -> Building -> Ready -> Executing -> Completed -> Free.
// A receipt is stored inside its slot until GT collects it; collection always
// happens in publication order, even when a later queued ticket is cancelled
// before an earlier executing frame finishes. At most one Building lease and
// at most two outstanding (accepted but uncollected) tickets exist.
//
// See acceptance/m7-bounded-exchange.md and docs/07-interface-contracts.md
// (C04/C09) for the contract.

#include <array>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <optional>
#include <stop_token>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

#include "FramePacket.h"
#include "FrameTypes.h"

namespace GL_FRAME
{
	using Deadline = std::chrono::steady_clock::time_point;

	inline Deadline deadlineAfterMs(std::int64_t milliseconds)
	{
		return std::chrono::steady_clock::now() + std::chrono::milliseconds(milliseconds);
	}

	enum class ExchangeMode : std::uint8_t
	{
		Single = 0,   // publish executes the consumer inline on the producer thread
		Threaded = 1  // a dedicated consumer thread executes accepted frames
	};

	// Terminal state of one accepted frame (C04 End).
	enum class FrameEnd : std::uint8_t
	{
		Swapped = 1,        // executed and the swap call returned
		Captured = 2,       // executed, capture only (no swap)
		SkippedSurface = 3, // surface size invalid; executed but did not swap
		Cancelled = 4,      // never executed: stopped / superseded generation
		Failed = 5
	};

	enum class QueueCode : std::uint8_t
	{
		Ok = 0,
		Busy,        // tryAcquire: both slots are in use
		Timeout,     // acquire/drainThrough: deadline reached
		Closing,     // stop requested or consumer thread has exited
		Invalid,     // forged/archived ticket, bad lease owner, bad packet header
		ControlFull, // bounded control channel has no room
		StaleLease,  // lease slot/version/ticket does not match the slot
		StaleEpoch   // lease belongs to a superseded scene/surface epoch
	};

	enum class StopReason : std::uint8_t
	{
		None = 0,
		Shutdown,
		SceneReplace,
		SurfaceLost,
		ConsumerFailure,
		Destroyed
	};

	const char* exchangeModeName(ExchangeMode mode) noexcept;
	const char* frameEndName(FrameEnd end) noexcept;
	const char* queueCodeName(QueueCode code) noexcept;
	const char* stopReasonName(StopReason reason) noexcept;

	// C09 wake rule. After every wakeup (notify, stop callback, spurious,
	// timeout) the waiter re-evaluates in exactly this order:
	//   fatal -> stop/cancel -> runnable complete work -> timeout.
	// The predicate being true only means "re-evaluate"; it never lets the
	// waiter take new work while stop is pending. hasWork=true with stop set
	// returns Stopped. Nothing runnable and not timed out returns Retry.
	enum class WakeDecision : std::uint8_t
	{
		Fatal = 1,
		Stopped = 2,
		Work = 3,
		Retry = 4,
		Timeout = 5
	};
	WakeDecision decideWake(bool fatal, bool stopRequested, bool closing, bool hasWork, bool timedOut) noexcept;
	const char* wakeDecisionName(WakeDecision decision) noexcept;

	struct QueueResult
	{
		bool ok{ false };
		QueueCode code{ QueueCode::Ok };
		std::string detail;

		static QueueResult success(std::string detail = {})
		{
			QueueResult result;
			result.ok = true;
			result.detail = std::move(detail);
			return result;
		}
		static QueueResult failure(QueueCode c, std::string d = {})
		{
			QueueResult result;
			result.code = c;
			result.detail = std::move(d);
			return result;
		}
	};

	// Result for value-returning operations (Lease/Ticket). T must be
	// default-constructible and movable.
	template <typename T>
	struct ExchangeResult
	{
		bool ok{ false };
		T value{};
		QueueCode code{ QueueCode::Ok };
		std::string detail;

		static ExchangeResult success(T v)
		{
			ExchangeResult result;
			result.ok = true;
			result.value = std::move(v);
			return result;
		}
		static ExchangeResult failure(QueueCode c, std::string d = {})
		{
			ExchangeResult result;
			result.code = c;
			result.detail = std::move(d);
			return result;
		}
	};

	// What the consumer callback reports for one frame. |swapReturnedAtNs|
	// is only meaningful for Swapped and must be set explicitly.
	struct ConsumerResult
	{
		FrameEnd end{ FrameEnd::Failed };
		bool statusOk{ false };
		std::string status;
		bool hasSwapReturnedAtNs{ false };
		Ns swapReturnedAtNs{ 0 };
		bool captureWritten{ false };
		std::string captureError{};
	};

	// Consumer callback: receives the frozen packet, its ticket and the
	// consumer thread's stop token (a dummy token in Single mode). Runs
	// outside every exchange lock. Throwing is allowed: the frame becomes
	// Failed, queued tickets are cancelled and the exchange stops accepting.
	using FrameConsumer = std::function<ConsumerResult(const FramePacket& packet, const Ticket& ticket, std::stop_token stop)>;

	// Optional consumer-thread lifecycle hooks (M8 device handoff). They run
	// on the consumer thread only: |threadStart| before the first wait (the RT
	// binds its GL context, loads GLAD, claims device ownership and prepares
	// content there) and |threadExit| after the loop has returned (device
	// release and unbind happen there, before the producer joins). A failing
	// |threadStart| marks the exchange fatal (closing, no further work
	// accepted, detail kept in failureDetail()); |threadExit| runs for every
	// exit path of the consumer thread. Hooks are never called in Single
	// mode.
	struct ConsumerLifecycle
	{
		std::function<bool(std::string& why)> threadStart;
		std::function<void()> threadExit;
		// Nonblocking event check while GT lends a synchronous payload.
		void (*checkEvents)() noexcept {};
	};

	// One terminal receipt per accepted frame (C04 Receipt, M7 subset; M8
	// extends it with pass counts and capture outcomes).
	struct FrameReceipt
	{
		Ticket ticket{};
		Stamp world{};
		FrameEnd end{ FrameEnd::Failed };
		bool statusOk{ false };
		std::string status;
		Ns completedAtNs{ 0 };
		bool hasSwapReturnedAtNs{ false };
		Ns swapReturnedAtNs{ 0 };
		bool captureWritten{ false };
		std::string captureError{};
	};

	// Bounded control channel message (independent of the two frame slots and
	// of the frame permits). M7 verifies capacity/stop behaviour; M8 carries
	// resource, retire and resize notifications. Resize (M8) requests a new
	// runtime surface size: |id| is the requested surface epoch and |detail| is
	// "<width>x<height>" (zero in either dimension = suspended).
	struct ControlMessage
	{
		enum class Kind : std::uint8_t
		{
			Retire = 1,
			Release = 2,
			Notice = 3,
			Resize = 4 // M8: detail = "<width>x<height>"
		};
		Kind kind{ Kind::Notice };
		std::uint64_t id{ 0 };
		std::string detail;
	};
	const char* controlKindName(ControlMessage::Kind kind) noexcept;

	struct ExchangeConfig
	{
		ExchangeMode mode{ ExchangeMode::Threaded };
		Id sceneEpoch{ 1 };
		Id surfaceEpoch{ 1 };
		std::size_t controlCapacity{ 32 };
		Id firstFrameId{ 0 };          // next frameId = firstFrameId + 1
		Id firstPublicationSeq{ 0 };   // first publicationSeq = firstPublicationSeq
	};

	struct ExchangeStats
	{
		std::uint64_t acquired{ 0 };        // successful acquires (leases issued)
		std::uint64_t abandoned{ 0 };       // leases returned without publish
		std::uint64_t published{ 0 };       // accepted tickets
		std::uint64_t receipts{ 0 };        // terminal states produced
		std::uint64_t collected{ 0 };       // terminal states returned to GT
		std::uint64_t swapped{ 0 };
		std::uint64_t captured{ 0 };
		std::uint64_t skippedSurface{ 0 };
		std::uint64_t cancelled{ 0 };
		std::uint64_t failed{ 0 };
		std::uint64_t busyRejects{ 0 };
		std::uint64_t timeouts{ 0 };
		std::uint64_t stopRequests{ 0 };
		std::uint64_t staleLeaseRejects{ 0 };
		std::uint64_t invalidRejects{ 0 };
		std::uint64_t forgedLeaseRejects{ 0 };
		std::size_t controlPeak{};
		std::uint64_t controlCoalesced{};
		std::uint64_t controlPosted{ 0 };
		std::uint64_t controlPolled{ 0 };
		std::uint64_t controlRejected{ 0 };
		std::uint64_t maxOutstanding{ 0 };  // accepted and not yet collected
		std::uint64_t maxQueueDepth{ 0 };   // accepted and not yet collected
		std::uint64_t outstanding{ 0 };     // current accepted and not yet collected
	};

	class FrameExchange;

	// Move-only ownership of one Building slot. Source objects are invalidated
	// by move construction/assignment. The destructor returns the slot only if
	// it still matches (slot, slotVersion) and is still Building; a moved-from,
	// forged or stale lease has no effect on any other lease or slot.
	class Lease
	{
	public:
		Lease() = default;
		~Lease();
		Lease(const Lease&) = delete;
		Lease& operator=(const Lease&) = delete;
		Lease(Lease&& other) noexcept;
		Lease& operator=(Lease&& other) noexcept;

		bool valid() const noexcept { return engaged_ && owner_ != nullptr; }
		std::size_t slot() const noexcept { return slot_; }
		std::uint64_t slotVersion() const noexcept { return slotVersion_; }
		const Ticket& ticket() const noexcept { return ticket_; }
		void reset() noexcept;

	private:
		friend class FrameExchange;
		Lease(FrameExchange* owner, std::size_t slot, std::uint64_t slotVersion, Ticket ticket) noexcept;

		FrameExchange* owner_{ nullptr };
		std::size_t slot_{ 0 };
		std::uint64_t slotVersion_{ 0 };
		Ticket ticket_{};
		bool engaged_{ false };
	};

	class FrameExchange
	{
	public:
		static constexpr std::size_t kSlotCount = 2;
		static constexpr std::size_t kNoSlot = static_cast<std::size_t>(-1);

		FrameExchange(ExchangeConfig config, FrameConsumer consumer, ConsumerLifecycle lifecycle = {});
		~FrameExchange();

		FrameExchange(const FrameExchange&) = delete;
		FrameExchange& operator=(const FrameExchange&) = delete;
		FrameExchange(FrameExchange&&) = delete;
		FrameExchange& operator=(FrameExchange&&) = delete;

		ExchangeMode mode() const noexcept { return config_.mode; }
		bool closing() const noexcept;
		StopReason stopReason() const noexcept;
		// True once the consumer thread failed to start (M8). Details in
		// failureDetail(); a failed start is also closing with a terminal
		// stopReason, so acquiring fails and join() returns promptly.
		bool failed() const noexcept;
		std::string failureDetail() const;

		// ---- Producer side (GT only) ----
		// tryAcquire: Ok | Busy | Closing. acquire: Ok | Timeout | Closing.
		// A successful acquire fixes the ticket: frameId increments on every
		// acquire and the next publicationSeq is reserved. A reservation
		// released without a publish (abandon, failed publish, epoch
		// invalidation) is rolled back when it is the newest reservation.
		ExchangeResult<Lease> tryAcquire();
		ExchangeResult<Lease> acquire(Deadline until);

		// Validates owner, slot, slotVersion, ticket, run state, epoch and the
		// packet header ticket in one critical section, then Building -> Ready.
		// The lease is consumed in every path (success or failure). After the
		// accept point the call always returns success(Ticket), even if the
		// inline consumer failed or threw; execution errors are terminal
		// receipts. Failures before the accept point are synchronous only.
		ExchangeResult<Ticket> publish(Lease lease, FramePacket packet);

		// Explicit abandon; same effect as destroying the lease. Never throws.
		void abandon(Lease lease) noexcept;

		// Start a new scene generation: queued (Ready) tickets from the old
		// scene epoch become Cancelled receipts immediately, an executing frame
		// is not interrupted, and a Building lease for the old epoch is
		// invalidated (its slot is released; publish then fails with
		// StaleEpoch).
		QueueResult beginSceneEpoch(Id sceneEpoch, std::string reason = {}, bool restartSequence = false);
		QueueResult beginSurfaceEpoch(Id surfaceEpoch, std::string reason = {});

		// ---- Receipts (GT only) ----
		// Next terminal receipt in publication order, or nullopt. Collecting
		// returns the slot to Free. Also appended to the collected log.
		std::optional<FrameReceipt> pollReceipt();

		// Drains receipts up to and including |accepted| (which must be an
		// accepted ticket of this run that is still uncollected, or the last
		// collected ticket). Waits for CPU terminal states only; never for
		// future frames or GPU completion. Never infers a ticket from frameId
		// +/- 1. Timeout leaves uncollected receipts in place.
		QueueResult drainThrough(Ticket accepted, Deadline until);

		// Every receipt collected so far (pollReceipt and drainThrough), in
		// collection order. Clears the log.
		std::vector<FrameReceipt> takeCollected();

		// ---- Control channel ----
		// Synchronous, producer-only device maintenance. Runs after all
		// accepted work on the owning thread. The payload is borrowed
		// strictly until return, including concurrent shutdown.
		bool serviceOwner(void (*call)(void*), void* payload);
		QueueResult postControl(ControlMessage message);
		std::optional<ControlMessage> pollControl();

		// ---- Stop / lifetime (GT only) ----
		// Idempotent. Marks Closing under the lock, cancels every Ready ticket
		// with a terminal Cancelled receipt (in publication order), then wakes
		// all waiters and requests the consumer thread's stop token outside the
		// lock. Does not require control-channel room. Does not interrupt a
		// consumer callback that is already executing.
		void requestStop(StopReason why = StopReason::Shutdown) noexcept;

		// Stop (if not already requested) and join the consumer thread. Can be
		// called repeatedly. Receipts stay collectable after join.
		QueueResult join();

		// ---- Introspection / tests ----
		ExchangeStats stats() const;
		// Live tickets and the three most recently collected receipts for diagnostics.
		std::vector<Ticket> acceptedTickets() const;

		// Verification hook: build a lease carrying an arbitrary slot/version
		// and ticket (used by T15/moved-from to prove that a stale lease can
		// neither publish nor release a re-acquired slot). Not for production.
		Lease forgeLeaseForTest(std::size_t slot, std::uint64_t slotVersion, Ticket ticket);

	private:
		friend class Lease;
		enum class Stage : std::uint8_t
		{
			Free = 0,
			Building,
			Ready,
			Executing,
			Completed
		};

		struct Slot
		{
			Stage stage{ Stage::Free };
			std::uint64_t slotVersion{ 0 };
			Ticket ticket{};
			FramePacket packet{};
			FrameReceipt receipt{};
			bool hasReceipt{ false };
		};

		struct TicketRecord
		{
			Ticket ticket{};
			bool collected{ false };
		};

		// --- internal helpers (require mutex_ held unless noted) ---
		std::size_t freeSlotLocked_() const noexcept;
		std::size_t firstReadyIndexLocked_() const noexcept;
		Lease issueLeaseLocked_(std::size_t index) noexcept;
		void completeSlotLocked_(std::size_t index, const ConsumerResult& result, bool fatal) noexcept;
		bool cancelQueuedLocked_(std::string reason, std::uint64_t* cancelledCount = nullptr) noexcept;
		bool cancelQueuedForEpochLocked_(bool scene, std::string reason) noexcept;
		bool invalidateBuildingForEpochLocked_(bool scene) noexcept;
		void releaseBuildingSlotLocked_(std::size_t index) noexcept;
		bool collectOneLocked_(FrameReceipt& outReceipt, FramePacket& outDoomed) noexcept;
		bool drainableTicketLocked_(const Ticket& ticket) const noexcept;
		bool ticketCollectedLocked_(const Ticket& ticket) const noexcept;
		void releaseLease_(std::size_t slot, std::uint64_t slotVersion) noexcept;
		Ns nowNs_() const;
		void finishConsumerThread_() noexcept;
		void consumerLoop_(std::stop_token token) noexcept;
		void runInline_(std::size_t index) noexcept;
		ConsumerResult invokeConsumer_(const FramePacket& packet, const Ticket& ticket, std::stop_token token, bool* threw) noexcept;

		ExchangeConfig config_{};
		FrameConsumer consumer_{};
		ConsumerLifecycle lifecycle_{};
		mutable std::mutex mutex_{};
		std::condition_variable_any cv_{};
		std::array<Slot, kSlotCount> slots_{};
		std::deque<std::size_t> order_{};   // publication order of accepted slots
		std::unordered_map<Id, TicketRecord> tickets_{};
		std::deque<FrameReceipt> collected_{};
		bool serviceBusy_{};
		void (*service_)(void*){};
		void* serviceData_{};
		bool serviceRunning_{ false };
		std::deque<ControlMessage> control_{};
		std::optional<Ticket> lastCollected_{};
		std::deque<Id> recentCollectedIds_{};
		Id sceneEpoch_{ 1 };
		Id surfaceEpoch_{ 1 };
		Id nextFrameId_{ 0 };
		Id nextPublicationSeq_{ 0 };
		std::uint64_t outstanding_{ 0 };
		bool closing_{ false };
		bool fatal_{ false };
		StopReason stopReason_{ StopReason::None };
		std::string failureDetail_{};
		ExchangeStats stats_{};

		// Thread state is constructed after the protected state above and
		// destroyed first (the destructor stops and joins explicitly).
		std::stop_source stopSource_{};
		std::jthread consumerThread_{};
	};
}
