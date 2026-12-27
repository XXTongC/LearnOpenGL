// M7 - engine/frame/FrameExchange.{h,cpp} unit tests (pure CPU: no GL, no
// scene, no window, no engine link). Only the FrameExchange translation unit
// and the header-only frame contract types (FramePacket.h, FrameTypes.h) are
// compiled in.
//
// Build + run (from the repository root):
//   C:\msys64\mingw64\bin\g++.exe -std=c++20 -O2 -Wall -Wextra -pthread -I. -Ithird_party ^
//       engine/frame/FrameExchange.cpp tools/test_frame_exchange.cpp -o audit\run\m7\test_frame_exchange.exe
//   audit\run\m7\test_frame_exchange.exe
// or: powershell -NoProfile -ExecutionPolicy Bypass -File tools\test_frame_exchange.ps1
//
// Coverage (design 07 C04/C09, plan T15/T16):
//   decideWake / names    : documented precedence fatal > stop/closing > work >
//                           timeout > retry (exhaustive 32-row table) and every
//                           name helper.
//   static contract       : Lease move-only and nothrow-movable, FramePacket
//                           move-only, FrameExchange neither copyable nor
//                           movable, default Lease invalid.
//   single mode           : inline consumer inside publish(), ticket/epoch/
//                           publicationSeq reservation, header/world/digest
//                           forwarding, receipt fields, ten end/status/swap
//                           combinations (Captured/SkippedSurface/Failed never
//                           carry swapReturnedAtNs; Failed forces statusOk
//                           false; consumer cannot fabricate Cancelled or an
//                           out-of-range End), empty-consumer "no consumer
//                           configured" is non-fatal, stop/join after.
//   two slots             : tryAcquire Busy / acquire(expired) Timeout / no
//                           frameId consumed by failed acquires, Completed
//                           slots stay occupied until collected, slot reuse
//                           and slotVersion bumps, two Building leases at
//                           once, explicit abandon and destructor abandon.
//   Lease ownership       : move construction/assignment (target slot released
//                           first), self-move, moved-from destructor releases
//                           nothing, abandon, consumed by publish, moved-from
//                           lease destroyed while its old slot was re-acquired.
//   publish validation    : empty lease -> Invalid; header ticket mismatch ->
//                           Invalid and slot returned; forged old slotVersion /
//                           old ticket / wrong ticket / future version /
//                           out-of-range slot -> StaleLease without releasing
//                           the new Building slot and without a receipt; lease
//                           owned by another exchange -> Invalid (the owning
//                           exchange gets its slot back).
//   epochs                : beginSceneEpoch/beginSurfaceEpoch cancel queued
//                           Ready tickets of the old epoch (status = reason),
//                           same-epoch call is a no-op, an executing frame is
//                           not interrupted and still sits at the receipt
//                           queue head, a Building lease from the old epoch
//                           publishes as StaleEpoch, closing rejects both.
//   threaded mode         : FIFO acceptance/collection order, both slots in
//                           flight, pollReceipt order and slot reuse,
//                           callback on the consumer thread, one frame at a
//                           time, per-end receipt semantics.
//   stop / exception      : requestStop while a frame executes cancels the
//                           queued frame only (status "stop:shutdown"), first
//                           stop reason wins, idempotent, repeated join, post-
//                           stop acquire -> Closing; consumer std::exception /
//                           non-std throw -> current frame Failed, queued frame
//                           Cancelled ("consumer-failure"), stopReason
//                           ConsumerFailure, join returns; a late throw keeps
//                           the earlier normal receipt intact.
//   control channel       : capacity -> ControlFull, FIFO poll, capacity
//                           reusable after drain, post after stop/join ->
//                           Closing, messages queued before stop stay pollable
//                           after join, capacity 0 rejects everything.
//   drainThrough          : uncollected newer ticket drains all earlier
//                           receipts in order, repeating the last collected
//                           ticket is allowed, older archived / unknown /
//                           future / inferred / wrong seq-epoch-frame tickets
//                           are Invalid immediately, only the accepted ticket
//                           and its CPU predecessors are waited for (a later
//                           queued frame is neither run nor collected), timeout
//                           keeps uncollected ownership and earlier receipts
//                           already collected, cancelled ticket drains.
//   acquire waiting       : requestStop wakes a blocked acquire with Closing;
//                           abandoning a Building lease or pollReceipt()
//                           collecting a receipt frees a slot and wakes it.
//   publicationSeq        : reserved when a lease is issued, so two Building
//                           leases carry distinct increasing values; abandoning
//                           the top reservation rolls the counter back, a lower
//                           abandoned lease leaves a hole; epoch invalidation of
//                           a Building lease also returns and rolls back its
//                           reservation, so a fresh lease can reuse it.
//   stats accounting      : acquire/abandon/publish/receipts/collected/end
//                           counters, busyRejects, timeouts, staleLeaseRejects,
//                           invalidRejects, control counters, maxOutstanding,
//                           maxQueueDepth, stopRequests, forgedLeaseRejects.
//
// Output: "FrameExchange test: checks=N passed=yes" (exit 0) or "... passed=no"
// (exit 1). A 60 s watchdog prints to stderr and exits 124 so a hung wait can
// never stall the run.

#include "engine/frame/FrameExchange.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

using namespace GL_FRAME;

namespace
{
	std::atomic<int> g_checks{ 0 };
	std::atomic<int> g_failures{ 0 };
	const char* g_test = "";

	void beginTest(const char* name)
	{
		g_test = name;
	}

	void checkImpl(bool ok, const char* expr, const char* file, int line)
	{
		g_checks.fetch_add(1, std::memory_order_relaxed);
		if (!ok)
		{
			g_failures.fetch_add(1, std::memory_order_relaxed);
			std::printf("FAIL [%s] %s (%s:%d)\n", g_test, expr, file, line);
		}
	}

#define CHECK(expr) checkImpl(static_cast<bool>(expr), #expr, __FILE__, __LINE__)

	std::chrono::steady_clock::time_point deadlineAfterMs(int ms)
	{
		return std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
	}

	// Bounded wait on a *synchronized* observable (stats() returns a copy under
	// the exchange mutex; atomics are used only for test-owned state). Never
	// used to decide a pass when a real wake-up is what is under test.
	template <typename Pred>
	bool waitFor(Pred pred, int ms = 5000)
	{
		const auto deadline = deadlineAfterMs(ms);
		for (;;)
		{
			if (pred()) return true;
			if (std::chrono::steady_clock::now() >= deadline) return false;
			std::this_thread::yield();
		}
	}

	// Deterministic gate: a consumer callback can park on it and the main
	// thread releases it; no sleep decides any outcome.
	class Gate
	{
	public:
		void signalStarted()
		{
			std::lock_guard<std::mutex> lock(mutex_);
			started_ = true;
			cv_.notify_all();
		}
		bool waitStarted(int ms)
		{
			std::unique_lock<std::mutex> lock(mutex_);
			return cv_.wait_for(lock, std::chrono::milliseconds(ms), [this] { return started_; });
		}
		void release()
		{
			std::lock_guard<std::mutex> lock(mutex_);
			open_ = true;
			cv_.notify_all();
		}
		void waitOpen()
		{
			std::unique_lock<std::mutex> lock(mutex_);
			cv_.wait(lock, [this] { return open_; });
		}

	private:
		std::mutex mutex_;
		std::condition_variable cv_;
		bool started_ = false;
		bool open_ = false;
	};

	FramePacket makePacket(const Ticket& ticket, std::uint64_t digest, Stamp world = {})
	{
		FramePacket packet;
		packet.header.ticket = ticket;
		packet.header.world = world;
		packet.digest = digest;
		return packet;
	}

	ConsumerResult swappedSimple(Id frameId)
	{
		ConsumerResult r;
		r.end = FrameEnd::Swapped;
		r.statusOk = true;
		r.status = "swapped";
		r.hasSwapReturnedAtNs = true;
		r.swapReturnedAtNs = 1000 + frameId;
		return r;
	}

	// Deterministic consumer answer used by the FIFO / end-semantics tests.
	//   1 Swapped / 2 Captured / 3 SkippedSurface / 4 Failed / 5 Swapped (no swap
	//   time) / 6 Swapped statusOk=false / 7 out-of-range low End / 8 Cancelled
	//   from the consumer (must become Failed) / 9 out-of-range high End.
	ConsumerResult consumerResultFor(Id frameId)
	{
		ConsumerResult r;
		switch (frameId)
		{
		case 1: r.end = FrameEnd::Swapped; r.statusOk = true; r.status = "swapped"; r.hasSwapReturnedAtNs = true; r.swapReturnedAtNs = 1001; break;
		case 2: r.end = FrameEnd::Captured; r.statusOk = true; r.status = "captured"; r.hasSwapReturnedAtNs = true; r.swapReturnedAtNs = 999; break;
		case 3: r.end = FrameEnd::SkippedSurface; r.statusOk = false; r.status = "skipped"; r.hasSwapReturnedAtNs = true; r.swapReturnedAtNs = 888; break;
		case 4: r.end = FrameEnd::Failed; r.statusOk = true; r.status = "failed"; r.hasSwapReturnedAtNs = true; r.swapReturnedAtNs = 777; break;
		case 5: r.end = FrameEnd::Swapped; r.statusOk = true; r.status = "swapped-nowap"; r.hasSwapReturnedAtNs = false; r.swapReturnedAtNs = 0; break;
		case 6: r.end = FrameEnd::Swapped; r.statusOk = false; r.status = "swapped-notok"; r.hasSwapReturnedAtNs = true; r.swapReturnedAtNs = 1006; break;
		case 7: r.end = static_cast<FrameEnd>(0); r.statusOk = true; r.status = "bogus"; break;
		case 8: r.end = FrameEnd::Cancelled; r.statusOk = true; r.status = "bogus"; break;
		default: r.end = static_cast<FrameEnd>(200); r.statusOk = true; r.status = "bogus"; break;
		}
		return r;
	}

	struct Expect
	{
		Id frameId;
		FrameEnd end;
		bool statusOk;
		const char* status;
		bool hasSwap;
		Ns swap;
	};

	const Expect kEndTable[] = {
		{ 1, FrameEnd::Swapped, true, "swapped", true, 1001 },
		{ 2, FrameEnd::Captured, true, "captured", false, 0 },
		{ 3, FrameEnd::SkippedSurface, false, "skipped", false, 0 },
		{ 4, FrameEnd::Failed, false, "failed", false, 0 },
		{ 5, FrameEnd::Swapped, true, "swapped-nowap", false, 0 },
		{ 6, FrameEnd::Swapped, false, "swapped-notok", true, 1006 },
		{ 7, FrameEnd::Failed, false, "invalid consumer end", false, 0 },
		{ 8, FrameEnd::Failed, false, "invalid consumer end", false, 0 },
		{ 9, FrameEnd::Failed, false, "invalid consumer end", false, 0 },
	};

	// ---- decideWake / names ----

	void testWakeAndNames()
	{
		beginTest("wake/decideWake");
		CHECK(decideWake(true, true, true, true, true) == WakeDecision::Fatal);
		CHECK(decideWake(true, false, false, false, false) == WakeDecision::Fatal);
		CHECK(decideWake(false, true, false, true, true) == WakeDecision::Stopped);
		CHECK(decideWake(false, false, true, true, false) == WakeDecision::Stopped);
		CHECK(decideWake(false, true, true, false, false) == WakeDecision::Stopped);
		CHECK(decideWake(false, false, false, true, true) == WakeDecision::Work);
		CHECK(decideWake(false, false, false, true, false) == WakeDecision::Work);
		CHECK(decideWake(false, false, false, false, true) == WakeDecision::Timeout);
		CHECK(decideWake(false, false, false, false, false) == WakeDecision::Retry);
		// Exhaustive table re-derived from the documented precedence:
		// fatal -> stop/cancel -> runnable complete work -> timeout -> retry.
		for (int mask = 0; mask < 32; ++mask)
		{
			const bool fatal = (mask & 1) != 0;
			const bool stop = (mask & 2) != 0;
			const bool closing = (mask & 4) != 0;
			const bool hasWork = (mask & 8) != 0;
			const bool timedOut = (mask & 16) != 0;
			WakeDecision want = WakeDecision::Retry;
			if (fatal) want = WakeDecision::Fatal;
			else if (stop || closing) want = WakeDecision::Stopped;
			else if (hasWork) want = WakeDecision::Work;
			else if (timedOut) want = WakeDecision::Timeout;
			CHECK(decideWake(fatal, stop, closing, hasWork, timedOut) == want);
		}

		beginTest("names");
		CHECK(std::string(exchangeModeName(ExchangeMode::Single)) == "single");
		CHECK(std::string(exchangeModeName(ExchangeMode::Threaded)) == "threaded");
		CHECK(std::string(exchangeModeName(static_cast<ExchangeMode>(77))) == "unknown");
		CHECK(std::string(frameEndName(FrameEnd::Swapped)) == "Swapped");
		CHECK(std::string(frameEndName(FrameEnd::Captured)) == "Captured");
		CHECK(std::string(frameEndName(FrameEnd::SkippedSurface)) == "SkippedSurface");
		CHECK(std::string(frameEndName(FrameEnd::Cancelled)) == "Cancelled");
		CHECK(std::string(frameEndName(FrameEnd::Failed)) == "Failed");
		CHECK(std::string(frameEndName(static_cast<FrameEnd>(77))) == "Unknown");
		CHECK(std::string(queueCodeName(QueueCode::Ok)) == "Ok");
		CHECK(std::string(queueCodeName(QueueCode::Busy)) == "Busy");
		CHECK(std::string(queueCodeName(QueueCode::Timeout)) == "Timeout");
		CHECK(std::string(queueCodeName(QueueCode::Closing)) == "Closing");
		CHECK(std::string(queueCodeName(QueueCode::Invalid)) == "Invalid");
		CHECK(std::string(queueCodeName(QueueCode::ControlFull)) == "ControlFull");
		CHECK(std::string(queueCodeName(QueueCode::StaleLease)) == "StaleLease");
		CHECK(std::string(queueCodeName(QueueCode::StaleEpoch)) == "StaleEpoch");
		CHECK(std::string(queueCodeName(static_cast<QueueCode>(77))) == "Unknown");
		CHECK(std::string(stopReasonName(StopReason::None)) == "none");
		CHECK(std::string(stopReasonName(StopReason::Shutdown)) == "shutdown");
		CHECK(std::string(stopReasonName(StopReason::SceneReplace)) == "scene-replace");
		CHECK(std::string(stopReasonName(StopReason::SurfaceLost)) == "surface-lost");
		CHECK(std::string(stopReasonName(StopReason::ConsumerFailure)) == "consumer-failure");
		CHECK(std::string(stopReasonName(StopReason::Destroyed)) == "destroyed");
		CHECK(std::string(stopReasonName(static_cast<StopReason>(77))) == "unknown");
		CHECK(std::string(controlKindName(ControlMessage::Kind::Retire)) == "retire");
		CHECK(std::string(controlKindName(ControlMessage::Kind::Release)) == "release");
		CHECK(std::string(controlKindName(ControlMessage::Kind::Notice)) == "notice");
		CHECK(std::string(controlKindName(static_cast<ControlMessage::Kind>(77))) == "unknown");
		CHECK(std::string(wakeDecisionName(WakeDecision::Fatal)) == "fatal");
		CHECK(std::string(wakeDecisionName(WakeDecision::Stopped)) == "stopped");
		CHECK(std::string(wakeDecisionName(WakeDecision::Work)) == "work");
		CHECK(std::string(wakeDecisionName(WakeDecision::Retry)) == "retry");
		CHECK(std::string(wakeDecisionName(WakeDecision::Timeout)) == "timeout");
		CHECK(std::string(wakeDecisionName(static_cast<WakeDecision>(77))) == "unknown");
	}

	// ---- compile-time value contract ----

	void testStaticContract()
	{
		beginTest("static-contract");
		CHECK(!std::is_copy_constructible_v<Lease>);
		CHECK(!std::is_copy_assignable_v<Lease>);
		CHECK(std::is_nothrow_move_constructible_v<Lease>);
		CHECK(std::is_nothrow_move_assignable_v<Lease>);
		CHECK(std::is_nothrow_destructible_v<Lease>);
		CHECK(std::is_default_constructible_v<Lease>);
		CHECK(!std::is_copy_constructible_v<FramePacket>);
		CHECK(!std::is_copy_assignable_v<FramePacket>);
		CHECK(std::is_nothrow_move_constructible_v<FramePacket>);
		CHECK(std::is_nothrow_move_assignable_v<FramePacket>);
		CHECK(!std::is_copy_constructible_v<FrameExchange>);
		CHECK(!std::is_copy_assignable_v<FrameExchange>);
		CHECK(!std::is_move_constructible_v<FrameExchange>);
		CHECK(!std::is_move_assignable_v<FrameExchange>);
		Lease empty;
		CHECK(!empty.valid());
		CHECK(empty.ticket() == Ticket{});
	}

	// ---- single mode: basic round trip ----

	void testSingleRoundTrip()
	{
		beginTest("single/round-trip");
		struct Seen
		{
			int calls = 0;
			Ticket ticket{};
			std::uint64_t digest = 0;
			Stamp world{};
			std::thread::id thread{};
			bool tokenStopped = true;
			Ticket headerTicket{};
		} seen;
		const std::thread::id mainThread = std::this_thread::get_id();

		ExchangeConfig config;
		config.mode = ExchangeMode::Single;
		config.sceneEpoch = 7;
		config.surfaceEpoch = 9;
		config.firstFrameId = 40;
		config.firstPublicationSeq = 5;

		FrameExchange ex(config, [&](const FramePacket& packet, const Ticket& ticket, std::stop_token token) -> ConsumerResult
		{
			++seen.calls;
			seen.ticket = ticket;
			seen.digest = packet.digest;
			seen.world = packet.header.world;
			seen.thread = std::this_thread::get_id();
			seen.tokenStopped = token.stop_requested();
			seen.headerTicket = packet.header.ticket;
			return swappedSimple(ticket.frameId);
		});

		ExchangeResult<Lease> a = ex.tryAcquire();
		CHECK(a.ok && a.code == QueueCode::Ok);
		CHECK(a.value.valid());
		CHECK(a.value.slot() == 0);
		CHECK(a.value.slotVersion() == 1);
		const Ticket t1 = a.value.ticket();
		CHECK(t1.frameId == 41);
		CHECK(t1.sceneEpoch == 7 && t1.surfaceEpoch == 9 && t1.publicationSeq == 5);
		CHECK(seen.calls == 0); // nothing runs before publish
		Lease lease = std::move(a.value);
		CHECK(lease.valid());
		CHECK(!a.value.valid()); // moved-from

		const Stamp world{ 11, 12, 13, 14 };
		ExchangeResult<Ticket> pub = ex.publish(std::move(lease), makePacket(t1, 0xAAA1, world));
		CHECK(pub.ok && pub.code == QueueCode::Ok);
		CHECK(pub.value == t1);
		CHECK(!lease.valid()); // publish consumes the caller's lease
		// In Single mode the consumer ran inline before publish returned.
		CHECK(seen.calls == 1);
		CHECK(seen.ticket == t1 && seen.headerTicket == t1);
		CHECK(seen.digest == 0xAAA1);
		CHECK(seen.world == world);
		CHECK(seen.thread == mainThread);
		CHECK(seen.tokenStopped == false);
		{
			const ExchangeStats s = ex.stats();
			CHECK(s.acquired == 1 && s.published == 1 && s.receipts == 1 && s.swapped == 1 && s.outstanding == 1);
			CHECK(s.collected == 0 && s.maxOutstanding == 1 && s.maxQueueDepth == 1 && s.abandoned == 0);
		}
		CHECK(ex.closing() == false);
		CHECK(ex.stopReason() == StopReason::None);

		std::optional<FrameReceipt> r = ex.pollReceipt();
		CHECK(r.has_value());
		if (r)
		{
			CHECK(r->ticket == t1);
			CHECK(r->world == world);
			CHECK(r->end == FrameEnd::Swapped);
			CHECK(r->statusOk == true);
			CHECK(r->status == "swapped");
			CHECK(r->completedAtNs > 0);
			CHECK(r->hasSwapReturnedAtNs == true);
			CHECK(r->swapReturnedAtNs == 1041);
		}
		CHECK(!ex.pollReceipt().has_value());
		{
			const ExchangeStats s = ex.stats();
			CHECK(s.collected == 1 && s.outstanding == 0 && s.receipts == 1);
		}

		// Same slot can be re-acquired; slotVersion and frameId advance, the
		// publicationSeq is the next reserved value.
		ExchangeResult<Lease> b = ex.tryAcquire();
		CHECK(b.ok);
		CHECK(b.value.slot() == 0 && b.value.slotVersion() == 2);
		CHECK(b.value.ticket().frameId == 42 && b.value.ticket().publicationSeq == 6);
		const Ticket t2 = b.value.ticket();
		CHECK(ex.publish(std::move(b.value), makePacket(t2, 0xBBB2)).ok);
		r = ex.pollReceipt();
		CHECK(r.has_value());
		if (r)
		{
			CHECK(r->ticket == t2);
			CHECK(r->world == Stamp{});
			CHECK(r->end == FrameEnd::Swapped && r->statusOk && r->status == "swapped");
			CHECK(r->hasSwapReturnedAtNs && r->swapReturnedAtNs == 1042);
		}

		// Stop / join after a clean single-mode run.
		ex.requestStop(StopReason::Shutdown);
		CHECK(ex.closing() && ex.stopReason() == StopReason::Shutdown);
		const ExchangeResult<Lease> closed = ex.tryAcquire();
		CHECK(!closed.ok && closed.code == QueueCode::Closing);
		CHECK(closed.detail.find("stop requested: shutdown") != std::string::npos);
		CHECK(!closed.value.valid());
		const ExchangeResult<Lease> closedLate = ex.acquire(std::chrono::steady_clock::now());
		CHECK(!closedLate.ok && closedLate.code == QueueCode::Closing);
		CHECK(ex.stats().timeouts == 0);
		CHECK(ex.join().ok);
		CHECK(ex.closing() && ex.stopReason() == StopReason::Shutdown);
		CHECK(ex.stats().stopRequests == 1);
	}

	// ---- single mode: every terminal-end combination ----

	void testSingleModeEndSemantics()
	{
		beginTest("single/end-semantics");
		ExchangeConfig config;
		config.mode = ExchangeMode::Single;
		FrameExchange ex(config, [](const FramePacket&, const Ticket& ticket, std::stop_token) -> ConsumerResult
		{
			return consumerResultFor(ticket.frameId);
		});

		for (const Expect& want : kEndTable)
		{
			ExchangeResult<Lease> a = ex.tryAcquire();
			CHECK(a.ok);
			if (!a.ok) return;
			const Ticket t = a.value.ticket();
			CHECK(t.frameId == want.frameId);
			CHECK(t.publicationSeq == want.frameId - 1); // firstPublicationSeq 0, one publish per frame here
			const Stamp world{ want.frameId, 2, 3, 4 };
			const ExchangeResult<Ticket> pub = ex.publish(std::move(a.value), makePacket(t, 700 + want.frameId, world));
			CHECK(pub.ok && pub.value == t);
			const std::optional<FrameReceipt> r = ex.pollReceipt();
			CHECK(r.has_value());
			if (!r) continue;
			CHECK(r->ticket == t);
			CHECK(r->world == world);
			CHECK(r->end == want.end);
			CHECK(r->statusOk == want.statusOk);
			CHECK(r->status == want.status);
			CHECK(r->hasSwapReturnedAtNs == want.hasSwap);
			CHECK(r->swapReturnedAtNs == want.swap);
			CHECK(r->completedAtNs > 0);
			CHECK(!ex.pollReceipt().has_value());
		}
		const ExchangeStats s = ex.stats();
		CHECK(s.acquired == 9 && s.published == 9 && s.receipts == 9 && s.collected == 9 && s.outstanding == 0);
		CHECK(s.swapped == 3);        // frames 1, 5, 6
		CHECK(s.captured == 1);       // frame 2
		CHECK(s.skippedSurface == 1); // frame 3
		CHECK(s.failed == 4);         // frames 4, 7, 8, 9
		CHECK(s.cancelled == 0);      // a consumer cannot fabricate Cancelled
		CHECK(s.abandoned == 0);
		CHECK(s.failed + s.swapped + s.captured + s.skippedSurface + s.cancelled == s.receipts);
		CHECK(ex.join().ok);
	}

	// ---- empty consumer callback is a normal Failed end, not fatal ----

	void testNoConsumer()
	{
		beginTest("single/no-consumer");
		ExchangeConfig config;
		config.mode = ExchangeMode::Single;
		FrameExchange ex(config, FrameConsumer{});
		ExchangeResult<Lease> a = ex.tryAcquire();
		CHECK(a.ok);
		const Ticket t = a.value.ticket();
		const ExchangeResult<Ticket> pub = ex.publish(std::move(a.value), makePacket(t, 5));
		CHECK(pub.ok);
		const std::optional<FrameReceipt> r = ex.pollReceipt();
		CHECK(r.has_value());
		if (r)
		{
			CHECK(r->end == FrameEnd::Failed);
			CHECK(r->statusOk == false);
			CHECK(r->status == "no consumer configured");
			CHECK(!r->hasSwapReturnedAtNs);
		}
		// A missing consumer is not a throw: the exchange stays usable.
		CHECK(!ex.closing());
		CHECK(ex.stopReason() == StopReason::None);
		CHECK(ex.stats().failed == 1 && ex.stats().cancelled == 0 && ex.stats().receipts == 1);
		ExchangeResult<Lease> b = ex.tryAcquire();
		CHECK(b.ok && b.value.slot() == 0 && b.value.slotVersion() == 2 && b.value.ticket().frameId == 2);
		ex.abandon(std::move(b.value));
		CHECK(ex.stats().abandoned == 1);
		CHECK(ex.join().ok);
		CHECK(ex.stopReason() == StopReason::Shutdown);
	}

	// ---- two slots, Busy, Timeout, slot reuse ----

	void testTwoSlotLimit()
	{
		beginTest("slots/two-slot-limit");
		ExchangeConfig config;
		config.mode = ExchangeMode::Single;
		FrameExchange ex(config, [](const FramePacket&, const Ticket& ticket, std::stop_token) -> ConsumerResult
		{
			return consumerResultFor(ticket.frameId);
		});

		ExchangeResult<Lease> a1 = ex.tryAcquire();
		CHECK(a1.ok);
		CHECK(a1.value.slot() == 0 && a1.value.slotVersion() == 1);
		CHECK(a1.value.ticket().frameId == 1 && a1.value.ticket().publicationSeq == 0);
		const Ticket t1 = a1.value.ticket();
		CHECK(ex.publish(std::move(a1.value), makePacket(t1, 1)).ok);

		ExchangeResult<Lease> a2 = ex.tryAcquire();
		CHECK(a2.ok);
		CHECK(a2.value.slot() == 1 && a2.value.slotVersion() == 1);
		CHECK(a2.value.ticket().frameId == 2 && a2.value.ticket().publicationSeq == 1);
		const Ticket t2 = a2.value.ticket();
		CHECK(ex.publish(std::move(a2.value), makePacket(t2, 2)).ok);

		// Both slots are Completed but uncollected: no free slot yet.
		{
			const ExchangeStats s = ex.stats();
			CHECK(s.acquired == 2 && s.published == 2 && s.receipts == 2 && s.outstanding == 2);
			CHECK(s.maxOutstanding == 2 && s.maxQueueDepth == 2 && s.collected == 0);
		}
		ExchangeResult<Lease> busy = ex.tryAcquire();
		CHECK(!busy.ok && busy.code == QueueCode::Busy);
		CHECK(!busy.value.valid());
		CHECK(busy.detail.find("both frame slots are in use") != std::string::npos);
		ExchangeResult<Lease> timedOut = ex.acquire(std::chrono::steady_clock::now() - std::chrono::milliseconds(1));
		CHECK(!timedOut.ok && timedOut.code == QueueCode::Timeout);
		CHECK(!timedOut.value.valid());
		{
			const ExchangeStats s = ex.stats();
			CHECK(s.busyRejects == 1 && s.timeouts == 1);
			CHECK(s.acquired == 2); // failed acquires do not issue a lease or consume a frameId
		}

		// Collecting the first receipt frees slot 0; the next acquire is frameId 3.
		std::optional<FrameReceipt> r1 = ex.pollReceipt();
		CHECK(r1.has_value() && r1->ticket == t1);
		ExchangeResult<Lease> a5 = ex.tryAcquire();
		CHECK(a5.ok);
		CHECK(a5.value.slot() == 0 && a5.value.slotVersion() == 2);
		CHECK(a5.value.ticket().frameId == 3 && a5.value.ticket().publicationSeq == 2);
		// Explicit abandon returns the slot and does not advance publicationSeq.
		ex.abandon(std::move(a5.value));
		CHECK(!a5.value.valid());
		{
			const ExchangeStats s = ex.stats();
			CHECK(s.abandoned == 1 && s.collected == 1 && s.outstanding == 1 && s.published == 2);
		}

		// Destructor abandon: frameId 4, slot 0 version 3.
		ExchangeResult<Lease> a6 = ex.tryAcquire();
		CHECK(a6.ok);
		CHECK(a6.value.slot() == 0 && a6.value.slotVersion() == 3 && a6.value.ticket().frameId == 4);
		{
			Lease temp = std::move(a6.value);
			CHECK(temp.valid());
		}
		CHECK(ex.stats().abandoned == 2);
		CHECK(!a6.value.valid());

		// Collect frame 2: both slots -> Free.
		std::optional<FrameReceipt> r2 = ex.pollReceipt();
		CHECK(r2.has_value() && r2->ticket == t2);
		{
			const ExchangeStats s = ex.stats();
			CHECK(s.outstanding == 0 && s.collected == 2 && s.receipts == 2);
		}

		// Two Building leases can coexist; both slots are then occupied.
		ExchangeResult<Lease> b1 = ex.tryAcquire();
		ExchangeResult<Lease> b2 = ex.tryAcquire();
		CHECK(b1.ok && b2.ok);
		if (b1.ok && b2.ok)
		{
			CHECK(b1.value.slot() == 0 && b1.value.slotVersion() == 4 && b1.value.ticket().frameId == 5);
			CHECK(b2.value.slot() == 1 && b2.value.slotVersion() == 2 && b2.value.ticket().frameId == 6);
			// publicationSeq is reserved when the lease is issued, so two
			// Building leases acquired before any publish carry distinct,
			// increasing values (2 and 3 here after the abandons above).
			CHECK(b1.value.ticket().frameId != b2.value.ticket().frameId);
			CHECK(b1.value.ticket().publicationSeq == 2 && b2.value.ticket().publicationSeq == 3);
		}
		ExchangeResult<Lease> b3 = ex.tryAcquire();
		CHECK(!b3.ok && b3.code == QueueCode::Busy);
		CHECK(ex.stats().busyRejects == 2);
		ExchangeResult<Lease> b4 = ex.acquire(std::chrono::steady_clock::now() - std::chrono::milliseconds(1));
		CHECK(!b4.ok && b4.code == QueueCode::Timeout);
		CHECK(ex.stats().timeouts == 2);
		b1.value.reset();
		b2.value.reset();
		{
			const ExchangeStats s = ex.stats();
			CHECK(s.abandoned == 4 && s.acquired == 6 && s.outstanding == 0 && s.published == 2);
		}
		ExchangeResult<Lease> c1 = ex.tryAcquire();
		CHECK(c1.ok);
		CHECK(c1.value.slot() == 0 && c1.value.slotVersion() == 5 && c1.value.ticket().frameId == 7);
		// b2 (seq 3) was the top reservation and rolled back when abandoned; b1
		// (seq 2) left a hole, so the next lease reuses 3.
		CHECK(c1.value.ticket().publicationSeq == 3);
		c1.value.reset();
		CHECK(ex.join().ok);
	}

	// ---- Lease move semantics ----

	void testLeaseMoveSemantics()
	{
		ExchangeConfig config;
		config.mode = ExchangeMode::Single;
		auto okConsumer = [](const FramePacket&, const Ticket& ticket, std::stop_token) -> ConsumerResult { return swappedSimple(ticket.frameId); };

		// (1) move construction; a moved-from lease destroyed at scope exit
		// must not return the slot now owned by the destination.
		beginTest("lease/move-construct");
		{
			FrameExchange ex(config, okConsumer);
			Lease l1;
			{
				ExchangeResult<Lease> r = ex.tryAcquire();
				CHECK(r.ok);
				l1 = std::move(r.value);
				CHECK(!r.value.valid());
				// r.value (moved-from) is destroyed here.
			}
			CHECK(l1.valid());
			CHECK(l1.slot() == 0 && l1.slotVersion() == 1 && l1.ticket().frameId == 1);
			CHECK(ex.stats().abandoned == 0);

			Lease l2 = std::move(l1);
			CHECK(!l1.valid() && l2.valid());
			CHECK(l2.slot() == 0 && l2.slotVersion() == 1 && l2.ticket().frameId == 1);
			{
				Lease ghost = std::move(l1); // moving from an already moved-from lease
				CHECK(!ghost.valid());
			}
			CHECK(ex.stats().abandoned == 0);
			const Ticket t1 = l2.ticket();
			CHECK(ex.publish(std::move(l2), makePacket(t1, 11)).ok);
			CHECK(!l2.valid());
			const std::optional<FrameReceipt> r = ex.pollReceipt();
			CHECK(r.has_value() && r->ticket == t1 && r->end == FrameEnd::Swapped);
			CHECK(ex.stats().abandoned == 0);
			CHECK(ex.join().ok);
		}

		// (2) move assignment returns the target's old slot first.
		beginTest("lease/move-assign");
		{
			FrameExchange ex(config, okConsumer);
			ExchangeResult<Lease> r1 = ex.tryAcquire(); // slot 0 v1 frame 1
			ExchangeResult<Lease> r2 = ex.tryAcquire(); // slot 1 v1 frame 2
			CHECK(r1.ok && r2.ok);
			Lease target = std::move(r1.value);
			CHECK(ex.stats().abandoned == 0);
			target = std::move(r2.value);
			CHECK(ex.stats().abandoned == 1); // old slot 0 released
			CHECK(!r2.value.valid());
			CHECK(target.valid());
			CHECK(target.slot() == 1 && target.slotVersion() == 1 && target.ticket().frameId == 2);
			// Self-move keeps the lease valid.
			Lease& alias = target;
			target = std::move(alias);
			CHECK(target.valid());
			CHECK(target.slot() == 1 && target.slotVersion() == 1 && target.ticket().frameId == 2);
			// The released slot 0 is free and re-acquirable (version bumped).
			ExchangeResult<Lease> r3 = ex.tryAcquire();
			CHECK(r3.ok);
			CHECK(r3.value.slot() == 0 && r3.value.slotVersion() == 2 && r3.value.ticket().frameId == 3);
			ex.abandon(std::move(r3.value));
			CHECK(ex.stats().abandoned == 2);
			// Only frame 2 is published; its receipt matches the ticket carried by the lease.
			const Ticket t2 = target.ticket();
			const ExchangeResult<Ticket> pub = ex.publish(std::move(target), makePacket(t2, 22));
			CHECK(pub.ok && pub.value == t2);
			const std::optional<FrameReceipt> rec = ex.pollReceipt();
			CHECK(rec.has_value() && rec->ticket == t2 && rec->end == FrameEnd::Swapped);
			CHECK(ex.stats().published == 1 && ex.stats().receipts == 1);
			CHECK(ex.join().ok);
		}

		// (3) moved-from lease destroyed while a *new* lease owns the same slot.
		beginTest("lease/moved-from-dtor-no-release");
		{
			FrameExchange ex(config, okConsumer);
			Lease consumed;
			const Ticket t1 = [&]
			{
				ExchangeResult<Lease> r = ex.tryAcquire(); // slot 0 v1 frame 1
				consumed = std::move(r.value);
				return consumed.ticket();
			}();
			CHECK(ex.publish(std::move(consumed), makePacket(t1, 31)).ok);
			CHECK(!consumed.valid());
			const std::optional<FrameReceipt> rec = ex.pollReceipt();
			CHECK(rec.has_value() && rec->ticket == t1);
			ExchangeResult<Lease> r2 = ex.tryAcquire(); // slot 0 v2 frame 2, still Building
			CHECK(r2.ok);
			CHECK(r2.value.slot() == 0 && r2.value.slotVersion() == 2 && r2.value.ticket().frameId == 2);
			consumed = Lease{}; // destroy the moved-from lease: must not touch slot 0
			CHECK(ex.stats().abandoned == 0);
			CHECK(ex.stats().outstanding == 0);
			CHECK(r2.value.valid());
			const Ticket t2 = r2.value.ticket();
			CHECK(ex.publish(std::move(r2.value), makePacket(t2, 32)).ok); // new lease still owns the slot
			const std::optional<FrameReceipt> rec2 = ex.pollReceipt();
			CHECK(rec2.has_value() && rec2->ticket == t2 && rec2->end == FrameEnd::Swapped);
			CHECK(ex.stats().published == 2 && ex.stats().receipts == 2 && ex.stats().abandoned == 0);
			CHECK(ex.join().ok);
		}
	}

	// ---- publish validation: Invalid / StaleLease ----

	void testPublishValidationFailures()
	{
		beginTest("publish/validation");
		ExchangeConfig config;
		config.mode = ExchangeMode::Single;
		auto okConsumer = [](const FramePacket&, const Ticket& ticket, std::stop_token) -> ConsumerResult { return swappedSimple(ticket.frameId); };
		FrameExchange ex(config, okConsumer);

		// (1) empty lease
		ExchangeResult<Ticket> bad1 = ex.publish(Lease{}, makePacket(Ticket{}, 1));
		CHECK(!bad1.ok && bad1.code == QueueCode::Invalid);
		CHECK(bad1.detail == "lease is not valid");
		{
			const ExchangeStats s = ex.stats();
			CHECK(s.invalidRejects == 1 && s.published == 0 && s.receipts == 0 && s.abandoned == 0 && s.outstanding == 0);
		}

		// (2) header ticket mismatch: Invalid, slot returned and counted abandoned, no receipt.
		ExchangeResult<Lease> a1 = ex.tryAcquire();
		CHECK(a1.ok);
		const Ticket t1 = a1.value.ticket();
		Ticket wrongHeader = t1;
		wrongHeader.frameId += 50;
		ExchangeResult<Ticket> bad2 = ex.publish(std::move(a1.value), makePacket(wrongHeader, 21));
		CHECK(!bad2.ok && bad2.code == QueueCode::Invalid);
		CHECK(bad2.detail == "packet header ticket does not match the lease ticket");
		CHECK(!a1.value.valid()); // consumed by the failed publish
		{
			const ExchangeStats s = ex.stats();
			CHECK(s.invalidRejects == 2 && s.abandoned == 1 && s.published == 0 && s.receipts == 0 && s.outstanding == 0);
		}
		CHECK(!ex.pollReceipt().has_value());
		ExchangeResult<Lease> a2 = ex.tryAcquire(); // slot 0 v2, frameId 2 (failed publish consumed no frameId)
		CHECK(a2.ok);
		CHECK(a2.value.slot() == 0 && a2.value.slotVersion() == 2 && a2.value.ticket().frameId == 2);

		// (3) forged stale lease against a Building slot: old slotVersion + old ticket.
		Lease stale = ex.forgeLeaseForTest(0, 1, t1);
		CHECK(stale.valid());
		ExchangeResult<Ticket> bad3 = ex.publish(std::move(stale), makePacket(t1, 22));
		CHECK(!bad3.ok && bad3.code == QueueCode::StaleLease);
		CHECK(!stale.valid());
		CHECK(ex.stats().staleLeaseRejects == 1);
		CHECK(ex.stats().published == 0 && ex.stats().receipts == 0 && ex.stats().abandoned == 1);
		CHECK(a2.value.valid()); // the stale publish did not consume or release the new lease

		// same slot/version, different ticket -> stale
		const Ticket forgedTicket = [&]
		{
			Ticket t = a2.value.ticket();
			t.frameId += 100;
			return t;
		}();
		ExchangeResult<Ticket> bad4 = ex.publish(ex.forgeLeaseForTest(0, 2, forgedTicket), makePacket(forgedTicket, 23));
		CHECK(!bad4.ok && bad4.code == QueueCode::StaleLease);
		// future slotVersion -> stale
		ExchangeResult<Ticket> bad5 = ex.publish(ex.forgeLeaseForTest(0, 3, a2.value.ticket()), makePacket(a2.value.ticket(), 24));
		CHECK(!bad5.ok && bad5.code == QueueCode::StaleLease);
		// out-of-range slot -> stale, no crash
		ExchangeResult<Ticket> bad6 = ex.publish(ex.forgeLeaseForTest(FrameExchange::kSlotCount + 5, 1, a2.value.ticket()), makePacket(a2.value.ticket(), 25));
		CHECK(!bad6.ok && bad6.code == QueueCode::StaleLease);
		CHECK(ex.stats().staleLeaseRejects == 4);
		CHECK(ex.stats().abandoned == 1 && ex.stats().outstanding == 0 && ex.stats().receipts == 0);
		CHECK(a2.value.valid());

		// The genuine lease still publishes normally.
		const Ticket t2 = a2.value.ticket();
		const ExchangeResult<Ticket> pub2 = ex.publish(std::move(a2.value), makePacket(t2, 26));
		CHECK(pub2.ok && pub2.value == t2);
		const std::optional<FrameReceipt> rec2 = ex.pollReceipt();
		CHECK(rec2.has_value() && rec2->ticket == t2 && rec2->end == FrameEnd::Swapped);
		CHECK(ex.stats().published == 1 && ex.stats().receipts == 1 && ex.stats().staleLeaseRejects == 4);

		// (4) a lease owned by another exchange -> Invalid on this exchange; the
		// owning exchange gets its slot back when the consumed lease is destroyed.
		beginTest("publish/foreign-lease");
		FrameExchange other(config, okConsumer);
		ExchangeResult<Lease> foreign = other.tryAcquire();
		CHECK(foreign.ok);
		const Ticket ft = foreign.value.ticket();
		ExchangeResult<Ticket> bad7 = ex.publish(std::move(foreign.value), makePacket(ft, 31));
		CHECK(!bad7.ok && bad7.code == QueueCode::Invalid);
		CHECK(bad7.detail == "lease belongs to a different exchange");
		CHECK(!foreign.value.valid());
		{
			const ExchangeStats s = ex.stats();
			CHECK(s.invalidRejects == 3 && s.published == 1 && s.abandoned == 1 && s.receipts == 1);
			CHECK(s.staleLeaseRejects == 4);
		}
		{
			const ExchangeStats s = other.stats();
			CHECK(s.acquired == 1 && s.abandoned == 1 && s.published == 0 && s.receipts == 0 && s.outstanding == 0);
		}
		ExchangeResult<Lease> again = other.tryAcquire();
		CHECK(again.ok);
		CHECK(again.value.slot() == 0 && again.value.slotVersion() == 2 && again.value.ticket().frameId == 2);
		other.abandon(std::move(again.value));
		CHECK(other.stats().abandoned == 2);
		CHECK(ex.join().ok);
	}

	// ---- a forged / stale lease never disturbs a re-acquired slot ----

	void testStaleLeaseProtectsReacquiredSlot()
	{
		beginTest("publish/stale-vs-reacquired-slot");
		ExchangeConfig config;
		config.mode = ExchangeMode::Single;
		FrameExchange ex(config, [](const FramePacket&, const Ticket&, std::stop_token) -> ConsumerResult { return swappedSimple(1); });

		// Frame 1: slot 0, version 1; publish + collect.
		ExchangeResult<Lease> a1 = ex.tryAcquire();
		CHECK(a1.ok);
		const Ticket oldTicket = a1.value.ticket();
		const std::uint64_t oldVersion = a1.value.slotVersion();
		CHECK(oldVersion == 1 && oldTicket.frameId == 1);
		CHECK(ex.publish(std::move(a1.value), makePacket(oldTicket, 1)).ok);
		const std::optional<FrameReceipt> r1 = ex.pollReceipt();
		CHECK(r1.has_value() && r1->ticket == oldTicket);
		CHECK(ex.stats().receipts == 1 && ex.stats().collected == 1 && ex.stats().abandoned == 0);

		// Frame 2 re-acquires slot 0 with version 2; do not publish yet.
		ExchangeResult<Lease> a2 = ex.tryAcquire();
		CHECK(a2.ok);
		const Ticket newTicket = a2.value.ticket();
		CHECK(a2.value.slot() == 0 && a2.value.slotVersion() == 2);
		CHECK(newTicket.frameId == 2 && newTicket.publicationSeq == 1);

		// A forged lease with the old (slot, version, ticket) is rejected as
		// StaleLease: it must not release the new Building slot and must not
		// produce a receipt.
		ExchangeResult<Ticket> stalePub = ex.publish(ex.forgeLeaseForTest(0, oldVersion, oldTicket), makePacket(oldTicket, 3));
		CHECK(!stalePub.ok && stalePub.code == QueueCode::StaleLease);
		CHECK(stalePub.detail.find("lease is stale") != std::string::npos);
		{
			const ExchangeStats s = ex.stats();
			CHECK(s.staleLeaseRejects == 1);
			CHECK(s.abandoned == 0);           // the new Building slot was not abandoned
			CHECK(s.published == 1);           // only frame 1 was accepted
			CHECK(s.receipts == 1);            // no receipt for the forged attempt
			CHECK(s.collected == 1);
			CHECK(s.outstanding == 0);
		}
		CHECK(!ex.pollReceipt().has_value());
		CHECK(a2.value.valid());

		// Dropping a forged lease object (undefined ownership) must also be a
		// no-op: releaseLease_ only returns a slot whose version still matches.
		{
			Lease forged = ex.forgeLeaseForTest(0, oldVersion, oldTicket);
			CHECK(forged.valid());
		}
		{
			Lease forgedFuture = ex.forgeLeaseForTest(0, 99, newTicket);
			CHECK(forgedFuture.valid());
		}
		CHECK(ex.stats().abandoned == 0);
		CHECK(ex.stats().staleLeaseRejects == 1); // lease destructors do not count as publish rejects
		CHECK(a2.value.valid());

		// The genuine new lease still publishes and completes.
		const ExchangeResult<Ticket> pub = ex.publish(std::move(a2.value), makePacket(newTicket, 4));
		CHECK(pub.ok && pub.value == newTicket);
		const std::optional<FrameReceipt> r2 = ex.pollReceipt();
		CHECK(r2.has_value() && r2->ticket == newTicket && r2->end == FrameEnd::Swapped);
		{
			const ExchangeStats s = ex.stats();
			CHECK(s.published == 2 && s.receipts == 2 && s.collected == 2 && s.abandoned == 0);
		}
		CHECK(ex.join().ok);
	}

	// ---- epochs: Building lease becomes StaleEpoch; closing rejects changes ----

	void testEpochBuildingLease()
	{
		beginTest("epoch/building-lease");
		ExchangeConfig config;
		config.mode = ExchangeMode::Single;
		config.sceneEpoch = 1;
		config.surfaceEpoch = 1;
		FrameExchange ex(config, [](const FramePacket&, const Ticket& ticket, std::stop_token) -> ConsumerResult { return swappedSimple(ticket.frameId); });

		ExchangeResult<Lease> a = ex.tryAcquire();
		CHECK(a.ok);
		const Ticket old = a.value.ticket();
		CHECK(old.frameId == 1 && old.sceneEpoch == 1 && old.surfaceEpoch == 1 && old.publicationSeq == 0);
		// Same epoch is a no-op.
		CHECK(ex.beginSceneEpoch(1).ok);
		CHECK(ex.beginSceneEpoch(1, "ignored-reason").ok);
		CHECK(ex.beginSurfaceEpoch(1, "ignored-reason").ok);
		CHECK(a.value.valid());
		CHECK(ex.stats().abandoned == 0 && ex.stats().cancelled == 0);

		CHECK(ex.beginSceneEpoch(2, "scene-replace").ok);
		ExchangeResult<Ticket> stale = ex.publish(std::move(a.value), makePacket(old, 41));
		CHECK(!stale.ok && stale.code == QueueCode::StaleEpoch);
		CHECK(stale.detail == "lease belongs to a superseded epoch");
		CHECK(!a.value.valid());
		{
			const ExchangeStats s = ex.stats();
			CHECK(s.acquired == 1 && s.published == 0 && s.receipts == 0 && s.abandoned == 1 && s.outstanding == 0 && s.cancelled == 0);
		}
		CHECK(!ex.pollReceipt().has_value());

		// Slot returned; the next lease carries the new scene epoch.
		ExchangeResult<Lease> b = ex.tryAcquire();
		CHECK(b.ok);
		CHECK(b.value.slot() == 0 && b.value.slotVersion() == 2);
		CHECK(b.value.ticket().frameId == 2 && b.value.ticket().sceneEpoch == 2 && b.value.ticket().surfaceEpoch == 1);
		const Ticket bt = b.value.ticket();
		CHECK(ex.beginSurfaceEpoch(5, "surface-lost").ok);
		ExchangeResult<Ticket> stale2 = ex.publish(std::move(b.value), makePacket(bt, 42));
		CHECK(!stale2.ok && stale2.code == QueueCode::StaleEpoch);
		{
			const ExchangeStats s = ex.stats();
			CHECK(s.abandoned == 2 && s.published == 0 && s.receipts == 0);
		}

		// A lease acquired after both changes uses scene 2 / surface 5 and works.
		ExchangeResult<Lease> c = ex.tryAcquire();
		CHECK(c.ok);
		const Ticket ct = c.value.ticket();
		CHECK(ct.frameId == 3 && ct.sceneEpoch == 2 && ct.surfaceEpoch == 5 && ct.publicationSeq == 0);
		const ExchangeResult<Ticket> pub = ex.publish(std::move(c.value), makePacket(ct, 43));
		CHECK(pub.ok && pub.value == ct);
		const std::optional<FrameReceipt> rec = ex.pollReceipt();
		CHECK(rec.has_value() && rec->ticket == ct && rec->end == FrameEnd::Swapped);
		// Same-epoch calls remain no-ops after a publish.
		CHECK(ex.beginSceneEpoch(2).ok && ex.beginSurfaceEpoch(5).ok);
		CHECK(ex.stats().published == 1 && ex.stats().cancelled == 0);

		ex.requestStop(StopReason::Shutdown);
		const QueueResult q1 = ex.beginSceneEpoch(9, "too-late");
		CHECK(!q1.ok && q1.code == QueueCode::Closing);
		const QueueResult q2 = ex.beginSurfaceEpoch(9, "too-late");
		CHECK(!q2.ok && q2.code == QueueCode::Closing);
		CHECK(ex.join().ok);
	}

	// ---- epochs: queued Ready tickets cancelled; executing frame untouched ----

	void runEpochQueuedTest(bool sceneEpochChange)
	{
		beginTest(sceneEpochChange ? "epoch/scene-queued-threaded" : "epoch/surface-queued-threaded");
		Gate gate;
		std::mutex seenMutex;
		std::vector<Id> executed;
		std::atomic<int> calls{ 0 };
		const char* reason = sceneEpochChange ? "scene-replace" : "surface-lost";

		ExchangeConfig config;
		config.mode = ExchangeMode::Threaded;
		config.sceneEpoch = 1;
		config.surfaceEpoch = 1;
		FrameExchange ex(config, [&](const FramePacket&, const Ticket& ticket, std::stop_token) -> ConsumerResult
		{
			++calls;
			{
				std::lock_guard<std::mutex> lock(seenMutex);
				executed.push_back(ticket.frameId);
			}
			if (ticket.frameId == 1)
			{
				gate.signalStarted();
				gate.waitOpen();
			}
			return swappedSimple(ticket.frameId);
		});

		ExchangeResult<Lease> a1 = ex.tryAcquire();
		CHECK(a1.ok);
		const Ticket t1 = a1.value.ticket();
		CHECK(t1.frameId == 1);
		CHECK(ex.publish(std::move(a1.value), makePacket(t1, 101)).ok);
		const bool started = gate.waitStarted(5000);
		CHECK(started); // frame 1 is executing (Executing stage, blocked in the callback)

		ExchangeResult<Lease> a2 = ex.tryAcquire();
		CHECK(a2.ok);
		const Ticket t2 = a2.value.ticket();
		CHECK(t2.frameId == 2);
		CHECK(ex.publish(std::move(a2.value), makePacket(t2, 102)).ok);
		CHECK(ex.stats().published == 2 && ex.stats().receipts == 0 && ex.stats().outstanding == 2);
		CHECK(!ex.pollReceipt().has_value());

		// Change the epoch: the queued old-epoch ticket is cancelled at once.
		const QueueResult changed = sceneEpochChange ? ex.beginSceneEpoch(2, reason) : ex.beginSurfaceEpoch(2, reason);
		CHECK(changed.ok);
		{
			const ExchangeStats s = ex.stats();
			CHECK(s.cancelled == 1 && s.receipts == 1 && s.published == 2 && s.collected == 0);
		}
		// Same epoch again: no-op, no extra receipt.
		const QueueResult same = sceneEpochChange ? ex.beginSceneEpoch(2) : ex.beginSurfaceEpoch(2);
		CHECK(same.ok);
		CHECK(ex.stats().cancelled == 1 && ex.stats().receipts == 1);
		// Frame 1 is still executing and sits at the head of the receipt queue,
		// so frame 2's Cancelled receipt is not observable yet.
		CHECK(!ex.pollReceipt().has_value());
		CHECK(ex.stats().collected == 0 && ex.stats().outstanding == 2);

		// Releasing the executing frame lets it finish normally (Swapped).
		gate.release();
		CHECK(waitFor([&] { return ex.stats().receipts >= 2; }));
		std::optional<FrameReceipt> r1 = ex.pollReceipt();
		CHECK(r1.has_value());
		if (r1)
		{
			CHECK(r1->ticket == t1);
			CHECK(r1->end == FrameEnd::Swapped);
			CHECK(r1->statusOk == true);
			CHECK(r1->hasSwapReturnedAtNs && r1->swapReturnedAtNs == 1001);
		}
		std::optional<FrameReceipt> r2 = ex.pollReceipt();
		CHECK(r2.has_value());
		if (r2)
		{
			CHECK(r2->ticket == t2);
			CHECK(r2->end == FrameEnd::Cancelled);
			CHECK(r2->statusOk == false);
			CHECK(r2->status == reason);
			CHECK(!r2->hasSwapReturnedAtNs);
			CHECK(r2->completedAtNs > 0);
		}
		CHECK(!ex.pollReceipt().has_value());
		{
			const ExchangeStats s = ex.stats();
			CHECK(s.receipts == 2 && s.collected == 2 && s.cancelled == 1 && s.swapped == 1 && s.failed == 0);
			CHECK(s.outstanding == 0);
		}

		// Frame 2 never reached the consumer.
		CHECK(calls.load() == 1);
		{
			std::lock_guard<std::mutex> lock(seenMutex);
			CHECK(executed.size() == 1 && executed[0] == 1);
		}

		// A frame acquired after the change carries the new epoch and runs fine.
		ExchangeResult<Lease> a3 = ex.tryAcquire();
		CHECK(a3.ok);
		const Ticket t3 = a3.value.ticket();
		CHECK(t3.frameId == 3);
		CHECK(t3.sceneEpoch == (sceneEpochChange ? 2u : 1u));
		CHECK(t3.surfaceEpoch == (sceneEpochChange ? 1u : 2u));
		CHECK(t3.publicationSeq == 2);
		CHECK(ex.publish(std::move(a3.value), makePacket(t3, 103)).ok);
		const QueueResult drained = ex.drainThrough(t3, deadlineAfterMs(5000));
		CHECK(drained.ok);
		// takeCollected() returns every receipt collected so far, including the
		// two pollReceipt() calls above: t1 Swapped, t2 Cancelled, t3 Swapped.
		const std::vector<FrameReceipt> bag = ex.takeCollected();
		CHECK(bag.size() == 3);
		if (bag.size() == 3)
		{
			CHECK(bag[0].ticket == t1 && bag[0].end == FrameEnd::Swapped && bag[0].statusOk);
			CHECK(bag[1].ticket == t2 && bag[1].end == FrameEnd::Cancelled && !bag[1].statusOk);
			CHECK(bag[2].ticket == t3 && bag[2].end == FrameEnd::Swapped && bag[2].statusOk);
		}
		CHECK(ex.takeCollected().empty()); // the log is cleared by takeCollected()
		// acceptedTickets() lists every accepted frame (cancelled included),
		// ordered by publicationSeq.
		const std::vector<Ticket> accepted = ex.acceptedTickets();
		CHECK(accepted.size() == 3);
		if (accepted.size() == 3)
		{
			CHECK(accepted[0].frameId == 1 && accepted[1].frameId == 2 && accepted[2].frameId == 3);
			CHECK(accepted[0].publicationSeq == 0 && accepted[1].publicationSeq == 1 && accepted[2].publicationSeq == 2);
		}
		CHECK(ex.stats().cancelled == 1 && ex.stats().collected == 3);
		CHECK(ex.join().ok);
	}

	void testEpochQueuedThreaded()
	{
		runEpochQueuedTest(true);
		runEpochQueuedTest(false);
	}

	// ---- threaded mode: FIFO order, both slots in flight, consumer thread ----

	void testOwnerService()
	{
		beginTest("threaded/owner-service");
		ExchangeConfig config;
		config.mode = ExchangeMode::Threaded;
		config.firstPublicationSeq = 1;
		std::thread::id owner;
		FrameExchange ex(config, [&](const FramePacket&, const Ticket& ticket, std::stop_token) {
			owner = std::this_thread::get_id();
			return consumerResultFor(ticket.frameId);
		});
		auto a = ex.tryAcquire();
		FramePacket packet;
		packet.header.ticket = a.value.ticket();
		const auto accepted = ex.publish(std::move(a.value), std::move(packet));
		CHECK(accepted.ok);
		std::thread::id executed{};
		auto record = [](void* id) { *static_cast<std::thread::id*>(id) = std::this_thread::get_id(); };
		CHECK(ex.serviceOwner(record, &executed));
		CHECK(executed != std::this_thread::get_id());
		CHECK(owner == executed);
		CHECK(ex.pollReceipt().has_value());
		CHECK(ex.beginSceneEpoch(2, "new projection", true).ok);
		auto b = ex.tryAcquire();
		CHECK(b.value.ticket().publicationSeq == 1 && b.value.ticket().frameId == 2);
		ex.requestStop();
		CHECK(!ex.serviceOwner(record, &executed));
		ex.join();
	}

	void testThreadedBasicFifo()
	{
		beginTest("threaded/basic-fifo");
		const std::thread::id mainThread = std::this_thread::get_id();
		std::mutex seenMutex;
		std::vector<Id> executed;
		std::thread::id consumerThread{};
		std::atomic<int> active{ 0 };
		std::atomic<int> maxActive{ 0 };
		std::atomic<int> total{ 0 };

		ExchangeConfig config;
		config.mode = ExchangeMode::Threaded;
		FrameExchange ex(config, [&](const FramePacket& packet, const Ticket& ticket, std::stop_token token) -> ConsumerResult
		{
			const int now = active.fetch_add(1) + 1;
			int prev = maxActive.load();
			while (now > prev && !maxActive.compare_exchange_weak(prev, now)) {}
			{
				std::lock_guard<std::mutex> lock(seenMutex);
				consumerThread = std::this_thread::get_id();
				executed.push_back(ticket.frameId);
			}
			CHECK(packet.header.ticket == ticket);
			CHECK(packet.digest == 9000 + ticket.frameId);
			CHECK(packet.header.world.documentGeneration == 5);
			CHECK(!token.stop_requested());
			active.fetch_sub(1);
			total.fetch_add(1);
			return consumerResultFor(ticket.frameId);
		});

		std::vector<Ticket> tickets;
		std::vector<FrameReceipt> polled;
		Id nextToPoll = 1;
		for (Id fid = 1; fid <= 6; ++fid)
		{
			// Slot capacity is 2: collect the oldest receipt before acquiring a
			// third frame. pollReceipt is called only once the oldest frame is
			// known terminal (receipts counter is read under the exchange lock).
			if (ex.stats().outstanding == 2)
			{
				CHECK(waitFor([&] { return ex.stats().receipts >= static_cast<std::uint64_t>(nextToPoll); }));
				std::optional<FrameReceipt> rec = ex.pollReceipt();
				CHECK(rec.has_value());
				if (rec)
				{
					CHECK(rec->ticket.frameId == nextToPoll);
					polled.push_back(*rec);
					++nextToPoll;
				}
			}
			ExchangeResult<Lease> a = ex.tryAcquire();
			CHECK(a.ok);
			if (!a.ok) break;
			CHECK(a.value.ticket().frameId == fid);
			const Ticket t = a.value.ticket();
			const ExchangeResult<Ticket> pub = ex.publish(std::move(a.value), makePacket(t, 9000 + fid, Stamp{ 5, 0, 0, 0 }));
			CHECK(pub.ok && pub.value == t);
			tickets.push_back(t);
		}
		CHECK(tickets.size() == 6);
		CHECK(waitFor([&] { return ex.stats().receipts >= 6; }));
		while (nextToPoll <= 6)
		{
			std::optional<FrameReceipt> rec = ex.pollReceipt();
			CHECK(rec.has_value());
			if (!rec) break;
			CHECK(rec->ticket.frameId == nextToPoll);
			polled.push_back(*rec);
			++nextToPoll;
		}
		CHECK(!ex.pollReceipt().has_value());
		CHECK(polled.size() == 6);
		CHECK(ex.acceptedTickets().size() <= 3);
		for (std::size_t i = 0; i < polled.size() && i < 6; ++i)
		{
			const FrameReceipt& r = polled[i];
			const Expect& want = kEndTable[i];
			CHECK(r.ticket == tickets[i]);
			CHECK(r.ticket.frameId == want.frameId);
			CHECK((r.world == Stamp{ 5, 0, 0, 0 }));
			CHECK(r.end == want.end);
			CHECK(r.statusOk == want.statusOk);
			CHECK(r.status == want.status);
			CHECK(r.hasSwapReturnedAtNs == want.hasSwap);
			CHECK(r.swapReturnedAtNs == want.swap);
			CHECK(r.completedAtNs > 0);
		}
		{
			const ExchangeStats s = ex.stats();
			CHECK(s.acquired == 6 && s.published == 6 && s.receipts == 6 && s.collected == 6);
			CHECK(s.outstanding == 0 && s.maxOutstanding == 2 && s.maxQueueDepth == 2);
			CHECK(s.swapped == 3 && s.captured == 1 && s.skippedSurface == 1 && s.failed == 1);
			CHECK(s.cancelled == 0 && s.abandoned == 0 && s.busyRejects == 0 && s.timeouts == 0);
			CHECK(s.invalidRejects == 0 && s.staleLeaseRejects == 0);
		}
		// pollReceipt() also appends to the collected log, so after polling all
		// 6 receipts individually takeCollected() returns the same 6 and clears.
		CHECK(ex.takeCollected().size() == 6);
		CHECK(ex.takeCollected().empty());
		CHECK(ex.join().ok);
		CHECK(ex.stats().stopRequests == 1);
		CHECK(ex.stopReason() == StopReason::Shutdown);
		CHECK(total.load() == 6);
		CHECK(maxActive.load() == 1); // one consumer, one frame at a time
		{
			std::lock_guard<std::mutex> lock(seenMutex);
			CHECK(consumerThread != std::thread::id{});
			CHECK(consumerThread != mainThread);
			CHECK(executed.size() == 6);
			if (executed.size() == 6)
			{
				for (Id fid = 1; fid <= 6; ++fid) CHECK(executed[static_cast<std::size_t>(fid - 1)] == fid);
			}
		}
	}

	// ---- threaded mode: stop while executing; queued frame cancelled only ----

	void testThreadedStopWhileExecuting()
	{
		beginTest("threaded/stop-while-executing");
		Gate gate;
		std::mutex seenMutex;
		std::vector<Id> executed;

		ExchangeConfig config;
		config.mode = ExchangeMode::Threaded;
		FrameExchange ex(config, [&](const FramePacket&, const Ticket& ticket, std::stop_token) -> ConsumerResult
		{
			{
				std::lock_guard<std::mutex> lock(seenMutex);
				executed.push_back(ticket.frameId);
			}
			if (ticket.frameId == 1)
			{
				gate.signalStarted();
				gate.waitOpen();
			}
			return swappedSimple(ticket.frameId);
		});

		ExchangeResult<Lease> a1 = ex.tryAcquire();
		CHECK(a1.ok);
		const Ticket t1 = a1.value.ticket();
		CHECK(ex.publish(std::move(a1.value), makePacket(t1, 101)).ok);
		const bool started = gate.waitStarted(5000);
		CHECK(started);

		ExchangeResult<Lease> a2 = ex.tryAcquire();
		CHECK(a2.ok);
		const Ticket t2 = a2.value.ticket();
		CHECK(t2.frameId == 2);
		CHECK(ex.publish(std::move(a2.value), makePacket(t2, 102)).ok);
		CHECK(ex.stats().receipts == 0 && ex.stats().published == 2 && ex.stats().outstanding == 2);

		// Messages queued before stop must survive the stop and stay pollable.
		CHECK((ex.postControl(ControlMessage{ ControlMessage::Kind::Retire, 7, "retire-7" }).ok));
		CHECK((ex.postControl(ControlMessage{ ControlMessage::Kind::Notice, 8, "notice-8" }).ok));

		ex.requestStop(StopReason::Shutdown);
		CHECK(ex.closing());
		CHECK(ex.stopReason() == StopReason::Shutdown);
		CHECK(ex.stats().stopRequests == 1);
		// The queued frame is cancelled synchronously; the executing frame is not.
		CHECK(ex.stats().cancelled == 1 && ex.stats().receipts == 1);
		CHECK(!ex.pollReceipt().has_value()); // frame 1 is still at the head
		{
			const ExchangeResult<Lease> closed = ex.tryAcquire();
			CHECK(!closed.ok && closed.code == QueueCode::Closing);
		}
		// Idempotent stop: the first reason wins and cancellation is not repeated.
		ex.requestStop(StopReason::SceneReplace);
		CHECK(ex.closing() && ex.stopReason() == StopReason::Shutdown);
		CHECK(ex.stats().stopRequests == 2);
		CHECK(ex.stats().cancelled == 1 && ex.stats().receipts == 1);
		{
			const QueueResult late = ex.postControl(ControlMessage{ ControlMessage::Kind::Notice, 9, "late" });
			CHECK(!late.ok && late.code == QueueCode::Closing);
		}

		// Release the executing frame: it completes normally, then the consumer
		// thread exits; join waits for that and can be called repeatedly.
		gate.release();
		CHECK(waitFor([&] { return ex.stats().receipts >= 2; }));
		CHECK(ex.join().ok);
		CHECK(ex.join().ok);
		CHECK(ex.closing() && ex.stopReason() == StopReason::Shutdown);
		CHECK(ex.stats().stopRequests == 2); // join() does not add a stop request when already closing

		std::optional<FrameReceipt> r1 = ex.pollReceipt();
		CHECK(r1.has_value());
		if (r1)
		{
			CHECK(r1->ticket == t1);
			CHECK(r1->end == FrameEnd::Swapped);
			CHECK(r1->statusOk == true);
			CHECK(r1->hasSwapReturnedAtNs && r1->swapReturnedAtNs == 1001);
		}
		std::optional<FrameReceipt> r2 = ex.pollReceipt();
		CHECK(r2.has_value());
		if (r2)
		{
			CHECK(r2->ticket == t2);
			CHECK(r2->end == FrameEnd::Cancelled);
			CHECK(r2->statusOk == false);
			CHECK(r2->status == "stop:shutdown");
			CHECK(!r2->hasSwapReturnedAtNs);
			CHECK(r2->completedAtNs > 0);
		}
		CHECK(!ex.pollReceipt().has_value());
		{
			const ExchangeStats s = ex.stats();
			CHECK(s.swapped == 1 && s.cancelled == 1 && s.failed == 0);
			CHECK(s.collected == 2 && s.outstanding == 0);
			CHECK(s.published == 2);
		}
		{
			std::lock_guard<std::mutex> lock(seenMutex);
			CHECK(executed.size() == 1 && executed[0] == 1); // frame 2 never ran
		}

		// Control messages queued before stop are still drained after join.
		const std::optional<ControlMessage> c1 = ex.pollControl();
		CHECK(c1.has_value());
		if (c1) CHECK(c1->kind == ControlMessage::Kind::Retire && c1->id == 7 && c1->detail == "retire-7");
		const std::optional<ControlMessage> c2 = ex.pollControl();
		CHECK(c2.has_value());
		if (c2) CHECK(c2->kind == ControlMessage::Kind::Notice && c2->id == 8 && c2->detail == "notice-8");
		CHECK(!ex.pollControl().has_value());
		CHECK(ex.stats().controlPosted == 2 && ex.stats().controlPolled == 2 && ex.stats().controlRejected == 0);
		{
			const QueueResult q = ex.beginSceneEpoch(9, "too-late");
			CHECK(!q.ok && q.code == QueueCode::Closing);
		}
		{
			const ExchangeResult<Lease> late = ex.acquire(deadlineAfterMs(50));
			CHECK(!late.ok && late.code == QueueCode::Closing);
		}
		CHECK(ex.stats().timeouts == 0);
	}

	// ---- threaded mode: consumer throws; queued ticket cancelled ----

	void testThreadedConsumerThrow()
	{
		beginTest("threaded/consumer-throw");
		Gate gate;
		std::mutex seenMutex;
		std::vector<Id> executed;
		std::atomic<int> calls{ 0 };

		ExchangeConfig config;
		config.mode = ExchangeMode::Threaded;
		FrameExchange ex(config, [&](const FramePacket&, const Ticket& ticket, std::stop_token) -> ConsumerResult
		{
			++calls;
			{
				std::lock_guard<std::mutex> lock(seenMutex);
				executed.push_back(ticket.frameId);
			}
			if (ticket.frameId == 1)
			{
				gate.signalStarted();
				gate.waitOpen();
				throw std::runtime_error("boom-threaded");
			}
			return swappedSimple(ticket.frameId);
		});

		ExchangeResult<Lease> a1 = ex.tryAcquire();
		CHECK(a1.ok);
		const Ticket t1 = a1.value.ticket();
		CHECK(ex.publish(std::move(a1.value), makePacket(t1, 201)).ok);
		const bool started = gate.waitStarted(5000);
		CHECK(started);

		ExchangeResult<Lease> a2 = ex.tryAcquire();
		CHECK(a2.ok);
		const Ticket t2 = a2.value.ticket();
		CHECK(t2.frameId == 2);
		CHECK(ex.publish(std::move(a2.value), makePacket(t2, 202)).ok);
		CHECK(ex.stats().receipts == 0 && ex.stats().published == 2 && ex.stats().outstanding == 2);

		gate.release();
		// Both the Failed (throwing) frame and the Cancelled queued frame are
		// produced under one lock; closing/stopReason are set in the same step.
		CHECK(waitFor([&] { return ex.stats().receipts >= 2; }));
		CHECK(ex.closing());
		CHECK(ex.stopReason() == StopReason::ConsumerFailure);
		{
			const ExchangeStats s = ex.stats();
			CHECK(s.failed == 1 && s.cancelled == 1 && s.swapped == 0 && s.skippedSurface == 0 && s.captured == 0);
			CHECK(s.receipts == 2 && s.published == 2 && s.outstanding == 2 && s.collected == 0);
		}
		CHECK(ex.join().ok);
		CHECK(ex.join().ok);

		const ExchangeResult<Lease> closed = ex.tryAcquire();
		CHECK(!closed.ok && closed.code == QueueCode::Closing);
		CHECK(closed.detail.find("consumer-failure") != std::string::npos);
		const ExchangeResult<Lease> closedTimed = ex.acquire(deadlineAfterMs(50));
		CHECK(!closedTimed.ok && closedTimed.code == QueueCode::Closing);
		CHECK(ex.stats().timeouts == 0);
		CHECK((ex.postControl(ControlMessage{ ControlMessage::Kind::Notice, 1, "x" }).code == QueueCode::Closing));
		{
			const QueueResult q = ex.beginSceneEpoch(5, "too-late");
			CHECK(!q.ok && q.code == QueueCode::Closing);
		}

		std::optional<FrameReceipt> r1 = ex.pollReceipt();
		CHECK(r1.has_value());
		if (r1)
		{
			CHECK(r1->ticket == t1);
			CHECK(r1->end == FrameEnd::Failed);
			CHECK(r1->statusOk == false);
			CHECK(r1->status == "consumer-exception: boom-threaded");
			CHECK(!r1->hasSwapReturnedAtNs);
			CHECK(r1->completedAtNs > 0);
		}
		std::optional<FrameReceipt> r2 = ex.pollReceipt();
		CHECK(r2.has_value());
		if (r2)
		{
			CHECK(r2->ticket == t2);
			CHECK(r2->end == FrameEnd::Cancelled);
			CHECK(r2->statusOk == false);
			CHECK(r2->status == "consumer-failure");
			CHECK(!r2->hasSwapReturnedAtNs);
		}
		CHECK(!ex.pollReceipt().has_value());
		{
			const ExchangeStats s = ex.stats();
			CHECK(s.collected == 2 && s.outstanding == 0);
			CHECK(s.failed == 1 && s.cancelled == 1 && s.swapped == 0);
		}
		CHECK(calls.load() == 1);
		{
			std::lock_guard<std::mutex> lock(seenMutex);
			CHECK(executed.size() == 1 && executed[0] == 1); // frame 2 never ran
		}
	}

	// ---- single mode: consumer exceptions and their stop state ----

	void testSingleModeConsumerThrow()
	{
		ExchangeConfig config;
		config.mode = ExchangeMode::Single;

		beginTest("single/consumer-throw");
		{
			FrameExchange ex(config, [](const FramePacket&, const Ticket&, std::stop_token) -> ConsumerResult
			{
				throw std::runtime_error("boom-single");
			});
			ExchangeResult<Lease> a = ex.tryAcquire();
			CHECK(a.ok);
			const Ticket t = a.value.ticket();
			const ExchangeResult<Ticket> pub = ex.publish(std::move(a.value), makePacket(t, 1));
			CHECK(pub.ok && pub.value == t); // after the accept point publish still reports success
			CHECK(ex.closing());
			CHECK(ex.stopReason() == StopReason::ConsumerFailure);
			const std::optional<FrameReceipt> r = ex.pollReceipt();
			CHECK(r.has_value());
			if (r)
			{
				CHECK(r->ticket == t);
				CHECK(r->end == FrameEnd::Failed);
				CHECK(r->statusOk == false);
				CHECK(r->status == "consumer-exception: boom-single");
				CHECK(!r->hasSwapReturnedAtNs);
				CHECK(r->completedAtNs > 0);
			}
			const ExchangeStats s = ex.stats();
			CHECK(s.failed == 1 && s.receipts == 1 && s.published == 1 && s.acquired == 1);
			// The failed receipt was collected by pollReceipt() above: one
			// collected receipt, nothing outstanding, nothing cancelled.
			CHECK(s.abandoned == 0 && s.swapped == 0 && s.cancelled == 0 && s.collected == 1 && s.outstanding == 0);

			const ExchangeResult<Lease> closed = ex.tryAcquire();
			CHECK(!closed.ok && closed.code == QueueCode::Closing);
			CHECK(closed.detail.find("consumer-failure") != std::string::npos);
			const ExchangeResult<Lease> closedTimed = ex.acquire(std::chrono::steady_clock::now() - std::chrono::milliseconds(1));
			CHECK(!closedTimed.ok && closedTimed.code == QueueCode::Closing);
			CHECK(ex.stats().timeouts == 0); // stop/cancel wins over timeout
			{
				const QueueResult q = ex.beginSceneEpoch(2, "too-late");
				CHECK(!q.ok && q.code == QueueCode::Closing);
			}
			{
				const QueueResult q = ex.beginSurfaceEpoch(2, "too-late");
				CHECK(!q.ok && q.code == QueueCode::Closing);
			}
			CHECK(ex.postControl(ControlMessage{}).code == QueueCode::Closing);
			CHECK(ex.join().ok);
			CHECK(ex.closing() && ex.stopReason() == StopReason::ConsumerFailure);
			CHECK(ex.stats().collected == 1); // the failed receipt was collected above
			const std::optional<FrameReceipt> r2 = ex.pollReceipt();
			CHECK(!r2.has_value()); // no second receipt for the stopped exchange
			CHECK(ex.stats().collected == 1 && ex.stats().outstanding == 0);
		}

		beginTest("single/non-std-throw");
		{
			FrameExchange ex(config, [](const FramePacket&, const Ticket&, std::stop_token) -> ConsumerResult
			{
				throw 42;
			});
			ExchangeResult<Lease> a = ex.tryAcquire();
			CHECK(a.ok);
			const Ticket t = a.value.ticket();
			CHECK(ex.publish(std::move(a.value), makePacket(t, 2)).ok);
			const std::optional<FrameReceipt> r = ex.pollReceipt();
			CHECK(r.has_value());
			if (r)
			{
				CHECK(r->end == FrameEnd::Failed);
				CHECK(r->statusOk == false);
				CHECK(r->status == "consumer-exception: unknown");
				CHECK(!r->hasSwapReturnedAtNs);
			}
			CHECK(ex.stopReason() == StopReason::ConsumerFailure);
			CHECK(ex.stats().failed == 1);
		}

		beginTest("single/throw-on-later-frame");
		{
			FrameExchange ex(config, [](const FramePacket&, const Ticket& ticket, std::stop_token) -> ConsumerResult
			{
				if (ticket.frameId == 2) throw std::runtime_error("second");
				return swappedSimple(ticket.frameId);
			});
			ExchangeResult<Lease> c1 = ex.tryAcquire();
			CHECK(c1.ok);
			const Ticket tc1 = c1.value.ticket();
			CHECK(ex.publish(std::move(c1.value), makePacket(tc1, 3)).ok);
			CHECK(!ex.closing());
			ExchangeResult<Lease> c2 = ex.tryAcquire();
			CHECK(c2.ok && c2.value.slot() == 1 && c2.value.slotVersion() == 1);
			const Ticket tc2 = c2.value.ticket();
			CHECK(tc2.frameId == 2 && tc2.publicationSeq == 1);
			CHECK(ex.publish(std::move(c2.value), makePacket(tc2, 4)).ok);
			CHECK(ex.closing() && ex.stopReason() == StopReason::ConsumerFailure);
			const std::optional<FrameReceipt> rc1 = ex.pollReceipt();
			CHECK(rc1.has_value() && rc1->ticket == tc1 && rc1->end == FrameEnd::Swapped && rc1->statusOk);
			const std::optional<FrameReceipt> rc2 = ex.pollReceipt();
			CHECK(rc2.has_value());
			if (rc2)
			{
				CHECK(rc2->ticket == tc2);
				CHECK(rc2->end == FrameEnd::Failed);
				CHECK(rc2->status == "consumer-exception: second");
				CHECK(!rc2->statusOk && !rc2->hasSwapReturnedAtNs);
			}
			CHECK(!ex.pollReceipt().has_value());
			CHECK(ex.stats().failed == 1 && ex.stats().swapped == 1 && ex.stats().receipts == 2);
			CHECK(ex.join().ok);
		}
	}

	// ---- control channel ----

	void testControlChannel()
	{
		beginTest("control/saturation and owner failure");
		{
			ExchangeConfig limits;
			limits.controlCapacity = 64;
			FrameExchange bounded(limits, [](const FramePacket&, const Ticket&, std::stop_token) { return swappedSimple(1); });
			for (unsigned n = 1; n < 32; ++n)
				CHECK(bounded.postControl({ ControlMessage::Kind::Notice, n, "" }).ok);
			CHECK(bounded.postControl({ ControlMessage::Kind::Resize, 32, "1x1" }).ok);
			CHECK(bounded.postControl({ ControlMessage::Kind::Resize, 33, "2x2" }).ok);
			CHECK(bounded.postControl({ ControlMessage::Kind::Release, 34, "" }).code == QueueCode::ControlFull);
			bounded.requestStop();
			CHECK(bounded.join().ok);
			for (unsigned n = 1; n < 32; ++n)
			{
				auto item = bounded.pollControl();
				CHECK(item && item->id == n);
			}
			auto item = bounded.pollControl();
			CHECK(item && item->id == 33 && item->detail == "2x2");
			CHECK(!bounded.pollControl());
		}
		{
			FrameExchange broken({}, [](const FramePacket&, const Ticket&, std::stop_token) { return swappedSimple(1); });
			CHECK(!broken.serviceOwner([](void*) { throw 42; }, nullptr));
			CHECK(broken.failed() && broken.closing());
			CHECK(broken.stopReason() == StopReason::ConsumerFailure && !broken.failureDetail().empty());
			broken.join();
		}
		{
			ConsumerLifecycle lifecycle;
			lifecycle.threadExit = [] { throw 23; };
			FrameExchange dying({}, {}, std::move(lifecycle));
			dying.requestStop();
			dying.join();
			CHECK(dying.failed() && dying.failureDetail() == "owner exit threw");
		}
		beginTest("control/channel");
		ExchangeConfig config;
		config.mode = ExchangeMode::Single;
		config.controlCapacity = 4;
		FrameExchange ex(config, [](const FramePacket&, const Ticket&, std::stop_token) -> ConsumerResult { return swappedSimple(1); });
		auto post = [&](ControlMessage::Kind kind, std::uint64_t id, const char* detail) -> QueueResult
		{
			return ex.postControl(ControlMessage{ kind, id, detail });
		};

		CHECK(post(ControlMessage::Kind::Retire, 1, "retire-1").ok);
		CHECK(post(ControlMessage::Kind::Release, 2, "release-2").ok);
		CHECK(post(ControlMessage::Kind::Notice, 3, "notice-3").ok);
		CHECK(post(ControlMessage::Kind::Retire, 4, "retire-4").ok);
		{
			const ExchangeStats s = ex.stats();
			CHECK(s.controlPosted == 4 && s.controlRejected == 0 && s.controlPolled == 0);
		}
		const QueueResult full = post(ControlMessage::Kind::Notice, 5, "overflow");
		CHECK(!full.ok && full.code == QueueCode::ControlFull);
		{
			const ExchangeStats s = ex.stats();
			CHECK(s.controlPosted == 4 && s.controlRejected == 1 && s.controlPolled == 0);
		}

		struct Want
		{
			ControlMessage::Kind kind;
			std::uint64_t id;
			const char* detail;
		};
		const Want want[] = {
			{ ControlMessage::Kind::Retire, 1, "retire-1" },
			{ ControlMessage::Kind::Release, 2, "release-2" },
			{ ControlMessage::Kind::Notice, 3, "notice-3" },
			{ ControlMessage::Kind::Retire, 4, "retire-4" },
		};
		for (const Want& w : want)
		{
			const std::optional<ControlMessage> m = ex.pollControl();
			CHECK(m.has_value());
			if (m) CHECK(m->kind == w.kind && m->id == w.id && m->detail == w.detail);
		}
		CHECK(!ex.pollControl().has_value());
		CHECK(ex.stats().controlPolled == 4 && ex.stats().controlPosted == 4);

		// Capacity is reusable after draining.
		CHECK(post(ControlMessage::Kind::Notice, 6, "notice-6").ok);
		CHECK(post(ControlMessage::Kind::Retire, 7, "retire-7").ok);
		CHECK(ex.stats().controlPosted == 6);
		// Stop: new posts are rejected but already queued messages stay pollable.
		ex.requestStop(StopReason::Shutdown);
		const QueueResult late = post(ControlMessage::Kind::Notice, 8, "late");
		CHECK(!late.ok && late.code == QueueCode::Closing);
		{
			const ExchangeStats s = ex.stats();
			CHECK(s.controlPosted == 6 && s.controlRejected == 1 && s.controlPolled == 4);
		}
		const std::optional<ControlMessage> m6 = ex.pollControl();
		CHECK(m6.has_value() && m6->id == 6 && m6->detail == "notice-6");
		const std::optional<ControlMessage> m7 = ex.pollControl();
		CHECK(m7.has_value() && m7->id == 7 && m7->detail == "retire-7");
		CHECK(!ex.pollControl().has_value());
		CHECK(ex.join().ok);
		CHECK(ex.stats().controlPolled == 6);
		const QueueResult afterJoin = post(ControlMessage::Kind::Notice, 9, "after-join");
		CHECK(!afterJoin.ok && afterJoin.code == QueueCode::Closing);
		CHECK(ex.stats().controlPosted == 6 && ex.stats().controlRejected == 1);

		// Capacity 0: every post is ControlFull and counted as rejected.
		ExchangeConfig zero;
		zero.mode = ExchangeMode::Single;
		zero.controlCapacity = 0;
		FrameExchange exZero(zero, [](const FramePacket&, const Ticket&, std::stop_token) -> ConsumerResult { return swappedSimple(1); });
		const QueueResult z = exZero.postControl(ControlMessage{});
		CHECK(!z.ok && z.code == QueueCode::ControlFull);
		CHECK(exZero.stats().controlRejected == 1 && exZero.stats().controlPosted == 0);
		CHECK(!exZero.pollControl().has_value());
	}

	// ---- drainThrough ----

	void testDrainThroughSingle()
	{
		beginTest("drain/single");
		ExchangeConfig config;
		config.mode = ExchangeMode::Single;
		FrameExchange ex(config, [](const FramePacket&, const Ticket& ticket, std::stop_token) -> ConsumerResult { return swappedSimple(ticket.frameId); });

		// Two accepted, uncollected tickets: draining the newer one collects both in order.
		ExchangeResult<Lease> a1 = ex.tryAcquire();
		CHECK(a1.ok);
		const Ticket t1 = a1.value.ticket();
		CHECK(ex.publish(std::move(a1.value), makePacket(t1, 1)).ok);
		ExchangeResult<Lease> a2 = ex.tryAcquire();
		CHECK(a2.ok);
		const Ticket t2 = a2.value.ticket();
		CHECK(ex.publish(std::move(a2.value), makePacket(t2, 2)).ok);
		CHECK(ex.stats().outstanding == 2 && ex.stats().collected == 0);

		const QueueResult drained = ex.drainThrough(t2, deadlineAfterMs(2000));
		CHECK(drained.ok);
		CHECK(drained.detail.find("drained through frame 2") != std::string::npos);
		const std::vector<FrameReceipt> bag = ex.takeCollected();
		CHECK(bag.size() == 2);
		if (bag.size() == 2)
		{
			CHECK(bag[0].ticket == t1 && bag[1].ticket == t2);
			CHECK(bag[0].end == FrameEnd::Swapped && bag[1].end == FrameEnd::Swapped);
		}
		CHECK(ex.stats().collected == 2 && ex.stats().outstanding == 0);
		CHECK(!ex.pollReceipt().has_value());
		CHECK(ex.takeCollected().empty());

		// Repeating the drain with the last collected ticket is allowed and idempotent.
		const QueueResult again = ex.drainThrough(t2, deadlineAfterMs(2000));
		CHECK(again.ok);
		CHECK(ex.takeCollected().empty());
		CHECK(ex.stats().collected == 2);

		// The older ticket is archived and is no longer "last collected".
		const QueueResult older = ex.drainThrough(t1, deadlineAfterMs(2000));
		CHECK(!older.ok && older.code == QueueCode::Invalid);

		// Unknown / future / inferred tickets are rejected immediately: no wait,
		// no inference from frameId +/- 1.
		const auto start = std::chrono::steady_clock::now();
		Ticket unknown{};
		unknown.frameId = 999;
		unknown.sceneEpoch = config.sceneEpoch;
		unknown.surfaceEpoch = config.surfaceEpoch;
		unknown.publicationSeq = 5;
		const QueueResult rUnknown = ex.drainThrough(unknown, deadlineAfterMs(2000));
		Ticket inferred = t2;
		inferred.frameId = t2.frameId + 1;
		inferred.publicationSeq = t2.publicationSeq + 1;
		const QueueResult rInferred = ex.drainThrough(inferred, deadlineAfterMs(2000));
		Ticket wrongSeq = t2;
		wrongSeq.publicationSeq += 100;
		const QueueResult rWrongSeq = ex.drainThrough(wrongSeq, deadlineAfterMs(2000));
		Ticket wrongEpoch = t2;
		wrongEpoch.sceneEpoch += 100;
		const QueueResult rWrongEpoch = ex.drainThrough(wrongEpoch, deadlineAfterMs(2000));
		Ticket wrongFrame = t2;
		wrongFrame.frameId += 100;
		const QueueResult rWrongFrame = ex.drainThrough(wrongFrame, deadlineAfterMs(2000));
		const auto elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count();
		CHECK(!rUnknown.ok && rUnknown.code == QueueCode::Invalid);
		CHECK(!rInferred.ok && rInferred.code == QueueCode::Invalid);
		CHECK(!rWrongSeq.ok && rWrongSeq.code == QueueCode::Invalid);
		CHECK(!rWrongEpoch.ok && rWrongEpoch.code == QueueCode::Invalid);
		CHECK(!rWrongFrame.ok && rWrongFrame.code == QueueCode::Invalid);
		CHECK(elapsedMs < 1000); // rejected immediately with a far deadline
		CHECK(ex.stats().timeouts == 0); // Invalid, not Timeout
		CHECK(ex.takeCollected().empty());
		CHECK(ex.join().ok);
	}

	void testDrainThroughThreaded()
	{
		ExchangeConfig config;
		config.mode = ExchangeMode::Threaded;

		// (a) drainThrough waits only for the accepted ticket: a later queued
		// frame is neither executed nor collected.
		beginTest("drain/stops-at-accepted-ticket");
		{
			Gate gate;
			std::mutex seenMutex;
			std::vector<Id> executed;
			FrameExchange ex(config, [&](const FramePacket&, const Ticket& ticket, std::stop_token) -> ConsumerResult
			{
				{
					std::lock_guard<std::mutex> lock(seenMutex);
					executed.push_back(ticket.frameId);
				}
				if (ticket.frameId == 1)
				{
					gate.signalStarted();
					gate.waitOpen();
				}
				return swappedSimple(ticket.frameId);
			});
			ExchangeResult<Lease> a1 = ex.tryAcquire();
			CHECK(a1.ok);
			const Ticket t1 = a1.value.ticket();
			CHECK(ex.publish(std::move(a1.value), makePacket(t1, 11)).ok);
			const bool started = gate.waitStarted(5000);
			CHECK(started);
			ExchangeResult<Lease> a2 = ex.tryAcquire();
			CHECK(a2.ok);
			const Ticket t2 = a2.value.ticket();
			CHECK(ex.publish(std::move(a2.value), makePacket(t2, 12)).ok);
			CHECK(ex.stats().receipts == 0);

			// While frame 1 is blocked, draining through it times out: frame 2
			// is neither waited for nor executed as a side effect of the drain.
			const QueueResult shortWait = ex.drainThrough(t1, deadlineAfterMs(80));
			CHECK(!shortWait.ok && shortWait.code == QueueCode::Timeout);
			CHECK(shortWait.detail.find("drain deadline reached before frame 1") != std::string::npos);
			CHECK(ex.stats().timeouts == 1 && ex.stats().collected == 0 && ex.stats().outstanding == 2);
			CHECK(ex.takeCollected().empty());
			{
				std::lock_guard<std::mutex> lock(seenMutex);
				CHECK(executed.size() == 1);
			}

			gate.release();
			const QueueResult drained = ex.drainThrough(t1, deadlineAfterMs(5000));
			CHECK(drained.ok);
			const std::vector<FrameReceipt> bag = ex.takeCollected();
			CHECK(bag.size() == 1);
			if (bag.size() == 1)
			{
				CHECK(bag[0].ticket == t1 && bag[0].end == FrameEnd::Swapped);
			}
			CHECK(ex.stats().collected == 1 && ex.stats().outstanding == 1);
			// Draining frame 1 never collects frame 2. Frame 2 may already have
			// completed on the consumer thread (so pollReceipt() is not
			// guaranteed empty here); stats.collected == 1 and the bag above
			// prove it is still uncollected.

			const QueueResult drain2 = ex.drainThrough(t2, deadlineAfterMs(5000));
			CHECK(drain2.ok);
			const std::vector<FrameReceipt> bag2 = ex.takeCollected();
			CHECK(bag2.size() == 1);
			if (bag2.size() == 1)
			{
				CHECK(bag2[0].ticket == t2 && bag2[0].end == FrameEnd::Swapped);
			}
			CHECK(ex.stats().collected == 2 && ex.stats().outstanding == 0);
			CHECK(ex.join().ok);
		}

		// (b) Timeout after collecting the earlier receipt: earlier work is
		// collected, the unfinished target stays in place and can be drained later.
		beginTest("drain/timeout-keeps-unfinished");
		{
			Gate gate;
			std::mutex seenMutex;
			std::vector<Id> executed;
			FrameExchange ex(config, [&](const FramePacket&, const Ticket& ticket, std::stop_token) -> ConsumerResult
			{
				{
					std::lock_guard<std::mutex> lock(seenMutex);
					executed.push_back(ticket.frameId);
				}
				if (ticket.frameId == 2)
				{
					gate.signalStarted();
					gate.waitOpen();
				}
				return swappedSimple(ticket.frameId);
			});
			ExchangeResult<Lease> a1 = ex.tryAcquire();
			CHECK(a1.ok);
			const Ticket t1 = a1.value.ticket();
			CHECK(ex.publish(std::move(a1.value), makePacket(t1, 21)).ok);
			CHECK(waitFor([&] { return ex.stats().receipts >= 1; })); // frame 1 is terminal but uncollected
			ExchangeResult<Lease> a2 = ex.tryAcquire();
			CHECK(a2.ok);
			const Ticket t2 = a2.value.ticket();
			CHECK(ex.publish(std::move(a2.value), makePacket(t2, 22)).ok);
			const bool started = gate.waitStarted(5000);
			CHECK(started);
			CHECK(ex.stats().published == 2 && ex.stats().receipts == 1 && ex.stats().collected == 0 && ex.stats().outstanding == 2);

			const QueueResult timedOut = ex.drainThrough(t2, deadlineAfterMs(80));
			CHECK(!timedOut.ok && timedOut.code == QueueCode::Timeout);
			CHECK(ex.stats().timeouts == 1);
			// The earlier receipt was collected on the way; only the unfinished
			// target (frame 2) remains outstanding.
			const std::vector<FrameReceipt> bag = ex.takeCollected();
			CHECK(bag.size() == 1);
			if (bag.size() == 1)
			{
				CHECK(bag[0].ticket == t1 && bag[0].end == FrameEnd::Swapped);
			}
			CHECK(ex.stats().collected == 1 && ex.stats().outstanding == 1 && ex.stats().receipts == 1);
			CHECK(!ex.pollReceipt().has_value());

			gate.release();
			const QueueResult drained = ex.drainThrough(t2, deadlineAfterMs(5000));
			CHECK(drained.ok);
			const std::vector<FrameReceipt> bag2 = ex.takeCollected();
			CHECK(bag2.size() == 1);
			if (bag2.size() == 1)
			{
				CHECK(bag2[0].ticket == t2 && bag2[0].end == FrameEnd::Swapped);
			}
			CHECK(ex.stats().collected == 2 && ex.stats().outstanding == 0 && ex.stats().receipts == 2);
			CHECK(ex.join().ok);
		}

		// (c) A queued ticket cancelled by an epoch change can still be drained.
		beginTest("drain/cancelled-ticket");
		{
			Gate gate;
			FrameExchange ex(config, [&](const FramePacket&, const Ticket& ticket, std::stop_token) -> ConsumerResult
			{
				if (ticket.frameId == 1)
				{
					gate.signalStarted();
					gate.waitOpen();
				}
				return swappedSimple(ticket.frameId);
			});
			ExchangeResult<Lease> a1 = ex.tryAcquire();
			CHECK(a1.ok);
			const Ticket t1 = a1.value.ticket();
			CHECK(ex.publish(std::move(a1.value), makePacket(t1, 31)).ok);
			const bool started = gate.waitStarted(5000);
			CHECK(started);
			ExchangeResult<Lease> a2 = ex.tryAcquire();
			CHECK(a2.ok);
			const Ticket t2 = a2.value.ticket();
			CHECK(ex.publish(std::move(a2.value), makePacket(t2, 32)).ok);
			CHECK(ex.beginSceneEpoch(2, "scene-replace").ok);
			CHECK(ex.stats().cancelled == 1 && ex.stats().receipts == 1);
			gate.release();
			const QueueResult drained = ex.drainThrough(t2, deadlineAfterMs(5000));
			CHECK(drained.ok);
			const std::vector<FrameReceipt> bag = ex.takeCollected();
			CHECK(bag.size() == 2);
			if (bag.size() == 2)
			{
				CHECK(bag[0].ticket == t1 && bag[0].end == FrameEnd::Swapped && bag[0].statusOk);
				CHECK(bag[1].ticket == t2 && bag[1].end == FrameEnd::Cancelled && bag[1].status == "scene-replace");
			}
			CHECK(ex.stats().collected == 2 && ex.stats().outstanding == 0);
			CHECK(ex.join().ok);
		}
	}

	// ---- acquire waiting: stop wake, abandon wake, pollReceipt wake observation ----

	void testAcquireBlockingWakes()
	{
		ExchangeConfig config;
		config.mode = ExchangeMode::Single;
		auto okConsumer = [](const FramePacket&, const Ticket&, std::stop_token) -> ConsumerResult { return swappedSimple(1); };

		// (a) requestStop wakes a blocked acquire with Closing.
		beginTest("acquire/blocked-stop");
		{
			FrameExchange ex(config, okConsumer);
			ExchangeResult<Lease> a1 = ex.tryAcquire();
			CHECK(a1.ok);
			const Ticket t1 = a1.value.ticket();
			CHECK(ex.publish(std::move(a1.value), makePacket(t1, 1)).ok);
			ExchangeResult<Lease> a2 = ex.tryAcquire();
			CHECK(a2.ok);
			const Ticket t2 = a2.value.ticket();
			CHECK(ex.publish(std::move(a2.value), makePacket(t2, 2)).ok);
			CHECK(ex.tryAcquire().code == QueueCode::Busy); // both slots Completed, uncollected

			std::atomic<bool> ready{ false };
			ExchangeResult<Lease> result;
			std::thread waiter([&]
			{
				ready.store(true);
				result = ex.acquire(deadlineAfterMs(5000));
			});
			CHECK(waitFor([&] { return ready.load(); }));
			// Let the waiter park in the condition variable; the outcome
			// (Closing) is identical if the stop lands just before it waits.
			std::this_thread::sleep_for(std::chrono::milliseconds(30));
			ex.requestStop(StopReason::Shutdown);
			waiter.join();
			CHECK(!result.ok && result.code == QueueCode::Closing);
			CHECK(result.detail.find("stop requested: shutdown") != std::string::npos);
			CHECK(ex.stats().stopRequests == 1 && ex.stats().timeouts == 0);
		}

		// (b) Abandoning a Building lease wakes a blocked acquire with the freed slot.
		beginTest("acquire/blocked-abandon-wake");
		{
			FrameExchange ex(config, okConsumer);
			ExchangeResult<Lease> a1 = ex.tryAcquire();
			CHECK(a1.ok);
			const Ticket t1 = a1.value.ticket();
			CHECK(ex.publish(std::move(a1.value), makePacket(t1, 1)).ok); // slot 0 Completed, uncollected
			ExchangeResult<Lease> a2 = ex.tryAcquire();                  // slot 1 Building
			CHECK(a2.ok);
			CHECK(a2.value.slot() == 1 && a2.value.slotVersion() == 1);

			std::atomic<bool> ready{ false };
			ExchangeResult<Lease> result;
			std::thread waiter([&]
			{
				ready.store(true);
				result = ex.acquire(deadlineAfterMs(5000));
			});
			CHECK(waitFor([&] { return ready.load(); }));
			std::this_thread::sleep_for(std::chrono::milliseconds(30));
			ex.abandon(std::move(a2.value)); // frees slot 1 and notifies waiters
			waiter.join();
			CHECK(result.ok);
			if (result.ok)
			{
				CHECK(result.value.valid());
				CHECK(result.value.slot() == 1 && result.value.slotVersion() == 2);
				CHECK(result.value.ticket().frameId == 3 && result.value.ticket().publicationSeq == 1);
				const Ticket t3 = result.value.ticket();
				CHECK(ex.publish(std::move(result.value), makePacket(t3, 3)).ok);
				const std::optional<FrameReceipt> first = ex.pollReceipt();
				CHECK(first.has_value() && first->ticket == t1);
				const std::optional<FrameReceipt> second = ex.pollReceipt();
				CHECK(second.has_value() && second->ticket == t3 && second->end == FrameEnd::Swapped);
			}
			CHECK(ex.stats().abandoned == 1 && ex.stats().timeouts == 0);
		}

		// (c) A slot freed by pollReceipt() wakes a waiter blocked in acquire():
		// collecting notifies waiters, so the waiter takes slot 0 with the next
		// slotVersion well before its 700 ms deadline.
		beginTest("acquire/pollReceipt-wake");
		{
			FrameExchange ex(config, okConsumer);
			ExchangeResult<Lease> a1 = ex.tryAcquire();
			CHECK(a1.ok);
			const Ticket t1 = a1.value.ticket();
			CHECK(ex.publish(std::move(a1.value), makePacket(t1, 1)).ok);
			ExchangeResult<Lease> a2 = ex.tryAcquire();
			CHECK(a2.ok);
			const Ticket t2 = a2.value.ticket();
			CHECK(ex.publish(std::move(a2.value), makePacket(t2, 2)).ok);

			std::atomic<bool> ready{ false };
			ExchangeResult<Lease> result;
			std::thread waiter([&]
			{
				ready.store(true);
				result = ex.acquire(deadlineAfterMs(700));
			});
			CHECK(waitFor([&] { return ready.load(); }));
			std::this_thread::sleep_for(std::chrono::milliseconds(120)); // let the waiter park
			const std::optional<FrameReceipt> freed = ex.pollReceipt();      // frees slot 0 and notifies
			CHECK(freed.has_value() && freed->ticket == t1);
			waiter.join();
			// pollReceipt() wakes acquire(): the waiter takes slot 0 (version 2)
			// for frame 3 well before its 700 ms deadline; no timeout is counted.
			CHECK(result.ok);
			CHECK(result.value.valid());
			if (result.ok)
			{
				CHECK(result.value.slot() == 0 && result.value.slotVersion() == 2);
				CHECK(result.value.ticket().frameId == 3 && result.value.ticket().publicationSeq == 2);
				ex.abandon(std::move(result.value));
			}
			CHECK(ex.stats().timeouts == 0 && ex.stats().abandoned == 1);
			// The freed and re-abandoned slot is available to the next acquire.
			ExchangeResult<Lease> b = ex.tryAcquire();
			CHECK(b.ok && b.value.slot() == 0 && b.value.slotVersion() == 3 && b.value.ticket().frameId == 4);
			ex.abandon(std::move(b.value));
			CHECK(ex.join().ok);
		}
	}
	void testStatsAccountingClean()
	{
		beginTest("stats/accounting-clean");
		ExchangeConfig config;
		config.mode = ExchangeMode::Single;
		FrameExchange ex(config, [](const FramePacket&, const Ticket& ticket, std::stop_token) -> ConsumerResult
		{
			if (ticket.frameId == 2) return swappedSimple(2);
			if (ticket.frameId == 3)
			{
				ConsumerResult r;
				r.end = FrameEnd::Captured;
				r.statusOk = true;
				r.status = "captured";
				return r;
			}
			return swappedSimple(ticket.frameId);
		});

		// 1) acquire/abandon frame 1
		ExchangeResult<Lease> a1 = ex.tryAcquire();
		CHECK(a1.ok);
		CHECK(a1.value.ticket().frameId == 1);
		ex.abandon(std::move(a1.value));

		// 2) frames 2 and 3 published (slots 0 and 1), completed inline, uncollected
		ExchangeResult<Lease> a2 = ex.tryAcquire();
		CHECK(a2.ok);
		const Ticket t2 = a2.value.ticket();
		CHECK(t2.frameId == 2 && t2.publicationSeq == 0);
		CHECK(ex.publish(std::move(a2.value), makePacket(t2, 22)).ok);
		ExchangeResult<Lease> a3 = ex.tryAcquire();
		CHECK(a3.ok);
		const Ticket t3 = a3.value.ticket();
		CHECK(t3.frameId == 3 && t3.publicationSeq == 1);
		CHECK(ex.publish(std::move(a3.value), makePacket(t3, 23)).ok);

		// 3) both slots occupied: Busy + Timeout
		CHECK(ex.tryAcquire().code == QueueCode::Busy);
		CHECK(ex.acquire(std::chrono::steady_clock::now() - std::chrono::milliseconds(1)).code == QueueCode::Timeout);
		// 4) forged stale lease against completed slot 0 (version 1) with frame 2's ticket
		CHECK(ex.publish(ex.forgeLeaseForTest(0, 1, t2), makePacket(t2, 24)).code == QueueCode::StaleLease);
		// 5) collect frame 2 and frame 3
		const std::optional<FrameReceipt> r2 = ex.pollReceipt();
		CHECK(r2.has_value() && r2->ticket == t2 && r2->end == FrameEnd::Swapped && r2->hasSwapReturnedAtNs && r2->swapReturnedAtNs == 1002);
		const std::optional<FrameReceipt> r3 = ex.pollReceipt();
		CHECK(r3.has_value() && r3->ticket == t3 && r3->end == FrameEnd::Captured);
		CHECK(!ex.pollReceipt().has_value());
		// 6) frame 4: invalid header ticket -> Invalid, slot returned (abandoned)
		ExchangeResult<Lease> a4 = ex.tryAcquire();
		CHECK(a4.ok);
		const Ticket t4 = a4.value.ticket();
		CHECK(t4.frameId == 4);
		Ticket mismatched = t4;
		mismatched.frameId += 7;
		CHECK(ex.publish(std::move(a4.value), makePacket(mismatched, 25)).code == QueueCode::Invalid);
		// 7) empty lease -> Invalid
		CHECK(ex.publish(Lease{}, makePacket(t4, 26)).code == QueueCode::Invalid);
		// 8) control: one posted and polled
		CHECK((ex.postControl(ControlMessage{ ControlMessage::Kind::Notice, 1, "n1" }).ok));
		const std::optional<ControlMessage> cm = ex.pollControl();
		CHECK(cm.has_value() && cm->id == 1 && cm->detail == "n1");
		CHECK(!ex.pollControl().has_value());
		// 9) stop
		ex.requestStop(StopReason::SurfaceLost);
		CHECK(ex.closing() && ex.stopReason() == StopReason::SurfaceLost);
		CHECK(ex.tryAcquire().code == QueueCode::Closing);
		CHECK(ex.join().ok);

		const ExchangeStats s = ex.stats();
		CHECK(s.acquired == 4);
		CHECK(s.abandoned == 2);       // explicit abandon of frame 1 + header mismatch return of frame 4
		CHECK(s.published == 2);
		CHECK(s.receipts == 2);
		CHECK(s.collected == 2);
		CHECK(s.swapped == 1);
		CHECK(s.captured == 1);
		CHECK(s.skippedSurface == 0);
		CHECK(s.cancelled == 0);
		CHECK(s.failed == 0);
		CHECK(s.busyRejects == 1);
		CHECK(s.timeouts == 1);
		CHECK(s.stopRequests == 1);
		CHECK(s.staleLeaseRejects == 1);
		CHECK(s.invalidRejects == 2);   // mismatched header + empty lease
		CHECK(s.forgedLeaseRejects == 0); // never incremented by the implementation
		CHECK(s.controlPosted == 1 && s.controlPolled == 1 && s.controlRejected == 0);
		CHECK(s.maxOutstanding == 2);
		CHECK(s.maxQueueDepth == 2);
		CHECK(s.outstanding == 0);
	}

	// ---- watchdog ----

	std::atomic<bool> g_done{ false };

	int runAll()
	{
		testWakeAndNames();
		testStaticContract();
		testSingleRoundTrip();
		testSingleModeEndSemantics();
		testNoConsumer();
		testTwoSlotLimit();
		testLeaseMoveSemantics();
		testPublishValidationFailures();
		testStaleLeaseProtectsReacquiredSlot();
		testEpochBuildingLease();
		testEpochQueuedThreaded();
		testOwnerService();
		testThreadedBasicFifo();
		testThreadedStopWhileExecuting();
		testThreadedConsumerThrow();
		testSingleModeConsumerThrow();
		testControlChannel();
		testDrainThroughSingle();
		testDrainThroughThreaded();
		testAcquireBlockingWakes();
		testStatsAccountingClean();
		return 0;
	}
} // namespace

int main()
{
	std::thread watchdog([]
	{
		const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
		while (!g_done.load(std::memory_order_relaxed))
		{
			if (std::chrono::steady_clock::now() >= deadline)
			{
				std::fprintf(stderr, "WATCHDOG: FrameExchange test did not finish within 60 s\n");
				std::fflush(stderr);
				std::_Exit(124);
			}
			std::this_thread::sleep_for(std::chrono::milliseconds(25));
		}
	});

	runAll();

	g_done.store(true, std::memory_order_relaxed);
	watchdog.join();

	const int checks = g_checks.load();
	const int failures = g_failures.load();
	const bool passed = failures == 0;
	std::printf("FrameExchange test: checks=%d passed=%s\n", checks, passed ? "yes" : "no");
	std::fflush(stdout);
	return passed ? 0 : 1;
}
