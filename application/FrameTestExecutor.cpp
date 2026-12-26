// M7 T15-T16 verification: bounded frame exchange / queue scenarios.
//
// The fake executor drives the real FrameExchange (engine/frame/FrameExchange.h)
// with synthetic consumer callbacks. Pure CPU: no window, no GL context, no
// GLFW, no ImGui, no renderer; evidence goes to stdout as FrameQueueSubcheck /
// FrameQueueStats / FrameCheck lines (see FrameTestExecutor.h).
//
// Determinism: pacing is controlled by condition-variable gates, atomics and
// producer-side polling; sleep is never used as a completion condition. Deadline
// timeouts exist only as failure protection for waits that should never hang.

#include "FrameTestExecutor.h"

#include "../engine/frame/FrameExchange.h"
#include "../engine/frame/FramePacket.h"
#include "../engine/frame/FrameTypes.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <exception>
#include <iostream>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

namespace GL_RUNTIME
{
	namespace
	{
		using namespace GL_FRAME;
		using Clock = std::chrono::steady_clock;

		struct ScenarioOutcome
		{
			bool ok{ true };
			std::string observed;
		};

		struct Checker
		{
			std::vector<std::string> failures;

			bool operator()(bool condition, const char* tag)
			{
				if (!condition) failures.emplace_back(tag);
				return condition;
			}
			bool ok() const { return failures.empty(); }
			std::string token() const
			{
				std::string text = "failed:";
				for (std::size_t i = 0; i < failures.size() && i < 6; ++i)
				{
					if (i != 0) text += ",";
					text += failures[i];
				}
				return text;
			}
		};

		std::string sanitizeObserved(const std::string& value)
		{
			if (value.empty()) return "-";
			std::string out;
			out.reserve(value.size());
			for (const char c : value)
			{
				const unsigned char u = static_cast<unsigned char>(c);
				if (u <= 0x20 || u == 0x7F) out.push_back('_');
				else out.push_back(c);
			}
			if (out.size() > 360) out = out.substr(0, 360) + "...";
			return out;
		}

		struct QueueSubcheckLog
		{
			std::string id;
			int total{ 0 };
			int passed{ 0 };
			int failed{ 0 };

			void add(const std::string& name, bool ok, const std::string& observed)
			{
				++total;
				if (ok) ++passed;
				else ++failed;
				std::cout << "FrameQueueSubcheck id=" << id << " sub=" << name
					<< " passed=" << (ok ? "yes" : "no")
					<< " observed=" << sanitizeObserved(observed) << '\n';
			}
		};

		void emitQueueStats(const std::string& caseId, const QueueSubcheckLog& log, const std::string& extra)
		{
			std::cout << "FrameQueueStats case=" << caseId
				<< " subchecks=" << log.total << " passed=" << log.passed << " failed=" << log.failed;
			if (!extra.empty()) std::cout << ' ' << extra;
			std::cout << '\n';
		}

		void emitQueueCheck(const std::string& id, const std::string& caseName, bool passed)
		{
			std::cout << "FrameCheck id=" << id << " case=" << caseName
				<< " execution=single passed=" << (passed ? "yes" : "no") << '\n';
		}

		// ---- shared fixtures --------------------------------------------------

		// Condition-variable gate: signal() opens it forever, waitUntil() blocks
		// until opened (or until the deadline = failure protection).
		struct Gate
		{
			std::mutex mutex;
			std::condition_variable cv;
			bool open{ false };
			bool entered{ false };

			void signal()
			{
				std::lock_guard<std::mutex> lock(mutex);
				open = true;
				cv.notify_all();
			}
			void markEntered()
			{
				std::lock_guard<std::mutex> lock(mutex);
				entered = true;
				cv.notify_all();
			}
			bool waitUntil(Deadline until)
			{
				std::unique_lock<std::mutex> lock(mutex);
				return cv.wait_until(lock, until, [this] { return open; });
			}
			bool waitEnteredUntil(Deadline until)
			{
				std::unique_lock<std::mutex> lock(mutex);
				return cv.wait_until(lock, until, [this] { return entered; });
			}
		};

		FramePacket makePacket(const Ticket& ticket, std::uint64_t payload)
		{
			FramePacket packet;
			packet.header.ticket = ticket;
			packet.header.firstInput = payload;
			packet.header.lastInput = payload;
			return packet;
		}

		ConsumerResult swappedResult(const Ticket& ticket)
		{
			ConsumerResult result;
			result.end = FrameEnd::Swapped;
			result.statusOk = true;
			result.status = "swapped";
			result.hasSwapReturnedAtNs = true;
			result.swapReturnedAtNs = static_cast<Ns>(ticket.frameId);
			return result;
		}

		ConsumerResult failedResult(const std::string& why)
		{
			ConsumerResult result;
			result.end = FrameEnd::Failed;
			result.statusOk = false;
			result.status = why;
			return result;
		}

		ConsumerResult verifyPayloadConsumer(const FramePacket& packet, const Ticket& ticket, std::stop_token)
		{
			if (packet.header.firstInput != ticket.frameId || !(packet.header.ticket == ticket))
				return failedResult("payload-mismatch");
			return swappedResult(ticket);
		}

		// ---- T15/capacity -----------------------------------------------------

		ScenarioOutcome scenarioCapacity()
		{
			Checker check;
			// Single: two-slot bound; abandon and collected receipts both recycle slots.
			{
				ExchangeConfig config;
				config.mode = ExchangeMode::Single;
				config.sceneEpoch = 1;
				config.surfaceEpoch = 1;
				config.firstFrameId = 0;
				config.firstPublicationSeq = 0;
				FrameExchange exchange(config, verifyPayloadConsumer);
				ExchangeResult<Lease> first = exchange.tryAcquire();
				ExchangeResult<Lease> second = exchange.tryAcquire();
				if (check(first.ok && second.ok, "acquire-two"))
				{
					check(first.value.slot() != second.value.slot(), "distinct-slots");
					const Ticket firstTicket = first.value.ticket();
					const std::size_t firstSlot = first.value.slot();
					const std::size_t secondSlot = second.value.slot();
					const ExchangeResult<Lease> third = exchange.tryAcquire();
					check(!third.ok && third.code == QueueCode::Busy, "third-busy");
					check(exchange.stats().busyRejects == 1, "busy-rejects");
					exchange.abandon(std::move(second.value));
					check(exchange.stats().abandoned == 1, "abandon-one");
					ExchangeResult<Lease> reused = exchange.tryAcquire();
					if (check(reused.ok, "reacquire-after-abandon"))
					{
						check(reused.value.slot() == secondSlot, "reuse-freed-slot");
						const Ticket reusedTicket = reused.value.ticket();
						check(reusedTicket.frameId == 3, "frameid-after-abandon");
						const ExchangeResult<Ticket> publishedFirst = exchange.publish(std::move(first.value), makePacket(firstTicket, firstTicket.frameId));
						check(publishedFirst.ok && publishedFirst.value == firstTicket, "publish-first");
						// The inline consumer completed the slot, but its receipt is not
						// collected yet, so the slot is still occupied.
						const ExchangeResult<Lease> pending = exchange.tryAcquire();
						check(!pending.ok && pending.code == QueueCode::Busy, "busy-while-receipt-pending");
						const std::optional<FrameReceipt> receipt = exchange.pollReceipt();
						check(receipt.has_value() && receipt->ticket == firstTicket && receipt->end == FrameEnd::Swapped && receipt->statusOk, "receipt-first");
						ExchangeResult<Lease> afterCollect = exchange.tryAcquire();
						if (check(afterCollect.ok, "reacquire-after-collect"))
						{
							check(afterCollect.value.slot() == firstSlot, "reuse-collected-slot");
							const Ticket afterTicket = afterCollect.value.ticket();
							check(afterTicket.frameId == 4, "frameid-after-collect");
							const ExchangeResult<Ticket> publishedReused = exchange.publish(std::move(reused.value), makePacket(reusedTicket, reusedTicket.frameId));
							const ExchangeResult<Ticket> publishedAfter = exchange.publish(std::move(afterCollect.value), makePacket(afterTicket, afterTicket.frameId));
							check(publishedReused.ok && publishedAfter.ok, "publish-pair");
							const std::optional<FrameReceipt> secondReceipt = exchange.pollReceipt();
							const std::optional<FrameReceipt> thirdReceipt = exchange.pollReceipt();
							check(secondReceipt.has_value() && secondReceipt->ticket == reusedTicket && secondReceipt->end == FrameEnd::Swapped, "receipt-reused");
							check(thirdReceipt.has_value() && thirdReceipt->ticket == afterTicket && thirdReceipt->end == FrameEnd::Swapped, "receipt-after");
							const ExchangeStats stats = exchange.stats();
							check(stats.published == 3 && stats.collected == 3 && stats.outstanding == 0 && stats.maxOutstanding == 2 && stats.maxQueueDepth == 2, "single-accounting");
						}
					}
				}
			}
			// Threaded: two in-flight frames, the third acquire times out without
			// advancing the world; the blocked slot frees on receipt collection.
			{
				Gate entered;
				Gate release;
				ExchangeConfig config;
				config.mode = ExchangeMode::Threaded;
				config.sceneEpoch = 2;
				config.surfaceEpoch = 2;
				config.firstFrameId = 10;
				config.firstPublicationSeq = 0;
				FrameExchange exchange(config, [&entered, &release](const FramePacket& packet, const Ticket& ticket, std::stop_token) {
					if (packet.header.firstInput != ticket.frameId) return failedResult("payload-mismatch");
					if (ticket.frameId == 11)
					{
						entered.markEntered();
						if (!release.waitUntil(deadlineAfterMs(5000))) return failedResult("gate-timeout");
					}
					return swappedResult(ticket);
				});
				ExchangeResult<Lease> first = exchange.tryAcquire();
				ExchangeResult<Lease> second = exchange.tryAcquire();
				if (check(first.ok && second.ok, "threaded-acquire-two"))
				{
					const Ticket firstTicket = first.value.ticket();
					const Ticket secondTicket = second.value.ticket();
					const ExchangeResult<Ticket> publishedFirst = exchange.publish(std::move(first.value), makePacket(firstTicket, firstTicket.frameId));
					check(publishedFirst.ok, "threaded-publish-first");
					check(entered.waitEnteredUntil(deadlineAfterMs(3000)), "threaded-first-executing");
					const ExchangeResult<Ticket> publishedSecond = exchange.publish(std::move(second.value), makePacket(secondTicket, secondTicket.frameId));
					check(publishedSecond.ok, "threaded-publish-second");
					const ExchangeResult<Lease> busy = exchange.tryAcquire();
					check(!busy.ok && busy.code == QueueCode::Busy, "threaded-third-busy");
					const ExchangeResult<Lease> timedOut = exchange.acquire(deadlineAfterMs(25));
					check(!timedOut.ok && timedOut.code == QueueCode::Timeout, "threaded-third-timeout");
					const ExchangeStats before = exchange.stats();
					check(before.acquired == 2 && before.published == 2 && before.timeouts == 1, "threaded-no-world-advance");
					check(exchange.acceptedTickets().size() == 2, "threaded-accepted-two");
					release.signal();
					exchange.requestStop(StopReason::Shutdown);
					check(exchange.join().ok, "threaded-join");
					const std::optional<FrameReceipt> receiptFirst = exchange.pollReceipt();
					const std::optional<FrameReceipt> receiptSecond = exchange.pollReceipt();
					check(receiptFirst.has_value() && receiptFirst->ticket == firstTicket && receiptFirst->end == FrameEnd::Swapped && receiptFirst->statusOk, "threaded-receipt-first");
					check(receiptSecond.has_value() && receiptSecond->ticket == secondTicket && receiptSecond->end == FrameEnd::Cancelled, "threaded-receipt-second");
					const ExchangeStats after = exchange.stats();
					check(after.outstanding == 0 && after.receipts == 2 && after.collected == 2 && after.cancelled == 1, "threaded-accounting");
				}
			}
			ScenarioOutcome outcome;
			outcome.ok = check.ok();
			outcome.observed = outcome.ok ? "slots=2,busyRejects=3,abandonReuse=ok,receiptReuse=ok,timeoutReject=ok,accepted=2" : check.token();
			return outcome;
		}

		// ---- T15/building-throw ----------------------------------------------

		ScenarioOutcome scenarioBuildingThrow()
		{
			Checker check;
			// Single: publish failures recycle their slot and leave the exchange usable.
			{
				ExchangeConfig config;
				config.mode = ExchangeMode::Single;
				config.sceneEpoch = 1;
				config.surfaceEpoch = 1;
				config.firstFrameId = 0;
				config.firstPublicationSeq = 0;
				FrameExchange exchange(config, verifyPayloadConsumer);
				// (a) invalid (not engaged) lease: synchronous Invalid, nothing consumed.
				Lease empty;
				const ExchangeResult<Ticket> invalidLease = exchange.publish(std::move(empty), FramePacket{});
				check(!invalidLease.ok && invalidLease.code == QueueCode::Invalid, "empty-lease-invalid");
				check(exchange.stats().invalidRejects == 1, "empty-lease-count");
				// (b) an epoch change makes a Building lease stale: StaleEpoch and the
				// slot is recycled.
				ExchangeResult<Lease> staleScene = exchange.tryAcquire();
				if (check(staleScene.ok, "epoch-acquire"))
				{
					const Ticket staleTicket = staleScene.value.ticket();
					check(exchange.beginSceneEpoch(2).ok, "scene-epoch-change");
					const ExchangeResult<Ticket> stalePublish = exchange.publish(std::move(staleScene.value), makePacket(staleTicket, staleTicket.frameId));
					check(!stalePublish.ok && stalePublish.code == QueueCode::StaleEpoch, "scene-epoch-stale");
					check(exchange.stats().abandoned == 1, "epoch-slot-recycled");
				}
				ExchangeResult<Lease> staleSurface = exchange.tryAcquire();
				if (check(staleSurface.ok, "surface-acquire"))
				{
					check(staleSurface.value.ticket().sceneEpoch == 2, "new-scene-epoch-ticket");
					const Ticket staleTicket = staleSurface.value.ticket();
					check(exchange.beginSurfaceEpoch(2).ok, "surface-epoch-change");
					const ExchangeResult<Ticket> stalePublish = exchange.publish(std::move(staleSurface.value), makePacket(staleTicket, staleTicket.frameId));
					check(!stalePublish.ok && stalePublish.code == QueueCode::StaleEpoch, "surface-epoch-stale");
					check(exchange.stats().abandoned == 2, "surface-slot-recycled");
				}
				// (c) a forged lease with an old slotVersion is stale and must not free
				// the re-acquired slot.
				ExchangeResult<Lease> abandoned = exchange.tryAcquire();
				if (check(abandoned.ok, "stale-forge-acquire"))
				{
					const std::size_t slot = abandoned.value.slot();
					const std::uint64_t version = abandoned.value.slotVersion();
					const Ticket oldTicket = abandoned.value.ticket();
					exchange.abandon(std::move(abandoned.value));
					ExchangeResult<Lease> current = exchange.tryAcquire();
					if (check(current.ok && current.value.slot() == slot && current.value.slotVersion() != version, "stale-forge-reacquire"))
					{
						const Ticket currentTicket = current.value.ticket();
						Lease forged = exchange.forgeLeaseForTest(slot, version, oldTicket);
						const ExchangeResult<Ticket> stalePublish = exchange.publish(std::move(forged), makePacket(oldTicket, oldTicket.frameId));
						check(!stalePublish.ok && stalePublish.code == QueueCode::StaleLease, "stale-forge-rejected");
						check(current.value.valid(), "stale-forge-keeps-current");
						const ExchangeResult<Ticket> published = exchange.publish(std::move(current.value), makePacket(currentTicket, currentTicket.frameId));
						if (check(published.ok, "stale-forge-then-publish"))
						{
							const std::optional<FrameReceipt> receipt = exchange.pollReceipt();
							check(receipt.has_value() && receipt->ticket == currentTicket && receipt->end == FrameEnd::Swapped, "stale-forge-receipt");
						}
					}
				}
				// (d) a packet header ticket that does not match the lease: Invalid, slot
				// recycled and reusable.
				ExchangeResult<Lease> mismatch = exchange.tryAcquire();
				if (check(mismatch.ok, "header-acquire"))
				{
					Ticket wrong = mismatch.value.ticket();
					wrong.frameId += 1000;
					const ExchangeResult<Ticket> rejected = exchange.publish(std::move(mismatch.value), makePacket(wrong, 0));
					check(!rejected.ok && rejected.code == QueueCode::Invalid, "header-ticket-invalid");
					ExchangeResult<Lease> after = exchange.tryAcquire();
					if (check(after.ok, "header-slot-recycled"))
					{
						const Ticket afterTicket = after.value.ticket();
						const ExchangeResult<Ticket> published = exchange.publish(std::move(after.value), makePacket(afterTicket, afterTicket.frameId));
						if (check(published.ok, "header-recycled-publish"))
						{
							const std::optional<FrameReceipt> receipt = exchange.pollReceipt();
							check(receipt.has_value() && receipt->ticket == afterTicket && receipt->end == FrameEnd::Swapped, "header-recycled-receipt");
						}
					}
				}
				const ExchangeStats stats = exchange.stats();
				check(stats.published == 2 && stats.collected == 2 && stats.abandoned == 4 && stats.staleLeaseRejects == 1
					&& stats.invalidRejects == 2 && stats.outstanding == 0, "single-accounting");
			}
			// (e) an invalid consumer end is reported as Failed (valid terminal state),
			// and the next publish still works.
			{
				ExchangeConfig config;
				config.mode = ExchangeMode::Single;
				config.sceneEpoch = 3;
				config.surfaceEpoch = 1;
				config.firstFrameId = 20;
				FrameExchange exchange(config, [](const FramePacket&, const Ticket&, std::stop_token) {
					ConsumerResult result;
					result.end = static_cast<FrameEnd>(99);
					result.statusOk = true;
					result.status = "bogus-end";
					return result;
				});
				ExchangeResult<Lease> lease = exchange.tryAcquire();
				if (check(lease.ok, "bogus-acquire"))
				{
					const Ticket ticket = lease.value.ticket();
					check(exchange.publish(std::move(lease.value), makePacket(ticket, ticket.frameId)).ok, "bogus-published");
					const std::optional<FrameReceipt> receipt = exchange.pollReceipt();
					check(receipt.has_value() && receipt->ticket == ticket && receipt->end == FrameEnd::Failed && !receipt->statusOk, "bogus-failed-receipt");
					check(receipt.has_value() && receipt->status == "invalid consumer end", "bogus-failed-status");
					check(!exchange.closing(), "bogus-not-fatal");
				}
			}
			// (f) inline consumer throw: the accept point is already crossed, so
			// publish succeeds; the terminal receipt is Failed, the exchange stops
			// accepting and reports ConsumerFailure.
			{
				ExchangeConfig config;
				config.mode = ExchangeMode::Single;
				config.sceneEpoch = 4;
				config.surfaceEpoch = 1;
				config.firstFrameId = 30;
				FrameExchange exchange(config, [](const FramePacket&, const Ticket&, std::stop_token) -> ConsumerResult {
					throw std::runtime_error("inline-boom");
				});
				ExchangeResult<Lease> lease = exchange.tryAcquire();
				if (check(lease.ok, "inline-acquire"))
				{
					const Ticket ticket = lease.value.ticket();
					const ExchangeResult<Ticket> published = exchange.publish(std::move(lease.value), makePacket(ticket, ticket.frameId));
					check(published.ok && published.value == ticket, "inline-publish-accepted");
					const std::optional<FrameReceipt> receipt = exchange.pollReceipt();
					check(receipt.has_value() && receipt->ticket == ticket && receipt->end == FrameEnd::Failed && !receipt->statusOk, "inline-failed-receipt");
					check(receipt.has_value() && receipt->status == "consumer-exception: inline-boom", "inline-failed-status");
					check(exchange.closing() && exchange.stopReason() == StopReason::ConsumerFailure, "inline-closing");
					check(exchange.acceptedTickets().size() == 1 && exchange.stats().receipts == 1, "inline-accepted-equals-terminal");
					const ExchangeResult<Lease> after = exchange.tryAcquire();
					check(!after.ok && after.code == QueueCode::Closing, "inline-acquire-closing");
				}
			}
			ScenarioOutcome outcome;
			outcome.ok = check.ok();
			outcome.observed = outcome.ok ? "invalid=2,staleLease=1,staleEpoch=2,recycled=2,invalidEnd=Failed,inlineThrow=Failed" : check.token();
			return outcome;
		}

		// ---- T15/stop-ready ---------------------------------------------------

		ScenarioOutcome scenarioStopReady()
		{
			Checker check;
			Gate entered;
			Gate release;
			ExchangeConfig config;
			config.mode = ExchangeMode::Threaded;
			config.sceneEpoch = 3;
			config.surfaceEpoch = 2;
			config.firstFrameId = 0;
			config.firstPublicationSeq = 0;
			FrameExchange exchange(config, [&entered, &release](const FramePacket& packet, const Ticket& ticket, std::stop_token) {
				if (packet.header.firstInput != ticket.frameId) return failedResult("payload-mismatch");
				if (ticket.frameId == 1)
				{
					entered.markEntered();
					if (!release.waitUntil(deadlineAfterMs(5000))) return failedResult("gate-timeout");
				}
				return swappedResult(ticket);
			});
			ExchangeResult<Lease> first = exchange.tryAcquire();
			Ticket firstTicket{};
			Ticket secondTicket{};
			if (check(first.ok, "acquire-first"))
			{
				firstTicket = first.value.ticket();
				check(exchange.publish(std::move(first.value), makePacket(firstTicket, firstTicket.frameId)).ok, "publish-first");
				check(entered.waitEnteredUntil(deadlineAfterMs(3000)), "first-executing");
			}
			ExchangeResult<Lease> second = exchange.tryAcquire();
			if (check(second.ok, "acquire-second"))
			{
				secondTicket = second.value.ticket();
				check(exchange.publish(std::move(second.value), makePacket(secondTicket, secondTicket.frameId)).ok, "publish-second");
			}
			// Third acquire: both slots are in use, the blocking acquire times out
			// without advancing the world (no frameId/publicationSeq consumed).
			const ExchangeResult<Lease> busy = exchange.tryAcquire();
			check(!busy.ok && busy.code == QueueCode::Busy, "third-busy");
			const ExchangeResult<Lease> timedOut = exchange.acquire(deadlineAfterMs(25));
			check(!timedOut.ok && timedOut.code == QueueCode::Timeout, "third-timeout");
			const ExchangeStats before = exchange.stats();
			check(before.acquired == 2 && before.published == 2 && before.timeouts == 1, "no-world-advance");
			check(exchange.acceptedTickets().size() == 2, "accepted-two-before-stop");
			// A producer blocked in acquire() is woken by requestStop.
			struct WaiterState
			{
				std::mutex mutex;
				std::condition_variable cv;
				bool started{ false };
				bool done{ false };
				bool closed{ false };
				QueueCode code{ QueueCode::Ok };
				Clock::time_point end{};
			} waiter;
			std::thread blocked([&exchange, &waiter] {
				{
					std::lock_guard<std::mutex> lock(waiter.mutex);
					waiter.started = true;
				}
				waiter.cv.notify_all();
				const ExchangeResult<Lease> result = exchange.acquire(deadlineAfterMs(5000));
				{
					std::lock_guard<std::mutex> lock(waiter.mutex);
					waiter.done = true;
					waiter.closed = !result.ok && result.code == QueueCode::Closing;
					waiter.code = result.code;
					waiter.end = Clock::now();
				}
				waiter.cv.notify_all();
			});
			{
				std::unique_lock<std::mutex> lock(waiter.mutex);
				waiter.cv.wait_for(lock, std::chrono::milliseconds(2000), [&waiter] { return waiter.started; });
			}
			for (int i = 0; i < 64; ++i) std::this_thread::yield();
			const Clock::time_point stopAt = Clock::now();
			exchange.requestStop(StopReason::SceneReplace);
			{
				std::unique_lock<std::mutex> lock(waiter.mutex);
				waiter.cv.wait_for(lock, std::chrono::milliseconds(3000), [&waiter] { return waiter.done; });
			}
			blocked.join();
			const double wakeMs = std::chrono::duration<double, std::milli>(waiter.end - stopAt).count();
			check(waiter.done && waiter.closed, "blocked-acquire-woken-closing");
			check(wakeMs < 2000.0, "blocked-acquire-woke-early");
			check(exchange.closing() && exchange.stopReason() == StopReason::SceneReplace, "stop-reason");
			check(exchange.stats().cancelled == 1, "ready-ticket-cancelled");
			// Refuses new work after the stop request, whether non-blocking or blocking.
			const ExchangeResult<Lease> tryAfterStop = exchange.tryAcquire();
			check(!tryAfterStop.ok && tryAfterStop.code == QueueCode::Closing, "try-acquire-after-stop-closing");
			const ExchangeResult<Lease> acquireAfterStop = exchange.acquire(deadlineAfterMs(500));
			check(!acquireAfterStop.ok && acquireAfterStop.code == QueueCode::Closing, "acquire-after-stop-closing");
			// requestStop is idempotent: the first reason wins.
			exchange.requestStop(StopReason::Shutdown);
			check(exchange.stopReason() == StopReason::SceneReplace, "stop-reason-idempotent");
			release.signal();
			const QueueResult joined = exchange.join();
			check(joined.ok, "join");
			check(exchange.stopReason() == StopReason::SceneReplace, "stop-reason-after-join");
			// Accepted == terminal: 1 Swapped (already executing) + 2 Cancelled (queued).
			const std::optional<FrameReceipt> receiptFirst = exchange.pollReceipt();
			const std::optional<FrameReceipt> receiptSecond = exchange.pollReceipt();
			const std::optional<FrameReceipt> receiptExtra = exchange.pollReceipt();
			check(receiptFirst.has_value() && receiptFirst->ticket == firstTicket && receiptFirst->end == FrameEnd::Swapped && receiptFirst->statusOk, "receipt-first-swapped");
			check(receiptSecond.has_value() && receiptSecond->ticket == secondTicket && receiptSecond->end == FrameEnd::Cancelled && !receiptSecond->statusOk, "receipt-second-cancelled");
			check(receiptSecond.has_value() && receiptSecond->status == "stop:scene-replace", "cancelled-status");
			check(!receiptExtra.has_value(), "no-extra-receipt");
			const std::vector<Ticket> accepted = exchange.acceptedTickets();
			const ExchangeStats stats = exchange.stats();
			check(accepted.size() == 2 && accepted[0] == firstTicket && accepted[1] == secondTicket, "accepted-order");
			check(accepted.size() == stats.receipts && stats.published == 2 && stats.receipts == 2 && stats.collected == 2
				&& stats.swapped == 1 && stats.cancelled == 1 && stats.failed == 0 && stats.outstanding == 0, "accounting");
			ScenarioOutcome outcome;
			outcome.ok = check.ok();
			outcome.observed = outcome.ok ? "blockedAcquire=Closing,wakeMs=fast,timeout=ok,readyCancelled=1,stopReason=scene-replace,accepted=2,receipts=2" : check.token();
			return outcome;
		}

		// ---- T15/moved-from ---------------------------------------------------

		ScenarioOutcome scenarioMovedFrom()
		{
			Checker check;
			static_assert(!std::is_copy_constructible_v<Lease> && !std::is_copy_assignable_v<Lease>, "Lease must be move-only");
			static_assert(std::is_move_constructible_v<Lease> && std::is_move_assignable_v<Lease>, "Lease must be movable");
			static_assert(!std::is_copy_constructible_v<FramePacket> && !std::is_copy_assignable_v<FramePacket>, "FramePacket must be move-only");
			static_assert(std::is_move_constructible_v<FramePacket> && std::is_move_assignable_v<FramePacket>, "FramePacket must be movable");
			ExchangeConfig config;
			config.mode = ExchangeMode::Single;
			config.sceneEpoch = 1;
			config.surfaceEpoch = 1;
			config.firstFrameId = 0;
			config.firstPublicationSeq = 0;
			FrameExchange exchange(config, verifyPayloadConsumer);
			ExchangeResult<Lease> acquired = exchange.tryAcquire();
			if (check(acquired.ok, "acquire"))
			{
				const std::size_t slot = acquired.value.slot();
				const std::uint64_t version1 = acquired.value.slotVersion();
				const Ticket ticket1 = acquired.value.ticket();
				Lease moved = std::move(acquired.value);
				check(!acquired.value.valid(), "source-invalid-after-move");
				check(moved.valid() && moved.slot() == slot && moved.slotVersion() == version1 && moved.ticket() == ticket1, "moved-carries-lease");
				// Destroying / resetting a moved-from source has no side effect.
				acquired.value = Lease{};
				check(!acquired.value.valid(), "source-reset-stays-invalid");
				check(exchange.stats().abandoned == 0 && exchange.stats().acquired == 1, "source-no-side-effect");
				const ExchangeResult<Ticket> published = exchange.publish(std::move(moved), makePacket(ticket1, ticket1.frameId));
				check(published.ok && published.value == ticket1, "moved-publish");
				const std::optional<FrameReceipt> receipt = exchange.pollReceipt();
				check(receipt.has_value() && receipt->ticket == ticket1 && receipt->end == FrameEnd::Swapped, "moved-receipt");
				check(exchange.stats().abandoned == 0, "moved-no-abandon");
				// Re-acquire the same slot; old slotVersion/ticket must be rejected as
				// stale and must not free the new lease's slot.
				ExchangeResult<Lease> reacquired = exchange.tryAcquire();
				if (check(reacquired.ok, "reacquire"))
				{
					const std::size_t slot2 = reacquired.value.slot();
					const std::uint64_t version2 = reacquired.value.slotVersion();
					const Ticket ticket2 = reacquired.value.ticket();
					check(slot2 == slot && version2 > version1 && !(ticket2 == ticket1), "reacquire-same-slot-new-version");
					Lease forgedVersion = exchange.forgeLeaseForTest(slot, version1, ticket1);
					const ExchangeResult<Ticket> staleVersion = exchange.publish(std::move(forgedVersion), makePacket(ticket1, ticket1.frameId));
					check(!staleVersion.ok && staleVersion.code == QueueCode::StaleLease, "old-version-rejected");
					Lease forgedTicket = exchange.forgeLeaseForTest(slot2, version2, ticket1);
					const ExchangeResult<Ticket> staleTicket = exchange.publish(std::move(forgedTicket), makePacket(ticket1, ticket1.frameId));
					check(!staleTicket.ok && staleTicket.code == QueueCode::StaleLease, "old-ticket-rejected");
					check(reacquired.value.valid() && reacquired.value.slotVersion() == version2 && reacquired.value.ticket() == ticket2, "new-lease-still-valid");
					const ExchangeResult<Ticket> published2 = exchange.publish(std::move(reacquired.value), makePacket(ticket2, ticket2.frameId));
					check(published2.ok && published2.value == ticket2, "new-lease-publishes");
					const std::optional<FrameReceipt> receipt2 = exchange.pollReceipt();
					check(receipt2.has_value() && receipt2->ticket == ticket2 && receipt2->end == FrameEnd::Swapped, "new-lease-receipt");
					const ExchangeStats stats = exchange.stats();
					check(stats.published == 2 && stats.collected == 2 && stats.abandoned == 0 && stats.staleLeaseRejects == 2 && stats.outstanding == 0, "accounting");
				}
			}
			ScenarioOutcome outcome;
			outcome.ok = check.ok();
			outcome.observed = outcome.ok ? "moveOnly=static,sourceNoop=ok,slotVersion=2,oldVersion=StaleLease,oldTicket=StaleLease,abandoned=0" : check.token();
			return outcome;
		}

		// ---- T15/control-full -------------------------------------------------

		ScenarioOutcome scenarioControlFull()
		{
			Checker check;
			ExchangeConfig config;
			config.mode = ExchangeMode::Single;
			config.sceneEpoch = 1;
			config.surfaceEpoch = 1;
			config.controlCapacity = 3;
			FrameExchange exchange(config, verifyPayloadConsumer);
			auto message = [](ControlMessage::Kind kind, std::uint64_t id, const std::string& detail) {
				ControlMessage m;
				m.kind = kind;
				m.id = id;
				m.detail = detail;
				return m;
			};
			const ControlMessage::Kind kinds[3] = { ControlMessage::Kind::Retire, ControlMessage::Kind::Release, ControlMessage::Kind::Notice };
			for (std::uint64_t i = 1; i <= 3; ++i)
			{
				const QueueResult posted = exchange.postControl(message(kinds[i - 1], i, "ctrl-" + std::to_string(i)));
				check(posted.ok, "post-within-capacity");
			}
			const QueueResult full = exchange.postControl(message(ControlMessage::Kind::Notice, 4, "ctrl-4"));
			check(!full.ok && full.code == QueueCode::ControlFull, "control-full");
			check(exchange.stats().controlPosted == 3 && exchange.stats().controlRejected == 1, "control-full-count");
			// FIFO poll.
			const std::optional<ControlMessage> m1 = exchange.pollControl();
			const std::optional<ControlMessage> m2 = exchange.pollControl();
			const std::optional<ControlMessage> m3 = exchange.pollControl();
			check(m1.has_value() && m1->id == 1 && m1->kind == ControlMessage::Kind::Retire && m1->detail == "ctrl-1", "poll-1");
			check(m2.has_value() && m2->id == 2 && m2->kind == ControlMessage::Kind::Release && m2->detail == "ctrl-2", "poll-2");
			check(m3.has_value() && m3->id == 3 && m3->kind == ControlMessage::Kind::Notice && m3->detail == "ctrl-3", "poll-3");
			check(!exchange.pollControl().has_value(), "poll-empty");
			// Fill the channel again, then close: stop does not need control room;
			// posting after close reports Closing (not ControlFull), and queued
			// messages stay drainable while closing.
			for (std::uint64_t i = 10; i <= 12; ++i)
			{
				check(exchange.postControl(message(ControlMessage::Kind::Notice, i, "late-" + std::to_string(i))).ok, "refill");
			}
			exchange.requestStop(StopReason::Shutdown);
			check(exchange.closing(), "closed");
			const QueueResult afterStop = exchange.postControl(message(ControlMessage::Kind::Notice, 13, "after-stop"));
			check(!afterStop.ok && afterStop.code == QueueCode::Closing, "post-after-stop-closing");
			check(exchange.stats().controlRejected == 1 && exchange.stats().controlPosted == 6, "control-rejected-unchanged");
			std::vector<std::uint64_t> drained;
			for (;;)
			{
				std::optional<ControlMessage> m = exchange.pollControl();
				if (!m) break;
				drained.push_back(m->id);
			}
			check(drained.size() == 3 && drained[0] == 10 && drained[1] == 11 && drained[2] == 12, "drain-after-stop-fifo");
			check(exchange.stats().controlPolled == 6, "control-polled-count");
			check(exchange.join().ok, "join");
			check(!exchange.pollControl().has_value(), "poll-empty-after-join");
			ScenarioOutcome outcome;
			outcome.ok = check.ok();
			outcome.observed = outcome.ok ? "capacity=3,full=ControlFull,fifo=3,afterStop=Closing,drainedAfterStop=3" : check.token();
			return outcome;
		}

		// ---- T15/consumer-throw -----------------------------------------------

		ScenarioOutcome scenarioConsumerThrow()
		{
			Checker check;
			Gate entered;
			Gate release;
			ExchangeConfig config;
			config.mode = ExchangeMode::Threaded;
			config.sceneEpoch = 5;
			config.surfaceEpoch = 2;
			config.firstFrameId = 0;
			config.firstPublicationSeq = 0;
			FrameExchange exchange(config, [&entered, &release](const FramePacket& packet, const Ticket& ticket, std::stop_token) -> ConsumerResult {
				if (packet.header.firstInput != ticket.frameId) return failedResult("payload-mismatch");
				if (ticket.frameId == 1)
				{
					entered.markEntered();
					if (!release.waitUntil(deadlineAfterMs(5000))) return failedResult("gate-timeout");
					throw std::runtime_error("threaded-boom");
				}
				return swappedResult(ticket);
			});
			ExchangeResult<Lease> first = exchange.tryAcquire();
			Ticket firstTicket{};
			Ticket secondTicket{};
			if (check(first.ok, "acquire-first"))
			{
				firstTicket = first.value.ticket();
				check(exchange.publish(std::move(first.value), makePacket(firstTicket, firstTicket.frameId)).ok, "publish-first");
				check(entered.waitEnteredUntil(deadlineAfterMs(3000)), "first-executing");
			}
			ExchangeResult<Lease> second = exchange.tryAcquire();
			if (check(second.ok, "acquire-second"))
			{
				secondTicket = second.value.ticket();
				check(exchange.publish(std::move(second.value), makePacket(secondTicket, secondTicket.frameId)).ok, "publish-second-queued");
			}
			release.signal();
			const Deadline until = deadlineAfterMs(3000);
			while (!exchange.closing() && Clock::now() < until) std::this_thread::yield();
			check(exchange.closing() && exchange.stopReason() == StopReason::ConsumerFailure, "closing-after-throw");
			const ExchangeResult<Lease> tryAfter = exchange.tryAcquire();
			check(!tryAfter.ok && tryAfter.code == QueueCode::Closing, "try-acquire-closing");
			const ExchangeResult<Lease> acquireAfter = exchange.acquire(deadlineAfterMs(500));
			check(!acquireAfter.ok && acquireAfter.code == QueueCode::Closing, "blocking-acquire-closing");
			const QueueResult joined = exchange.join();
			check(joined.ok, "join");
			// Receipts stay collectable after join: [1 Failed, 2 Cancelled].
			const std::optional<FrameReceipt> receiptFirst = exchange.pollReceipt();
			const std::optional<FrameReceipt> receiptSecond = exchange.pollReceipt();
			const std::optional<FrameReceipt> receiptExtra = exchange.pollReceipt();
			check(receiptFirst.has_value() && receiptFirst->ticket == firstTicket && receiptFirst->end == FrameEnd::Failed && !receiptFirst->statusOk, "failed-receipt");
			check(receiptFirst.has_value() && receiptFirst->status == "consumer-exception: threaded-boom", "failed-status");
			check(receiptSecond.has_value() && receiptSecond->ticket == secondTicket && receiptSecond->end == FrameEnd::Cancelled && !receiptSecond->statusOk, "cancelled-receipt");
			check(receiptSecond.has_value() && receiptSecond->status == "consumer-failure", "cancelled-status");
			check(!receiptExtra.has_value(), "no-extra-receipt");
			const std::vector<Ticket> accepted = exchange.acceptedTickets();
			const ExchangeStats stats = exchange.stats();
			check(accepted.size() == 2 && accepted[0] == firstTicket && accepted[1] == secondTicket, "accepted-order");
			check(accepted.size() == stats.receipts && stats.failed == 1 && stats.cancelled == 1 && stats.receipts == 2
				&& stats.collected == 2 && stats.swapped == 0 && stats.outstanding == 0, "accounting");
			ScenarioOutcome outcome;
			outcome.ok = check.ok();
			outcome.observed = outcome.ok ? "current=Failed,queued=Cancelled,status=consumer-exception,acquire=Closing,join=ok,accepted=2" : check.token();
			return outcome;
		}

		// ---- T16/ordering -----------------------------------------------------

		struct OrderingOutcome
		{
			bool ok{ false };
			std::string detail;
			std::uint64_t digest{ 0 };
			std::uint64_t abandoned{ 0 };
			std::uint64_t swapped{ 0 };
			std::uint64_t captured{ 0 };
			std::uint64_t failed{ 0 };
		};

		FrameEnd expectedOrderingEnd(std::uint64_t frameId)
		{
			if (frameId % 23 == 0) return FrameEnd::Captured;
			if (frameId % 37 == 0) return FrameEnd::Failed;
			return FrameEnd::Swapped;
		}

		std::uint64_t mixDigest(std::uint64_t hash, std::uint64_t value)
		{
			for (int byte = 0; byte < 8; ++byte)
			{
				hash ^= (value >> (byte * 8)) & 0xFFull;
				hash *= 1099511628211ull;
			}
			return hash;
		}

		// One seeded pseudo-random exchange run. The producer loop consumes its
		// LCG only for decisions that are timing-independent (poll, abandon, drain),
		// so Single and Threaded runs of the same seed accept the same tickets,
		// abandon the same leases and produce the same receipts in the same order.
		OrderingOutcome runOrderingScenario(std::uint32_t seed, ExchangeMode mode, std::size_t target)
		{
			OrderingOutcome outcome;
			ExchangeConfig config;
			config.mode = mode;
			config.sceneEpoch = 7;
			config.surfaceEpoch = 3;
			config.controlCapacity = 4;
			config.firstFrameId = 0;
			config.firstPublicationSeq = 0;
			const FrameConsumer consumer = [](const FramePacket& packet, const Ticket& ticket, std::stop_token) -> ConsumerResult {
				if (packet.header.firstInput != ticket.frameId || !(packet.header.ticket == ticket))
					return failedResult("payload-mismatch");
				// Encourage interleaving without sleeping: odd payloads yield.
				if ((ticket.frameId & 1u) != 0) std::this_thread::yield();
				const FrameEnd end = expectedOrderingEnd(ticket.frameId);
				ConsumerResult result;
				result.end = end;
				if (end == FrameEnd::Swapped)
				{
					result.statusOk = true;
					result.status = "swapped";
					result.hasSwapReturnedAtNs = true;
					result.swapReturnedAtNs = static_cast<Ns>(ticket.frameId);
				}
				else if (end == FrameEnd::Captured)
				{
					result.statusOk = true;
					result.status = "captured";
				}
				else
				{
					result.statusOk = false;
					result.status = "fake-failure";
				}
				return result;
			};
			FrameExchange exchange(config, consumer);
			std::vector<FrameReceipt> receipts;
			auto harvest = [&receipts, &exchange]() {
				std::vector<FrameReceipt> fresh = exchange.takeCollected();
				for (FrameReceipt& receipt : fresh) receipts.push_back(std::move(receipt));
			};
			const Deadline until = deadlineAfterMs(60000);
			std::uint32_t state = seed;
			auto next = [&state]() {
				state = state * 1664525u + 1013904223u;
				return state;
			};
			std::vector<Ticket> accepted;
			accepted.reserve(target);
			std::size_t publishedCount = 0;
			std::uint64_t abandonedCount = 0;
			std::string loopError;
			bool timedOut = false;
			while (publishedCount < target && loopError.empty() && !timedOut)
			{
				if (Clock::now() >= until)
				{
					timedOut = true;
					break;
				}
				// 1. Occasionally poll a receipt before acquiring.
				if ((next() & 1u) == 0)
				{
					exchange.pollReceipt();
					harvest();
				}
				// 2. Acquire a lease; when both slots are busy, keep collecting
				// receipts and retry (Busy never consumes RNG).
				ExchangeResult<Lease> lease = exchange.tryAcquire();
				while (!lease.ok && lease.code == QueueCode::Busy)
				{
					exchange.pollReceipt();
					harvest();
					std::this_thread::yield();
					if (Clock::now() >= until)
					{
						timedOut = true;
						break;
					}
					lease = exchange.tryAcquire();
				}
				if (timedOut) break;
				if (!lease.ok)
				{
					loopError = std::string("acquire-failed:") + queueCodeName(lease.code);
					break;
				}
				// 3. Some leases are abandoned without publishing (a frameId is
				// consumed, no publicationSeq is).
				if ((next() % 100u) < 7u)
				{
					exchange.abandon(std::move(lease.value));
					++abandonedCount;
					continue;
				}
				const Ticket ticket = lease.value.ticket();
				const ExchangeResult<Ticket> published = exchange.publish(std::move(lease.value), makePacket(ticket, ticket.frameId));
				if (!published.ok || !(published.value == ticket))
				{
					loopError = "publish-failed";
					break;
				}
				accepted.push_back(published.value);
				++publishedCount;
				// 4. Sometimes drain through the ticket just published.
				if ((next() % 5u) == 0u)
				{
					const QueueResult drained = exchange.drainThrough(ticket, until);
					if (!drained.ok)
					{
						loopError = std::string("drain-failed:") + queueCodeName(drained.code);
						break;
					}
					harvest();
				}
			}
			if (loopError.empty() && !timedOut)
			{
				// Drain every accepted ticket; receipts stay in publication order.
				while (receipts.size() < target)
				{
					exchange.pollReceipt();
					harvest();
					if (receipts.size() >= target) break;
					if (Clock::now() >= until)
					{
						timedOut = true;
						break;
					}
					std::this_thread::yield();
				}
				exchange.pollReceipt();
				harvest();
				exchange.join();
			}
			if (timedOut) loopError = "timeout";

			const ExchangeStats stats = exchange.stats();
			const bool leftoverCollected = !exchange.takeCollected().empty();
			std::string firstFailure = loopError;
			auto require = [&firstFailure](bool condition, const char* tag) {
				if (!condition && firstFailure.empty()) firstFailure = tag;
				return condition;
			};
			require(exchange.acceptedTickets().size() <= 3, "unbounded-ticket-history");
			require(accepted.size() == target, "accepted-count");
			require(receipts.size() == target, "receipt-count");
			require(!leftoverCollected, "leftover-collected");
			std::uint64_t expectedSwapped = 0;
			std::uint64_t expectedCaptured = 0;
			std::uint64_t expectedFailed = 0;
			bool fifoOk = true;
			bool endsOk = true;
			bool metaOk = true;
			bool frontierOk = true;
			Ticket frontier{};
			std::uint64_t frontierAdvances = 0;
			const std::size_t pairs = receipts.size() < accepted.size() ? receipts.size() : accepted.size();
			for (std::size_t i = 0; i < pairs; ++i)
			{
				const FrameReceipt& receipt = receipts[i];
				const Ticket& ticket = accepted[i];
				if (!(receipt.ticket == ticket)) fifoOk = false;
				const FrameEnd want = expectedOrderingEnd(ticket.frameId);
				if (receipt.end != want) endsOk = false;
				const Ticket before = frontier;
				if (want == FrameEnd::Swapped)
				{
					++expectedSwapped;
					if (!(receipt.statusOk && receipt.hasSwapReturnedAtNs && receipt.swapReturnedAtNs == static_cast<Ns>(ticket.frameId))) metaOk = false;
					frontier = receipt.ticket;
					++frontierAdvances;
					if (!(frontier == receipt.ticket)) frontierOk = false;
				}
				else if (want == FrameEnd::Captured)
				{
					++expectedCaptured;
					if (!(receipt.statusOk && !receipt.hasSwapReturnedAtNs)) metaOk = false;
					if (!(frontier == before)) frontierOk = false;
				}
				else
				{
					++expectedFailed;
					if (receipt.statusOk || receipt.hasSwapReturnedAtNs) metaOk = false;
					if (!(frontier == before)) frontierOk = false;
				}
				if (ticket.publicationSeq != static_cast<Id>(i)) fifoOk = false;
				if (ticket.sceneEpoch != 7 || ticket.surfaceEpoch != 3) metaOk = false;
				if (i != 0 && ticket.frameId <= accepted[i - 1].frameId) fifoOk = false;
			}
			require(fifoOk, "fifo-order");
			require(endsOk, "receipt-ends");
			require(metaOk, "receipt-metadata");
			require(frontierOk && frontierAdvances == expectedSwapped, "last-delivered");
			require(stats.published == target, "stats-published");
			require(stats.receipts == target, "stats-receipts");
			require(stats.collected == target, "stats-collected");
			require(stats.outstanding == 0, "stats-outstanding");
			require(stats.cancelled == 0, "stats-cancelled");
			require(stats.abandoned == abandonedCount, "stats-abandoned");
			require(stats.acquired == target + abandonedCount, "stats-acquired");
			require(stats.swapped == expectedSwapped, "stats-swapped");
			require(stats.captured == expectedCaptured, "stats-captured");
			require(stats.failed == expectedFailed, "stats-failed");
			require(stats.maxOutstanding <= 2 && stats.maxQueueDepth <= 2, "stats-depth");
			require(expectedSwapped + expectedCaptured + expectedFailed == target, "end-partition");

			std::uint64_t digest = 1469598103934665603ull;
			for (const Ticket& ticket : accepted)
			{
				digest = mixDigest(digest, ticket.frameId);
				digest = mixDigest(digest, ticket.sceneEpoch);
				digest = mixDigest(digest, ticket.surfaceEpoch);
				digest = mixDigest(digest, ticket.publicationSeq);
			}
			for (const FrameReceipt& receipt : receipts)
			{
				digest = mixDigest(digest, receipt.ticket.frameId);
				digest = mixDigest(digest, static_cast<std::uint64_t>(receipt.end));
				digest = mixDigest(digest, receipt.statusOk ? 1ull : 0ull);
				digest = mixDigest(digest, receipt.hasSwapReturnedAtNs ? 1ull : 0ull);
				digest = mixDigest(digest, static_cast<std::uint64_t>(receipt.swapReturnedAtNs));
			}

			outcome.ok = firstFailure.empty();
			outcome.detail = firstFailure;
			outcome.digest = digest;
			outcome.abandoned = abandonedCount;
			outcome.swapped = expectedSwapped;
			outcome.captured = expectedCaptured;
			outcome.failed = expectedFailed;
			return outcome;
		}

		ScenarioOutcome scenarioOrdering()
		{
			Checker check;
			const std::size_t kTickets = 10000;
			const OrderingOutcome single1337 = runOrderingScenario(1337u, ExchangeMode::Single, kTickets);
			const OrderingOutcome single2468 = runOrderingScenario(2468u, ExchangeMode::Single, kTickets);
			const OrderingOutcome threaded1337 = runOrderingScenario(1337u, ExchangeMode::Threaded, kTickets);
			const OrderingOutcome threaded2468 = runOrderingScenario(2468u, ExchangeMode::Threaded, kTickets);
			const OrderingOutcome repeatThreaded1337 = runOrderingScenario(1337u, ExchangeMode::Threaded, kTickets);
			const OrderingOutcome repeatSingle2468 = runOrderingScenario(2468u, ExchangeMode::Single, kTickets);
			check(single1337.ok, "single-1337-completed");
			check(single2468.ok, "single-2468-completed");
			check(threaded1337.ok, "threaded-1337-completed");
			check(threaded2468.ok, "threaded-2468-completed");
			check(repeatThreaded1337.ok, "repeat-threaded-1337-completed");
			check(repeatSingle2468.ok, "repeat-single-2468-completed");
			check(single1337.digest == threaded1337.digest, "seed-1337-single-eq-threaded");
			check(single1337.digest == repeatThreaded1337.digest, "seed-1337-repeatable");
			check(single2468.digest == threaded2468.digest, "seed-2468-single-eq-threaded");
			check(single2468.digest == repeatSingle2468.digest, "seed-2468-repeatable");
			check(single1337.digest != single2468.digest, "seeds-differ");
			check(single1337.swapped == threaded1337.swapped && single1337.captured == threaded1337.captured && single1337.failed == threaded1337.failed && single1337.abandoned == threaded1337.abandoned, "seed-1337-same-outcomes");
			check(single2468.swapped == threaded2468.swapped && single2468.captured == threaded2468.captured && single2468.failed == threaded2468.failed && single2468.abandoned == threaded2468.abandoned, "seed-2468-same-outcomes");
			check(single1337.swapped > 0 && single1337.captured > 0 && single1337.failed > 0 && single1337.abandoned > 0, "seed-1337-mixed");
			check(single2468.swapped > 0 && single2468.captured > 0 && single2468.failed > 0 && single2468.abandoned > 0, "seed-2468-mixed");
			ScenarioOutcome outcome;
			outcome.ok = check.ok();
			outcome.observed = outcome.ok
				? "seeds=2,tickets=10000,modes=2,digestDeterministic=yes,fifo=yes,lastDelivered=Swapped-only"
				: check.token() + ":" + (single1337.ok ? "" : single1337.detail) + "," + (threaded1337.ok ? "" : threaded1337.detail) + "," + (threaded2468.ok ? "" : threaded2468.detail);
			return outcome;
		}

		// ---- T16/receipt-gap --------------------------------------------------

		ScenarioOutcome scenarioReceiptGap()
		{
			Checker check;
			Gate entered41;
			Gate release41;
			ExchangeConfig config;
			config.mode = ExchangeMode::Threaded;
			config.sceneEpoch = 41;
			config.surfaceEpoch = 1;
			config.firstFrameId = 40;
			config.firstPublicationSeq = 0;
			FrameExchange exchange(config, [&entered41, &release41](const FramePacket& packet, const Ticket& ticket, std::stop_token) -> ConsumerResult {
				if (packet.header.firstInput != ticket.frameId || !(packet.header.ticket == ticket))
					return failedResult("payload-mismatch");
				if (ticket.frameId == 41)
				{
					entered41.markEntered();
					if (!release41.waitUntil(deadlineAfterMs(5000))) return failedResult("gate-timeout");
				}
				return swappedResult(ticket);
			});
			std::vector<FrameReceipt> collected;
			auto harvest = [&collected, &exchange]() {
				std::vector<FrameReceipt> fresh = exchange.takeCollected();
				for (FrameReceipt& receipt : fresh) collected.push_back(std::move(receipt));
			};

			// 41: executing, blocked inside the gate.
			ExchangeResult<Lease> lease41 = exchange.tryAcquire();
			Ticket t41{};
			Ticket t42{};
			Ticket t43{};
			Ticket t44{};
			if (check(lease41.ok, "acquire-41"))
			{
				t41 = lease41.value.ticket();
				check(t41.frameId == 41 && t41.sceneEpoch == 41 && t41.publicationSeq == 0, "ticket-41");
				check(exchange.publish(std::move(lease41.value), makePacket(t41, 41)).ok, "publish-41");
				check(entered41.waitEnteredUntil(deadlineAfterMs(3000)), "executing-41");
			}
			// 42: queued Ready, then cancelled by an explicit scene-epoch change.
			ExchangeResult<Lease> lease42 = exchange.tryAcquire();
			if (check(lease42.ok, "acquire-42"))
			{
				t42 = lease42.value.ticket();
				check(t42.frameId == 42 && t42.sceneEpoch == 41 && t42.publicationSeq == 1, "ticket-42");
				check(exchange.publish(std::move(lease42.value), makePacket(t42, 42)).ok, "publish-42");
			}
			check(exchange.beginSceneEpoch(42, "test-replace").ok, "begin-scene-epoch");
			check(exchange.stats().cancelled == 1, "42-cancelled");
			// Nothing is collectable while 41 (the FIFO front) is still executing:
			// the cancelled receipt of 42 sits behind it and must not be skipped.
			check(!exchange.pollReceipt().has_value(), "42-not-visible-before-41");
			// drainThrough(T42) is a valid target but 41 blocks the FIFO front: the
			// drain times out and leaves every uncollected receipt in place.
			const QueueResult timedDrain = exchange.drainThrough(t42, deadlineAfterMs(30));
			check(!timedDrain.ok && timedDrain.code == QueueCode::Timeout, "drain-timeout");
			check(exchange.stats().outstanding == 2, "drain-timeout-no-side-effect");
			check(!exchange.pollReceipt().has_value(), "still-not-visible");
			// Invalid drain targets: an unknown frameId or a mismatched ticket for an
			// accepted frameId.
			Ticket unknown = t42;
			unknown.frameId += 100;
			const QueueResult drainUnknown = exchange.drainThrough(unknown, deadlineAfterMs(50));
			check(!drainUnknown.ok && drainUnknown.code == QueueCode::Invalid, "drain-unknown-invalid");
			Ticket wrongEpoch = t42;
			wrongEpoch.sceneEpoch = 99;
			const QueueResult drainWrongTicket = exchange.drainThrough(wrongEpoch, deadlineAfterMs(50));
			check(!drainWrongTicket.ok && drainWrongTicket.code == QueueCode::Invalid, "drain-wrong-ticket-invalid");
			// Release 41: draining through 42 collects both receipts in FIFO order.
			release41.signal();
			const QueueResult validDrain = exchange.drainThrough(t42, deadlineAfterMs(3000));
			check(validDrain.ok, "drain-valid");
			harvest();
			check(collected.size() == 2, "drain-collected-two");
			if (collected.size() >= 2)
			{
				check(collected[0].ticket == t41 && collected[0].end == FrameEnd::Swapped && collected[0].statusOk, "receipt-41-swapped");
				check(collected[1].ticket == t42 && collected[1].end == FrameEnd::Cancelled && !collected[1].statusOk, "receipt-42-cancelled");
				check(collected[1].status == "test-replace", "receipt-42-status");
			}
			// Repeating the drain for the same (last collected) ticket is legal and a
			// no-op.
			const QueueResult repeatDrain = exchange.drainThrough(t42, deadlineAfterMs(50));
			check(repeatDrain.ok, "drain-repeat-ok");
			harvest();
			check(collected.size() == 2 && exchange.stats().collected == 2, "drain-repeat-noop");
			// 43: reserved in the new epoch, abandoned without publish. It consumes a
			// frameId but not a publication sequence number.
			ExchangeResult<Lease> lease43 = exchange.tryAcquire();
			if (check(lease43.ok, "acquire-43"))
			{
				t43 = lease43.value.ticket();
				check(t43.frameId == 43 && t43.sceneEpoch == 42 && t43.publicationSeq == t42.publicationSeq + 1, "ticket-43-reserves-seq");
				exchange.abandon(std::move(lease43.value));
			}
			// 44: accepted in the new epoch with the publication sequence that the
			// abandoned reservation gave back; pollReceipt returns it next.
			ExchangeResult<Lease> lease44 = exchange.tryAcquire();
			if (check(lease44.ok, "acquire-44"))
			{
				t44 = lease44.value.ticket();
				check(t44.frameId == 44 && t44.sceneEpoch == 42 && t44.publicationSeq == 2, "ticket-44-new-epoch");
				check(exchange.publish(std::move(lease44.value), makePacket(t44, 44)).ok, "publish-44");
			}
			const Deadline until = deadlineAfterMs(3000);
			while (collected.size() < 3 && Clock::now() < until)
			{
				exchange.pollReceipt();
				harvest();
				if (collected.size() < 3) std::this_thread::yield();
			}
			check(collected.size() == 3, "poll-receipt-44");
			if (collected.size() >= 3)
			{
				check(collected[2].ticket == t44 && collected[2].end == FrameEnd::Swapped && collected[2].statusOk, "receipt-44-swapped");
				check(collected[2].ticket.sceneEpoch == 42, "receipt-44-epoch");
			}
			// 42 is no longer the last collected ticket, so it is no longer drainable.
			const QueueResult drainArchived = exchange.drainThrough(t42, deadlineAfterMs(50));
			check(!drainArchived.ok && drainArchived.code == QueueCode::Invalid, "drain-archived-invalid");
			// 43 was reserved but never accepted: its ticket is not drainable either.
			const QueueResult drainNeverAccepted = exchange.drainThrough(t43, deadlineAfterMs(50));
			check(!drainNeverAccepted.ok && drainNeverAccepted.code == QueueCode::Invalid, "drain-never-accepted-invalid");
			check(exchange.join().ok, "join");
			const std::vector<Ticket> accepted = exchange.acceptedTickets();
			check(accepted.size() == 3 && accepted[0] == t41 && accepted[1] == t42 && accepted[2] == t44, "accepted-order");
			const ExchangeStats stats = exchange.stats();
			check(stats.published == 3 && stats.receipts == 3 && stats.collected == 3 && stats.cancelled == 1 && stats.swapped == 2
				&& stats.failed == 0 && stats.abandoned == 1 && stats.outstanding == 0, "accounting");
			check(stats.invalidRejects == 4, "invalid-rejects");
			ScenarioOutcome outcome;
			outcome.ok = check.ok();
			outcome.observed = outcome.ok ? "order=41,42,44,42Behind41=hidden,drainTimeout=ok,drainInvalid=4,drainValid=ok,repeatDrain=ok,drainArchived=Invalid,drainNeverAccepted=Invalid" : check.token();
			return outcome;
		}

		ScenarioOutcome guarded(ScenarioOutcome (*scenario)())
		{
			try
			{
				return scenario();
			}
			catch (const std::exception& error)
			{
				ScenarioOutcome outcome;
				outcome.ok = false;
				outcome.observed = std::string("exception:") + error.what();
				return outcome;
			}
			catch (...)
			{
				ScenarioOutcome outcome;
				outcome.ok = false;
				outcome.observed = "exception:unknown";
				return outcome;
			}
		}
	}

	bool runFrameQueueVerification(const std::string& queueCase, const std::string& runId)
	{
		(void)runId;
		std::string caseId;
		std::string caseName;
		if (queueCase == "T15" || queueCase == "queue/capacity" || queueCase.rfind("T15/", 0) == 0)
		{
			caseId = "T15";
			caseName = "queue/capacity";
		}
		else if (queueCase == "T16" || queueCase == "queue/ordering" || queueCase.rfind("T16/", 0) == 0)
		{
			caseId = "T16";
			caseName = "queue/ordering";
		}
		else
		{
			// Unknown case: report a single failed FrameCheck line and return false.
			std::cout << "FrameCheck id=" << sanitizeObserved(queueCase) << " case=unknown execution=single passed=no\n";
			return false;
		}

		QueueSubcheckLog log;
		log.id = caseId;
		if (caseId == "T15")
		{
			// Subcheck order is part of the evidence contract.
			const std::pair<const char*, ScenarioOutcome (*)()> scenarios[] = {
				{ "capacity", &scenarioCapacity },
				{ "building-throw", &scenarioBuildingThrow },
				{ "stop-ready", &scenarioStopReady },
				{ "moved-from", &scenarioMovedFrom },
				{ "control-full", &scenarioControlFull },
				{ "consumer-throw", &scenarioConsumerThrow },
			};
			for (const auto& entry : scenarios)
			{
				const ScenarioOutcome outcome = guarded(entry.second);
				log.add(entry.first, outcome.ok, outcome.observed);
			}
			const bool passed = log.failed == 0;
			emitQueueStats(caseId, log, "failedChecks=0");
			emitQueueCheck(caseId, caseName, passed);
			return passed;
		}
		{
			const std::pair<const char*, ScenarioOutcome (*)()> scenarios[] = {
				{ "ordering", &scenarioOrdering },
				{ "receipt-gap", &scenarioReceiptGap },
			};
			for (const auto& entry : scenarios)
			{
				const ScenarioOutcome outcome = guarded(entry.second);
				log.add(entry.first, outcome.ok, outcome.observed);
			}
			const bool passed = log.failed == 0;
			emitQueueStats(caseId, log, "seeds=2,tickets=10000,modes=2");
			emitQueueCheck(caseId, caseName, passed);
			return passed;
		}
	}
}
