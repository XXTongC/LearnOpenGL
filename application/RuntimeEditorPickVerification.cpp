// M9-C (T18): editor frozen picking verification.
//
// Drives the real EditorInputRouter, EditorPicking frozen queries,
// RuntimeDisplayHistory record/pin/validate core and SelectionSetModel against
// a real FrameExchange in single and threaded execution. No assertion depends
// on wall-clock timing: the harness only bounds receipt polling to guard
// against a hang.
//
// T18 (`editor/pick`): press-pins-ticket, moving-hit, box-hit, stale-projection,
//   same-id-reuse, no-first-frame, miss-clears.

#include "RuntimeEditorPickVerification.h"

#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "../third_party/GLFW/glfw3.h"
#include "../engine/frame/FrameExchange.h"
#include "../engine/frame/FramePacket.h"
#include "../engine/frame/FrameTypes.h"
#include "../tools/editor/EditorInputRouter.h"
#include "../tools/editor/EditorPicking.h"
#include "../tools/editor/FrozenPick.h"
#include "../tools/editor/SelectionIdentity.h"
#include "RuntimeDisplayHistory.h"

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

	// Standard camera used by every scenario: view identity, orthographic
	// projection (-4..4, -3..3, near 1, far 6), candidates at world z = -2.
	// Content rect: (100,100) + 640x480, so
	//   worldX = (px - 420) / 80,   worldY = 3 - (py - 100) / 80.
	// One world unit is 80 pixels; a candidate is a 0.5 x 0.5 x 0.2 box.
	constexpr double kOriginX = 100.0;
	constexpr double kOriginY = 100.0;
	constexpr int kContentWidth = 640;
	constexpr int kContentHeight = 480;
	constexpr std::uint64_t kSceneEpoch = 11;
	constexpr std::uint64_t kSurfaceEpoch = 13;
	constexpr std::uint64_t kFirstFrameId = 40;
	constexpr std::uint64_t kFirstPublicationSeq = 0;
	constexpr std::int64_t kWaitTimeoutMs = 5000;

	constexpr float kPixelA = 420.0f; //  world (0.0, 0.0)   -> candidate A
	constexpr float kPixelB = 548.0f; //  world (1.6, 0.0)   -> candidate B
	constexpr float kPixelC = 292.0f; //  world (-1.6, 0.0)  -> candidate C
	constexpr float kRowY = 340.0f;   //  world y = 0.0
	constexpr float kMissY = 480.0f;  //  world y = -1.75 (no candidate)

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

	std::string sanitizeObserved(const std::string& text)
	{
		std::string out;
		out.reserve(text.size());
		for (const char character : text)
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
		if (out.size() > 360)
		{
			out.resize(360);
		}
		return out;
	}

	// Camera A04 standard projection.
	glm::mat4 standardProjection()
	{
		return glm::ortho(-4.0f, 4.0f, -3.0f, 3.0f, 1.0f, 6.0f);
	}

	// Camera A04 bump: same view, orthographic bounds unchanged, NDC x shifted
	// by +0.4. Under this matrix pixel 548 resolves world x 0.0 (A) instead of
	// world x 1.6 (B): the same pixel now hits a different object.
	glm::mat4 shiftedProjection()
	{
		return glm::translate(glm::mat4(1.0f), glm::vec3(0.4f, 0.0f, 0.0f)) * standardProjection();
	}

	void storeRowMajor(const glm::mat4& matrix, std::array<float, 16>& out)
	{
		for (int row = 0; row < 4; ++row)
		{
			for (int column = 0; column < 4; ++column)
			{
				out[static_cast<std::size_t>(row * 4 + column)] = matrix[column][row];
			}
		}
	}

	// Builds the displayed-frame snapshot for |stamp|. Ticket fields are filled
	// from the acquired ticket when the frame is delivered.
	GL_EDITOR::PickFrame makePickFrame(const Stamp& stamp, bool shifted)
	{
		GL_EDITOR::PickFrame frame;
		frame.valid = true;
		frame.documentGeneration = stamp.documentGeneration;
		frame.contentWidth = kContentWidth;
		frame.contentHeight = kContentHeight;
		frame.dpiScale = 1.0f;
		frame.contentRect.x = kOriginX;
		frame.contentRect.y = kOriginY;
		frame.contentRect.width = static_cast<double>(kContentWidth);
		frame.contentRect.height = static_cast<double>(kContentHeight);
		storeRowMajor(glm::mat4(1.0f), frame.viewMatrix);
		storeRowMajor(shifted ? shiftedProjection() : standardProjection(), frame.projectionMatrix);
		frame.contentKey = "t18-frozen-scene";
		frame.projectionVersion = stamp.projectionVersion;
		frame.sceneEpoch = kSceneEpoch;
		frame.surfaceEpoch = kSurfaceEpoch;
		frame.publicationSeq = 0;
		frame.stateRevision = stamp.stateRevision;
		frame.operationSerial = stamp.operationSerial;
		return frame;
	}

	// Live GT gate: the world state the GT is currently committed to.
	GL_RUNTIME::PickGateState gateFor(const Stamp& stamp)
	{
		GL_RUNTIME::PickGateState gate;
		gate.documentGeneration = stamp.documentGeneration;
		gate.stateRevision = stamp.stateRevision;
		gate.operationSerial = stamp.operationSerial;
		gate.projectionVersion = stamp.projectionVersion;
		gate.sceneEpoch = kSceneEpoch;
		gate.surfaceEpoch = kSurfaceEpoch;
		gate.firstSwapDelivered = true;
		gate.inputQuarantined = false;
		return gate;
	}

	struct ObjectSpec
	{
		std::uint64_t docId{ 0 };
		float worldX{ 0.0f };
		float worldY{ 0.0f };
	};

	struct WorldSet
	{
		std::vector<GL_EDITOR::FrozenPickCandidate> frozen;
		std::vector<GL_EDITOR::EditorPickCandidate> live;
	};

	// Builds the frozen candidates (sorted by hostOrder = declaration order) and
	// the matching live candidate list for one world content of |generation|.
	WorldSet buildWorld(std::uint64_t generation, const std::vector<ObjectSpec>& specs)
	{
		WorldSet world;
		for (std::size_t index = 0; index < specs.size(); ++index)
		{
			const ObjectSpec& spec = specs[index];
			GL_EDITOR::SelectionKey key;
			key.domain = GL_EDITOR::SelectionDomain::Scene;
			key.kind = GL_EDITOR::SelectionTargetKind::Object;
			key.documentGeneration = generation;
			key.nameSpace = "t18";
			key.docId = spec.docId;
			key.persistentId = "t18-" + std::to_string(spec.docId);
			key.serialId = 1000 + spec.docId;
			key.label = "T18-" + std::to_string(spec.docId);

			GL_EDITOR::FrozenPickCandidate frozen;
			frozen.key = key;
			frozen.hostOrder = static_cast<std::uint64_t>(index + 1);
			frozen.hasInstance = false;
			frozen.worldMatrix = glm::translate(glm::mat4(1.0f), glm::vec3(spec.worldX, spec.worldY, -2.0f));
			frozen.localBoundsMin = glm::vec3(-0.25f, -0.25f, -0.1f);
			frozen.localBoundsMax = glm::vec3(0.25f, 0.25f, 0.1f);
			world.frozen.push_back(frozen);

			GL_EDITOR::EditorPickCandidate live;
			live.key = key;
			live.worldMatrix = frozen.worldMatrix;
			live.localBoundsMin = frozen.localBoundsMin;
			live.localBoundsMax = frozen.localBoundsMax;
			world.live.push_back(live);
		}
		return world;
	}

	std::vector<std::uint64_t> orderedDocIds(const std::vector<GL_EDITOR::SelectionKey>& keys)
	{
		std::vector<std::uint64_t> ids;
		for (const GL_EDITOR::SelectionKey& key : keys)
		{
			ids.push_back(key.docId);
		}
		return ids;
	}

	std::string describeDocIds(const std::vector<std::uint64_t>& ids)
	{
		std::string out;
		for (std::size_t index = 0; index < ids.size(); ++index)
		{
			if (index != 0)
			{
				out += "+";
			}
			out += std::to_string(ids[index]);
		}
		return out.empty() ? std::string("none") : out;
	}

	// ---- real FrameExchange driver -----------------------------------------

	// Acquires, publishes and collects the receipt of one frame for one
	// DisplayHistory. The consumer returns a plain successful swap.
	class PickHarness
	{
	public:
		explicit PickHarness(bool threaded)
		{
			GL_FRAME::ExchangeConfig config;
			config.mode = threaded ? ExchangeMode::Threaded : ExchangeMode::Single;
			config.sceneEpoch = kSceneEpoch;
			config.surfaceEpoch = kSurfaceEpoch;
			config.controlCapacity = 4;
			config.firstFrameId = kFirstFrameId;
			config.firstPublicationSeq = kFirstPublicationSeq;
			exchange_ = std::make_unique<FrameExchange>(config, [](const FramePacket& packet, const Ticket& ticket, std::stop_token) -> GL_FRAME::ConsumerResult
			{
				(void)packet;
				(void)ticket;
				GL_FRAME::ConsumerResult result;
				result.end = FrameEnd::Swapped;
				result.statusOk = true;
				result.status = "swapped";
				return result;
			});
		}

		~PickHarness() { shutdown(); }

		PickHarness(const PickHarness&) = delete;
		PickHarness& operator=(const PickHarness&) = delete;

		void shutdown()
		{
			if (exchange_ == nullptr)
			{
				return;
			}
			exchange_->requestStop(GL_FRAME::StopReason::Shutdown);
			exchange_->join();
			exchange_.reset();
		}

		// Returns false and fills |error| on any exchange/history failure.
		bool deliver(GL_RUNTIME::DisplayHistory& history, const GL_EDITOR::PickFrame& frameIn, const Stamp& stamp,
			const std::vector<GL_EDITOR::FrozenPickCandidate>& candidates, GL_EDITOR::PickFrame* frameOut,
			Ticket* ticketOut, std::string* error)
		{
			GL_FRAME::ExchangeResult<GL_FRAME::Lease> acquired = exchange_->acquire(GL_FRAME::deadlineAfterMs(kWaitTimeoutMs));
			if (!acquired.ok)
			{
				*error = std::string("acquire_") + GL_FRAME::queueCodeName(acquired.code);
				return false;
			}
			GL_FRAME::Lease lease = std::move(acquired.value);
			const Ticket ticket = lease.ticket();

			GL_RUNTIME::PickRecord record;
			record.frame = frameIn;
			record.frame.frameId = ticket.frameId;
			record.frame.sceneEpoch = ticket.sceneEpoch;
			record.frame.surfaceEpoch = ticket.surfaceEpoch;
			record.frame.publicationSeq = ticket.publicationSeq;
			record.frame.documentGeneration = stamp.documentGeneration;
			record.frame.stateRevision = stamp.stateRevision;
			record.frame.operationSerial = stamp.operationSerial;
			record.frame.projectionVersion = stamp.projectionVersion;
			record.world = stamp;
			record.candidates = candidates;

			std::string addError;
			if (!history.addPending(ticket, record, &addError))
			{
				exchange_->abandon(std::move(lease));
				*error = "addPending_" + addError;
				return false;
			}

			FramePacket packet;
			packet.header.ticket = ticket;
			packet.header.world = stamp;
			packet.header.firstInput = ticket.frameId;
			packet.header.lastInput = ticket.frameId;
			packet.blocks = std::make_shared<const FrameBlocks>();
			packet.scene.full = true;
			packet.digest = ticket.frameId;
			GL_FRAME::ExchangeResult<Ticket> published = exchange_->publish(std::move(lease), std::move(packet));
			if (!published.ok)
			{
				*error = std::string("publish_") + GL_FRAME::queueCodeName(published.code);
				return false;
			}

			const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(kWaitTimeoutMs);
			for (;;)
			{
				std::optional<FrameReceipt> receipt = exchange_->pollReceipt();
				if (receipt.has_value())
				{
					if (receipt->ticket.frameId != ticket.frameId)
					{
						continue;
					}
					if (!history.deliver(*receipt))
					{
						*error = "deliver_retired";
						return false;
					}
					if (frameOut != nullptr)
					{
						*frameOut = record.frame;
					}
					if (ticketOut != nullptr)
					{
						*ticketOut = ticket;
					}
					return true;
				}
				if (std::chrono::steady_clock::now() >= deadline)
				{
					*error = "receipt_timeout";
					return false;
				}
				std::this_thread::sleep_for(std::chrono::milliseconds(1));
			}
		}

	private:
		std::unique_ptr<FrameExchange> exchange_;
	};

	// ---- GT-side selection resolver ----------------------------------------

	// Live resolver backed by the current generation's live candidates: maps a
	// frozen pick key to the live world in one whole-batch step. Stale keys
	// never resolve, so SelectionSetModel::apply keeps the previous selection.
	class LiveResolver final : public GL_EDITOR::SelectionResolver
	{
	public:
		explicit LiveResolver(const std::vector<GL_EDITOR::EditorPickCandidate>& live)
			: m_live(live)
		{
		}

		GL_EDITOR::ResolveResult resolve(const GL_EDITOR::SelectionKey& key, std::uint64_t currentGeneration) const override
		{
			GL_EDITOR::ResolveResult result;
			std::vector<GL_EDITOR::SelectionKey> resolved;
			std::string reason;
			if (GL_EDITOR::resolveFrozenKeysLive({ key }, m_live, currentGeneration, resolved, reason))
			{
				result.status = GL_EDITOR::ResolveStatus::Hit;
				return result;
			}
			result.reason = reason;
			if (reason == "ambiguous")
			{
				result.status = GL_EDITOR::ResolveStatus::Invalid;
			}
			else if (reason == "missing")
			{
				result.status = GL_EDITOR::ResolveStatus::Miss;
			}
			else
			{
				result.status = GL_EDITOR::ResolveStatus::Stale;
			}
			return result;
		}

	private:
		const std::vector<GL_EDITOR::EditorPickCandidate>& m_live;
	};

	struct PickAttempt
	{
		bool ok{ true };
		std::string failure;
		GL_EDITOR::EditorPointerEvent event{};
		GL_RUNTIME::PickRecord record{};
		GL_EDITOR::EditorPickResult pick{};
		GL_RUNTIME::PickGateResult gate{};
		GL_RUNTIME::PickPinResult pin{ GL_RUNTIME::PickPinResult::Invalid };
	};

	// One GT session: a real exchange, the display history, the input router,
	// and the selection model with its live candidate view.
	class GtSession
	{
	public:
		explicit GtSession(bool threaded)
			: harness(threaded)
		{
		}

		PickHarness harness;
		GL_RUNTIME::DisplayHistory history;
		GL_EDITOR::EditorInputRouter router;
		GL_EDITOR::SelectionSetModel selection{ 1 };
		std::vector<GL_EDITOR::EditorPickCandidate> live{};
		std::uint64_t serial{ 0 };

		void useCapture()
		{
			GL_EDITOR::EditorInputCaptureState capture;
			capture.uiCaptured = false;
			capture.windowFocused = true;
			capture.contentValid = true;
			capture.allowBoxSelection = true;
			router.setCaptureState(capture);
		}

		bool deliverFrame(const Stamp& stamp, bool shifted, const std::vector<GL_EDITOR::FrozenPickCandidate>& candidates,
			GL_EDITOR::PickFrame* delivered, Ticket* ticketOut, std::string* error)
		{
			const GL_EDITOR::PickFrame frame = makePickFrame(stamp, shifted);
			if (!harness.deliver(history, frame, stamp, candidates, delivered, ticketOut, error))
			{
				return false;
			}
			// The GT shows the frame it has just delivered: the router's current
			// pick frame advances together with the live record.
			router.capturePickFrame(*delivered);
			return true;
		}

		// A full viewport click on the GT path: press -> pin lastDelivered ->
		// release -> resolve the pick from the pinned record -> whole-batch gate
		// -> release the gesture. Selection is NOT touched here; the caller runs
		// applyPick() when the gate says the pick is authoritative.
		PickAttempt pickClick(double px, double py, int mods, const Stamp& gateStamp)
		{
			PickAttempt attempt;
			const GL_EDITOR::EditorMouseRouting down = router.onPointerDown(GL_EDITOR::EditorPointerButton::Left, px, py, mods);
			if (down.events.size() != 1 || down.events.front().action != GL_EDITOR::EditorPointerAction::PendingClickStarted)
			{
				attempt.ok = false;
				attempt.failure = "press_no_pending_click";
				return attempt;
			}
			const GL_EDITOR::EditorPointerEvent pending = down.events.front();
			attempt.pin = history.pinGesture(pending.gestureId, pending.frameId);
			if (attempt.pin != GL_RUNTIME::PickPinResult::Pinned)
			{
				attempt.ok = false;
				attempt.failure = "pin_not_pinned";
				router.cancel("pin_failed");
				return attempt;
			}
			const GL_EDITOR::EditorMouseRouting up = router.onPointerUp(GL_EDITOR::EditorPointerButton::Left, px, py, mods);
			const GL_EDITOR::EditorPointerEvent* completed = nullptr;
			for (const GL_EDITOR::EditorPointerEvent& event : up.events)
			{
				if (event.action == GL_EDITOR::EditorPointerAction::ClickCompleted)
				{
					completed = &event;
				}
			}
			if (completed == nullptr)
			{
				attempt.ok = false;
				attempt.failure = "release_no_click";
				return attempt;
			}
			attempt.event = *completed;
			const GL_RUNTIME::PickRecord* record = history.gestureRecord(pending.gestureId);
			if (record == nullptr)
			{
				attempt.ok = false;
				attempt.failure = "no_pinned_record";
				return attempt;
			}
			attempt.record = *record;
			GL_EDITOR::EditorPickRay ray;
			std::string rayError;
			if (!GL_EDITOR::buildPickRay(attempt.record.frame, static_cast<float>(px - kOriginX), static_cast<float>(py - kOriginY), ray, &rayError))
			{
				attempt.ok = false;
				attempt.failure = "ray_" + rayError;
				return attempt;
			}
			attempt.pick = GL_EDITOR::pickNearestFrozen(attempt.record.frame, ray, attempt.record.candidates,
				GL_EDITOR::EditorPickQuery{ attempt.record.frame.documentGeneration });
			attempt.gate = GL_RUNTIME::validatePickRecord(attempt.record, gateFor(gateStamp));
			history.releaseGesture(pending.gestureId);
			return attempt;
		}

		// Applies a completed click to the selection model through the GT gate.
		// Returns true only when the selection actually changed. Invalid/Stale
		// picks and stale gates keep the selection untouched; a plain miss
		// clears it, ctrl+miss keeps it.
		bool applyPick(const PickAttempt& attempt, int mods)
		{
			if (!attempt.ok || attempt.gate.status != GL_RUNTIME::PickGateStatus::Ok)
			{
				return false;
			}
			const bool ctrl = (mods & GLFW_MOD_CONTROL) != 0;
			if (attempt.pick.status == GL_EDITOR::ResolveStatus::Miss)
			{
				if (ctrl)
				{
					return false;
				}
				GL_EDITOR::SelectionIntent intent;
				intent.operation = GL_EDITOR::SelectionOperation::Clear;
				intent.source = GL_EDITOR::SelectionSource::Viewport;
				intent.generation = selection.generation();
				intent.eventSerial = ++serial;
				return selection.apply(intent, LiveResolver(live));
			}
			if (attempt.pick.status != GL_EDITOR::ResolveStatus::Hit || !attempt.pick.hit.has_value())
			{
				return false;
			}
			GL_EDITOR::SelectionIntent intent;
			intent.operation = ctrl ? GL_EDITOR::SelectionOperation::Toggle : GL_EDITOR::SelectionOperation::Replace;
			intent.source = GL_EDITOR::SelectionSource::Viewport;
			intent.generation = selection.generation();
			intent.eventSerial = ++serial;
			intent.key = attempt.pick.hit->key;
			return selection.apply(intent, LiveResolver(live));
		}
	};

	// ---- T18 subchecks ------------------------------------------------------

	// Press snapshots the delivered frame's ticket: the click completes at
	// release with the press-time frame even after a newer frame was delivered
	// while the press was pending, and the pick runs on the pinned record.
	bool runPressPinsTicket(bool threaded, std::string& observed)
	{
		Checker check;
		GtSession gt(threaded);
		gt.useCapture();
		const Stamp stamp{ 1, 7, 3, 1 };
		const WorldSet world41 = buildWorld(1, { { 101, 0.0f, 0.0f }, { 102, 1.6f, 0.0f }, { 103, -1.6f, 0.0f } });
		const WorldSet world42 = buildWorld(1, { { 101, 0.0f, 0.0f }, { 103, 1.6f, 0.0f }, { 102, 2.4f, 0.0f } });
		gt.live = world41.live;

		GL_EDITOR::PickFrame frame41;
		Ticket ticket41;
		std::string error;
		if (!gt.deliverFrame(stamp, false, world41.frozen, &frame41, &ticket41, &error))
		{
			observed = "deliver41_" + error;
			return false;
		}
		check.require(ticket41.frameId == 41 && ticket41.publicationSeq == 0, "first_ticket_41");
		check.require(gt.history.lastDeliveredFrameId() == 41, "delivered_41");
		check.require(gt.router.pickFrame().frameId == 41, "captured_41");

		// Press: frame 41 displayed -> PendingClickStarted carries its ticket and
		// a gesture id; the GT pins the delivered record for that gesture.
		const GL_EDITOR::EditorMouseRouting down = gt.router.onPointerDown(GL_EDITOR::EditorPointerButton::Left, kPixelA, kRowY, 0);
		check.require(down.events.size() == 1 && down.events.front().action == GL_EDITOR::EditorPointerAction::PendingClickStarted, "pending_click_started");
		if (down.events.empty())
		{
			observed = check.failure;
			return false;
		}
		const GL_EDITOR::EditorPointerEvent pending = down.events.front();
		check.require(pending.gestureId != 0, "gesture_id_minted");
		check.require(pending.frameId == 41 && pending.sceneEpoch == kSceneEpoch && pending.surfaceEpoch == kSurfaceEpoch && pending.publicationSeq == 0, "press_ticket_41");
		check.require(pending.stateRevision == 7 && pending.operationSerial == 3, "press_stamp");
		const GL_RUNTIME::PickPinResult pin = gt.history.pinGesture(pending.gestureId, pending.frameId);
		check.require(pin == GL_RUNTIME::PickPinResult::Pinned, "pin_pinned");
		check.require(gt.history.pinnedCount() == 1 && gt.history.gesturePinned(pending.gestureId), "gesture_pinned");
		check.require(gt.router.gestureActive() && gt.router.activeGestureId() == pending.gestureId, "router_gesture_active");
		check.require(gt.router.gestureFrame().frameId == 41, "router_gesture_frame_41");

		// Frame 42 is delivered while the press is still pending.
		GL_EDITOR::PickFrame frame42;
		Ticket ticket42;
		if (!gt.deliverFrame(stamp, false, world42.frozen, &frame42, &ticket42, &error))
		{
			observed = "deliver42_" + error;
			return false;
		}
		check.require(ticket42.frameId == 42 && ticket42.publicationSeq == 1, "second_ticket_42");
		check.require(gt.history.lastDeliveredFrameId() == 42, "delivered_42");
		check.require(gt.router.pickFrame().frameId == 42, "router_current_42");
		check.require(gt.router.gestureFrame().frameId == 41, "gesture_snapshot_41");
		check.require(gt.history.gesturePinned(pending.gestureId), "pin_survives_42");
		const GL_RUNTIME::PickRecord* pinned = gt.history.gestureRecord(pending.gestureId);
		check.require(pinned != nullptr && pinned->frame.frameId == 41, "pinned_record_41");
		check.require(gt.history.lastDelivered() != nullptr && gt.history.lastDelivered()->frame.frameId == 42, "last_delivered_42");

		// Release: the completed click carries the press-time gesture and ticket.
		const GL_EDITOR::EditorMouseRouting up = gt.router.onPointerUp(GL_EDITOR::EditorPointerButton::Left, kPixelA, kRowY, 0);
		const GL_EDITOR::EditorPointerEvent* click = nullptr;
		for (const GL_EDITOR::EditorPointerEvent& event : up.events)
		{
			if (event.action == GL_EDITOR::EditorPointerAction::ClickCompleted)
			{
				click = &event;
			}
		}
		check.require(click != nullptr, "click_completed");
		if (click == nullptr || pinned == nullptr)
		{
			observed = check.failure;
			return false;
		}
		check.require(click->gestureId == pending.gestureId, "click_same_gesture");
		check.require(click->frameId == 41 && click->publicationSeq == 0 && click->sceneEpoch == kSceneEpoch && click->surfaceEpoch == kSurfaceEpoch, "click_ticket_41");
		check.require(click->stateRevision == 7 && click->operationSerial == 3, "click_stamp");

		// The pinned value's matrices/bounds are frame 41's, and the pick runs
		// only against the pinned candidates: pixel A -> A (101), not frame 42's
		// content (which put 103 at that world position).
		GL_EDITOR::EditorPickRay ray;
		std::string rayError;
		bool hitA = false;
		if (GL_EDITOR::buildPickRay(pinned->frame, static_cast<float>(kPixelA - kOriginX), static_cast<float>(kRowY - kOriginY), ray, &rayError))
		{
			const GL_EDITOR::EditorPickResult pick = GL_EDITOR::pickNearestFrozen(pinned->frame, ray, pinned->candidates, GL_EDITOR::EditorPickQuery{ 1 });
			hitA = pick.status == GL_EDITOR::ResolveStatus::Hit && pick.hit.has_value() && pick.hit->key.docId == 101 && pick.hit->key.documentGeneration == 1;
			check.require(hitA, "pinned_pick_hits_101");
		}
		else
		{
			check.require(false, "ray_built");
		}
		gt.history.releaseGesture(pending.gestureId);
		check.require(gt.router.state() == GL_EDITOR::EditorInputRouterState::Idle, "router_idle");
		check.require(!gt.router.gestureActive() && gt.router.gestureCount() == 1, "gesture_finished");

		observed = "press_frame41_pub0,frame42_delivered,pinned_record_frame41,click_ticket_frame41,hit_101";
		return check.ok;
	}

	// A press is pinned to the frame that was displayed at press time; the
	// content delivered while the press was pending does not change what the
	// click hits (pixel B -> B 102 in the pinned snapshot; frame 42's content
	// has moved B away, so the same pixel would miss/other there).
	bool runMovingHit(bool threaded, std::string& observed)
	{
		Checker check;
		GtSession gt(threaded);
		gt.useCapture();
		const Stamp stamp{ 1, 7, 3, 1 };
		const WorldSet world41 = buildWorld(1, { { 101, 0.0f, 0.0f }, { 102, 1.6f, 0.0f }, { 103, -1.6f, 0.0f } });
		const WorldSet world42 = buildWorld(1, { { 101, 0.0f, 0.0f }, { 103, -1.6f, 0.0f }, { 102, 2.4f, 0.0f } });
		gt.live = world41.live;

		GL_EDITOR::PickFrame frame41;
		Ticket ticket41;
		std::string error;
		if (!gt.deliverFrame(stamp, false, world41.frozen, &frame41, &ticket41, &error))
		{
			observed = "deliver41_" + error;
			return false;
		}

		// Press at pixel B while frame 41 is displayed.
		const GL_EDITOR::EditorMouseRouting down = gt.router.onPointerDown(GL_EDITOR::EditorPointerButton::Left, kPixelB, kRowY, 0);
		check.require(down.events.size() == 1 && down.events.front().action == GL_EDITOR::EditorPointerAction::PendingClickStarted, "pending_click_started");
		if (down.events.empty())
		{
			observed = check.failure;
			return false;
		}
		const GL_EDITOR::EditorPointerEvent pending = down.events.front();
		check.require(pending.frameId == 41, "press_frame_41");
		const GL_RUNTIME::PickPinResult pin = gt.history.pinGesture(pending.gestureId, pending.frameId);
		check.require(pin == GL_RUNTIME::PickPinResult::Pinned, "pin_pinned");

		// Different content is delivered before the user releases the button:
		// B is moved from world 1.6 to world 2.4 in frame 42.
		GL_EDITOR::PickFrame frame42;
		Ticket ticket42;
		if (!gt.deliverFrame(stamp, false, world42.frozen, &frame42, &ticket42, &error))
		{
			observed = "deliver42_" + error;
			return false;
		}
		check.require(gt.history.lastDeliveredFrameId() == 42, "delivered_42");

		const GL_EDITOR::EditorMouseRouting up = gt.router.onPointerUp(GL_EDITOR::EditorPointerButton::Left, kPixelB, kRowY, 0);
		const GL_EDITOR::EditorPointerEvent* click = nullptr;
		for (const GL_EDITOR::EditorPointerEvent& event : up.events)
		{
			if (event.action == GL_EDITOR::EditorPointerAction::ClickCompleted)
			{
				click = &event;
			}
		}
		check.require(click != nullptr, "click_completed");
		if (click == nullptr)
		{
			observed = check.failure;
			return false;
		}
		check.require(click->frameId == 41 && click->gestureId == pending.gestureId, "click_frame_41");
		const GL_RUNTIME::PickRecord* pinned = gt.history.gestureRecord(pending.gestureId);
		check.require(pinned != nullptr && pinned->frame.frameId == 41, "pinned_record_41");
		if (pinned == nullptr)
		{
			observed = check.failure;
			return false;
		}

		GL_EDITOR::EditorPickRay ray;
		std::string rayError;
		if (!GL_EDITOR::buildPickRay(pinned->frame, static_cast<float>(kPixelB - kOriginX), static_cast<float>(kRowY - kOriginY), ray, &rayError))
		{
			observed = "ray_" + rayError;
			return false;
		}
		const GL_EDITOR::EditorPickResult pick = GL_EDITOR::pickNearestFrozen(pinned->frame, ray, pinned->candidates, GL_EDITOR::EditorPickQuery{ 1 });
		const bool hitB = pick.status == GL_EDITOR::ResolveStatus::Hit && pick.hit.has_value() && pick.hit->key.docId == 102;
		check.require(hitB, "pinned_pick_hits_102");

		// Counter-proof: the same pixel evaluated against the frame that arrived
		// later sees the moved content and finds nothing there.
		GL_EDITOR::EditorPickRay ray42;
		std::string ray42Error;
		bool frame42Miss = false;
		if (GL_EDITOR::buildPickRay(frame42, static_cast<float>(kPixelB - kOriginX), static_cast<float>(kRowY - kOriginY), ray42, &ray42Error))
		{
			const GL_EDITOR::EditorPickResult pick42 = GL_EDITOR::pickNearestFrozen(frame42, ray42, world42.frozen, GL_EDITOR::EditorPickQuery{ 1 });
			frame42Miss = pick42.status == GL_EDITOR::ResolveStatus::Miss;
			check.require(frame42Miss, "frame42_same_pixel_miss");
		}

		// The world stamps did not advance, so the pin passes the whole-batch
		// gate and the live resolution accepts the pinned key.
		const GL_RUNTIME::PickGateResult gate = GL_RUNTIME::validatePickRecord(*pinned, gateFor(stamp));
		check.require(gate.status == GL_RUNTIME::PickGateStatus::Ok, "gate_ok");
		PickAttempt attempt;
		attempt.pick = pick;
		attempt.gate = gate;
		const bool changed = gt.applyPick(attempt, 0);
		check.require(changed, "selection_changed");
		check.require(gt.selection.selectionCount() == 1 && gt.selection.snapshot().orderedKeys[0].docId == 102 && gt.selection.snapshot().orderedKeys[0].documentGeneration == 1, "selection_102");
		check.require(gt.selection.notificationCount() == 1, "one_notification");
		gt.history.releaseGesture(pending.gestureId);

		observed = "press_frame41,pinned_hit_102,frame42_same_pixel_miss,selection_102";
		return check.ok;
	}

	// A box drag is pinned to the press-time frame as one gesture. The box
	// resolves against the pinned frozen candidates (A,C), not against the
	// content delivered while the drag was in progress (A,B); the whole batch
	// is applied in one outer batch with a single notification.
	bool runBoxHit(bool threaded, std::string& observed)
	{
		Checker check;
		GtSession gt(threaded);
		gt.useCapture();
		const Stamp stamp{ 1, 7, 3, 1 };
		const WorldSet world41 = buildWorld(1, { { 101, 0.0f, 0.0f }, { 102, 1.6f, 0.0f }, { 103, -1.6f, 0.0f } });
		const WorldSet world42 = buildWorld(1, { { 101, 0.0f, 0.0f }, { 102, 0.5f, 0.0f }, { 103, 2.0f, 0.0f } });
		gt.live = world41.live;

		GL_EDITOR::PickFrame frame41;
		Ticket ticket41;
		std::string error;
		if (!gt.deliverFrame(stamp, false, world41.frozen, &frame41, &ticket41, &error))
		{
			observed = "deliver41_" + error;
			return false;
		}

		// Shift+press arms the box; the rect covers world x [-3.5, 0.625],
		// y [-0.625, 0.625]: candidate A (101) and C (103) are inside, B (102)
		// is outside.
		const double boxX = 140.0;
		const double boxY = 290.0;
		const double boxX2 = 470.0;
		const double boxY2 = 390.0;
		const GL_EDITOR::EditorMouseRouting down = gt.router.onPointerDown(GL_EDITOR::EditorPointerButton::Left, boxX, boxY, GLFW_MOD_SHIFT);
		check.require(down.events.size() == 1 && down.events.front().action == GL_EDITOR::EditorPointerAction::PendingClickStarted, "pending_click_started");
		if (down.events.empty())
		{
			observed = check.failure;
			return false;
		}
		const GL_EDITOR::EditorPointerEvent pending = down.events.front();
		check.require(pending.frameId == 41, "press_frame_41");
		const GL_RUNTIME::PickPinResult pin = gt.history.pinGesture(pending.gestureId, pending.frameId);
		check.require(pin == GL_RUNTIME::PickPinResult::Pinned, "pin_pinned");

		const GL_EDITOR::EditorCursorRouting move1 = gt.router.onPointerMove(300.0, 340.0);
		check.require(move1.events.empty(), "move_no_camera_event");
		check.require(gt.router.state() == GL_EDITOR::EditorInputRouterState::BoxDrag, "state_box_drag");
		const GL_EDITOR::EditorCursorRouting move2 = gt.router.onPointerMove(boxX2, boxY2);
		check.require(move2.events.empty(), "move2_no_event");

		// Frame 42 arrives mid-drag with different content (B now at 0.5, 103 at
		// 2.0): the rectangle would cover A and B there.
		GL_EDITOR::PickFrame frame42;
		Ticket ticket42;
		if (!gt.deliverFrame(stamp, false, world42.frozen, &frame42, &ticket42, &error))
		{
			observed = "deliver42_" + error;
			return false;
		}
		check.require(gt.router.state() == GL_EDITOR::EditorInputRouterState::BoxDrag, "still_box_drag");
		check.require(gt.router.gestureFrame().frameId == 41, "gesture_frame_41");

		const GL_EDITOR::EditorMouseRouting up = gt.router.onPointerUp(GL_EDITOR::EditorPointerButton::Left, boxX2, boxY2, GLFW_MOD_SHIFT);
		const GL_EDITOR::EditorPointerEvent* box = nullptr;
		for (const GL_EDITOR::EditorPointerEvent& event : up.events)
		{
			if (event.action == GL_EDITOR::EditorPointerAction::BoxCompleted)
			{
				box = &event;
			}
		}
		check.require(box != nullptr, "box_completed");
		if (box == nullptr)
		{
			observed = check.failure;
			return false;
		}
		check.require(box->gestureId == pending.gestureId, "box_same_gesture");
		check.require(box->frameId == 41 && box->publicationSeq == 0, "box_ticket_frame_41");
		check.require(box->box.x == boxX && box->box.y == boxY && box->box.width == (boxX2 - boxX) && box->box.height == (boxY2 - boxY), "box_rect");

		const GL_RUNTIME::PickRecord* pinned = gt.history.gestureRecord(pending.gestureId);
		check.require(pinned != nullptr && pinned->frame.frameId == 41, "pinned_record_41");
		const GL_RUNTIME::PickRecord* delivered42 = gt.history.lastDelivered();
		check.require(delivered42 != nullptr && delivered42->frame.frameId == 42, "delivered_42");
		if (pinned == nullptr || delivered42 == nullptr)
		{
			observed = check.failure;
			return false;
		}

		const GL_EDITOR::EditorFrozenBoxPickResult pinnedBox = GL_EDITOR::pickBoxFrozen(pinned->frame, box->box, pinned->candidates);
		const GL_EDITOR::EditorFrozenBoxPickResult movedBox = GL_EDITOR::pickBoxFrozen(delivered42->frame, box->box, delivered42->candidates);
		const std::vector<std::uint64_t> pinnedIds = orderedDocIds(pinnedBox.keys);
		const std::vector<std::uint64_t> movedIds = orderedDocIds(movedBox.keys);
		check.require(pinnedBox.status == GL_EDITOR::ResolveStatus::Hit && pinnedIds.size() == 2 && pinnedIds[0] == 101 && pinnedIds[1] == 103, "pinned_box_101_103");
		check.require(movedBox.status == GL_EDITOR::ResolveStatus::Hit && movedIds.size() == 2 && movedIds[0] == 101 && movedIds[1] == 102, "frame42_box_101_102");

		const GL_RUNTIME::PickGateResult gate = GL_RUNTIME::validatePickRecord(*pinned, gateFor(stamp));
		check.require(gate.status == GL_RUNTIME::PickGateStatus::Ok, "gate_ok");

		// Whole-batch live resolution + one outer selection batch.
		std::vector<GL_EDITOR::SelectionKey> resolved;
		std::string reason;
		check.require(GL_EDITOR::resolveFrozenKeysLive(pinnedBox.keys, world41.live, 1, resolved, reason), "keys_resolve");
		check.require(resolved.size() == 2, "resolved_2");
		const std::size_t notificationsBefore = gt.selection.notificationCount();
		gt.selection.beginBatch();
		for (std::size_t index = 0; index < pinnedBox.keys.size(); ++index)
		{
			GL_EDITOR::SelectionIntent intent;
			intent.operation = index == 0 ? GL_EDITOR::SelectionOperation::Replace : GL_EDITOR::SelectionOperation::Toggle;
			intent.source = GL_EDITOR::SelectionSource::Viewport;
			intent.generation = gt.selection.generation();
			intent.eventSerial = ++gt.serial;
			intent.key = pinnedBox.keys[index];
			gt.selection.apply(intent, LiveResolver(world41.live));
		}
		gt.selection.endBatch();
		const std::vector<std::uint64_t> selected = orderedDocIds(gt.selection.snapshot().orderedKeys);
		check.require(gt.selection.selectionCount() == 2 && selected.size() == 2 && selected[0] == 101 && selected[1] == 103, "selection_101_103");
		check.require(gt.selection.notificationCount() == notificationsBefore + 1, "single_notification");
		gt.history.releaseGesture(pending.gestureId);

		observed = "pinned_box_" + describeDocIds(pinnedIds) + ",frame42_box_" + describeDocIds(movedIds) + ",selection_" + describeDocIds(selected) + ",notifications_1";
		return check.ok;
	}

	// Camera version recheck: the old frame's record passes the gate only while
	// the projection version is unchanged. After the projection bumps, the old
	// record is rejected ("projection-version") even though its old-matrix pick
	// at pixel B would hit B (102) != the current selection; the selection is
	// kept. The same pixel on the new frame (new matrix) hits A (101) and is
	// applied.
	bool runStaleProjection(bool threaded, std::string& observed)
	{
		Checker check;
		GtSession gt(threaded);
		gt.useCapture();
		const Stamp oldStamp{ 1, 7, 3, 1 };
		const Stamp newStamp{ 1, 7, 3, 2 };
		const WorldSet world = buildWorld(1, { { 101, 0.0f, 0.0f }, { 102, 1.6f, 0.0f }, { 103, -1.6f, 0.0f } });
		gt.live = world.live;

		GL_EDITOR::PickFrame frame41;
		Ticket ticket41;
		std::string error;
		if (!gt.deliverFrame(oldStamp, false, world.frozen, &frame41, &ticket41, &error))
		{
			observed = "deliver41_" + error;
			return false;
		}

		// Click C on the old projection: pixel C -> world (-1.6, 0) -> C (103).
		const PickAttempt first = gt.pickClick(kPixelC, kRowY, 0, oldStamp);
		if (!first.ok)
		{
			observed = "first_" + first.failure;
			return false;
		}
		check.require(first.pick.status == GL_EDITOR::ResolveStatus::Hit && first.pick.hit.has_value() && first.pick.hit->key.docId == 103, "old_click_hits_103");
		check.require(first.gate.status == GL_RUNTIME::PickGateStatus::Ok, "old_gate_ok");
		const bool firstApplied = gt.applyPick(first, 0);
		check.require(firstApplied, "first_applied");
		check.require(gt.selection.selectionCount() == 1 && gt.selection.snapshot().orderedKeys[0].docId == 103 && gt.selection.snapshot().selectionVersion == 1 && gt.selection.notificationCount() == 1, "selection_103_v1");
		const GL_RUNTIME::PickRecord record41 = *gt.history.lastDelivered();
		check.require(record41.frame.frameId == 41 && record41.frame.projectionVersion == 1, "record41_projection_1");

		// Projection bump: frame 42 is delivered with the shifted matrix and
		// projectionVersion 2; the world stamps otherwise stay compatible.
		GL_EDITOR::PickFrame frame42;
		Ticket ticket42;
		if (!gt.deliverFrame(newStamp, true, world.frozen, &frame42, &ticket42, &error))
		{
			observed = "deliver42_" + error;
			return false;
		}
		check.require(frame42.projectionVersion == 2, "frame42_projection_2");

		// Old record under the new gate: the whole-batch recheck rejects it.
		const GL_RUNTIME::PickGateResult staleGate = GL_RUNTIME::validatePickRecord(record41, gateFor(newStamp));
		check.require(staleGate.status == GL_RUNTIME::PickGateStatus::StalePick && staleGate.reason == "projection-version", "old_record_stale_projection");
		// Old-matrix pick at pixel B (world 1.6) would have selected B (102), a
		// different object than the current selection (103): the rejection is
		// what keeps the selection unchanged.
		GL_EDITOR::EditorPickRay oldRay;
		std::string rayError;
		bool oldHitB = false;
		if (GL_EDITOR::buildPickRay(record41.frame, static_cast<float>(kPixelB - kOriginX), static_cast<float>(kRowY - kOriginY), oldRay, &rayError))
		{
			const GL_EDITOR::EditorPickResult oldPick = GL_EDITOR::pickNearestFrozen(record41.frame, oldRay, record41.candidates, GL_EDITOR::EditorPickQuery{ 1 });
			oldHitB = oldPick.status == GL_EDITOR::ResolveStatus::Hit && oldPick.hit.has_value() && oldPick.hit->key.docId == 102;
			check.require(oldHitB, "old_matrix_pixelB_hits_102");
		}
		check.require(!GL_EDITOR::sameSelectionIdentity(gt.selection.snapshot().orderedKeys[0], record41.candidates[1].key), "old_pick_differs_from_selection");
		// GT stale handling: gate StalePick -> the pick result is not applied.
		PickAttempt staleAttempt;
		staleAttempt.gate = staleGate;
		staleAttempt.pick = GL_EDITOR::EditorPickResult{};
		staleAttempt.pick.status = GL_EDITOR::ResolveStatus::Hit;
		staleAttempt.pick.hit = GL_EDITOR::EditorPickHit{ record41.candidates[1].key, 0.2f };
		const bool staleApplied = gt.applyPick(staleAttempt, 0);
		check.require(!staleApplied, "stale_pick_not_applied");
		check.require(gt.selection.selectionCount() == 1 && gt.selection.snapshot().orderedKeys[0].docId == 103 && gt.selection.snapshot().selectionVersion == 1 && gt.selection.notificationCount() == 1, "selection_kept_103_v1");

		// Same pixel (B) on the new frame: the shifted matrix resolves world
		// 0.0 -> A (101), and the new gate accepts it.
		const PickAttempt second = gt.pickClick(kPixelB, kRowY, 0, newStamp);
		if (!second.ok)
		{
			observed = "second_" + second.failure;
			return false;
		}
		check.require(second.event.frameId == 42 && second.event.publicationSeq == 1, "click_frame_42");
		check.require(second.record.frame.projectionVersion == 2, "record42_projection_2");
		check.require(second.pick.status == GL_EDITOR::ResolveStatus::Hit && second.pick.hit.has_value() && second.pick.hit->key.docId == 101, "new_click_hits_101");
		check.require(second.gate.status == GL_RUNTIME::PickGateStatus::Ok, "new_gate_ok");
		const bool secondApplied = gt.applyPick(second, 0);
		check.require(secondApplied, "second_applied");
		check.require(gt.selection.selectionCount() == 1 && gt.selection.snapshot().orderedKeys[0].docId == 101 && gt.selection.snapshot().selectionVersion == 2 && gt.selection.notificationCount() == 2, "selection_101_v2");

		observed = "old_matrix_B_hit_102_stale_projection_kept_103,new_matrix_B_hit_101_applied";
		return check.ok;
	}

	// Reload with the same docIds reused: after the generation bump the old
	// record is stale ("document-generation"), old keys never resolve against
	// the new live world ("old-generation"), and a fresh click on the new frame
	// picks the new generation's objects. docId 102 now denotes a different
	// object at a different place; selecting it yields a gen-2 key that is not
	// the same identity as the old gen-1 key.
	bool runSameIdReuse(bool threaded, std::string& observed)
	{
		Checker check;
		GtSession gt(threaded);
		gt.useCapture();
		const Stamp oldStamp{ 1, 7, 3, 1 };
		const Stamp newStamp{ 2, 7, 3, 1 };
		const WorldSet world1 = buildWorld(1, { { 101, 0.0f, 0.0f }, { 102, 1.6f, 0.0f }, { 103, -1.6f, 0.0f } });
		// Same docIds, reused in generation 2: 102 moves to world -1.6 and 103
		// moves to world 1.6.
		const WorldSet world2 = buildWorld(2, { { 101, 0.0f, 0.0f }, { 103, 1.6f, 0.0f }, { 102, -1.6f, 0.0f } });
		gt.live = world1.live;

		GL_EDITOR::PickFrame frame41;
		Ticket ticket41;
		std::string error;
		if (!gt.deliverFrame(oldStamp, false, world1.frozen, &frame41, &ticket41, &error))
		{
			observed = "deliver41_" + error;
			return false;
		}
		const PickAttempt before = gt.pickClick(kPixelB, kRowY, 0, oldStamp);
		if (!before.ok)
		{
			observed = "old_" + before.failure;
			return false;
		}
		check.require(before.pick.status == GL_EDITOR::ResolveStatus::Hit && before.pick.hit.has_value() && before.pick.hit->key.docId == 102 && before.pick.hit->key.documentGeneration == 1, "old_click_hits_102_gen1");
		check.require(before.gate.status == GL_RUNTIME::PickGateStatus::Ok && gt.applyPick(before, 0), "old_applied");
		check.require(gt.selection.selectionCount() == 1 && gt.selection.snapshot().orderedKeys[0].docId == 102 && gt.selection.snapshot().orderedKeys[0].documentGeneration == 1 && gt.selection.snapshot().selectionVersion == 1, "selection_102_gen1");
		const GL_RUNTIME::PickRecord record41 = *gt.history.lastDelivered();
		const GL_EDITOR::SelectionKey oldKey = record41.candidates[1].key;
		check.require(oldKey.docId == 102 && oldKey.documentGeneration == 1, "old_key_102_gen1");

		// Reload: generation 2, the selection is re-based (cleared) by the GT.
		gt.router.setDocumentGeneration(2);
		gt.selection.setGeneration(2, GL_EDITOR::SelectionSource::Reload);
		check.require(gt.selection.generation() == 2 && gt.selection.selectionCount() == 0, "selection_rebased_gen2");
		const std::uint64_t versionAfterReload = gt.selection.snapshot().selectionVersion;
		const std::size_t notificationsAfterReload = gt.selection.notificationCount();
		gt.live = world2.live;

		GL_EDITOR::PickFrame frame42;
		Ticket ticket42;
		if (!gt.deliverFrame(newStamp, false, world2.frozen, &frame42, &ticket42, &error))
		{
			observed = "deliver42_" + error;
			return false;
		}
		check.require(frame42.frameId == 42 && frame42.documentGeneration == 2, "frame42_gen2");

		// The old record is stale across the reload.
		const GL_RUNTIME::PickGateResult staleGate = GL_RUNTIME::validatePickRecord(record41, gateFor(newStamp));
		check.require(staleGate.status == GL_RUNTIME::PickGateStatus::StalePick && staleGate.reason == "document-generation", "old_record_stale_document_generation");
		PickAttempt staleRecordAttempt;
		staleRecordAttempt.pick.status = GL_EDITOR::ResolveStatus::Hit;
		staleRecordAttempt.pick.hit = GL_EDITOR::EditorPickHit{ record41.candidates[1].key, 0.2f };
		staleRecordAttempt.gate = staleGate;
		const bool oldRecordApplied = gt.applyPick(staleRecordAttempt, 0);
		check.require(!oldRecordApplied, "old_record_not_applied");

		// Old key against the new live world: whole-batch resolve rejects it.
		std::vector<GL_EDITOR::SelectionKey> resolved;
		std::string reason;
		const bool oldResolved = GL_EDITOR::resolveFrozenKeysLive({ oldKey }, world2.live, 2, resolved, reason);
		check.require(!oldResolved && reason == "old-generation" && resolved.empty(), "old_key_old_generation");
		// Same numeric id 102 exists in gen 2, at the other side of the scene;
		// it is a different key and only resolves through its gen-2 identity.
		const GL_EDITOR::SelectionKey newKey102 = world2.frozen[2].key;
		check.require(newKey102.docId == 102 && newKey102.documentGeneration == 2, "new_key_102_gen2");
		std::vector<GL_EDITOR::SelectionKey> resolved102;
		std::string reason102;
		check.require(GL_EDITOR::resolveFrozenKeysLive({ newKey102 }, world2.live, 2, resolved102, reason102) && resolved102.size() == 1 && resolved102[0].docId == 102 && resolved102[0].documentGeneration == 2, "new_key_resolves");
		check.require(!GL_EDITOR::sameSelectionIdentity(oldKey, resolved102[0]), "same_id_not_same_identity");

		// Fresh click on the new frame at pixel B -> world 1.6 -> 103 gen 2.
		const PickAttempt reloaded = gt.pickClick(kPixelB, kRowY, 0, newStamp);
		if (!reloaded.ok)
		{
			observed = "reloaded_" + reloaded.failure;
			return false;
		}
		check.require(reloaded.event.frameId == 42, "reloaded_event_frame_42");
		check.require(reloaded.record.frame.documentGeneration == 2, "reloaded_record_gen2");
		check.require(reloaded.pick.status == GL_EDITOR::ResolveStatus::Hit && reloaded.pick.hit.has_value() && reloaded.pick.hit->key.docId == 103 && reloaded.pick.hit->key.documentGeneration == 2, "reloaded_click_hits_103_gen2");
		check.require(reloaded.gate.status == GL_RUNTIME::PickGateStatus::Ok, "reloaded_gate_ok");
		const bool reloadedApplied = gt.applyPick(reloaded, 0);
		check.require(reloadedApplied, "reloaded_applied");
		check.require(gt.selection.selectionCount() == 1 && gt.selection.snapshot().orderedKeys[0].docId == 103 && gt.selection.snapshot().orderedKeys[0].documentGeneration == 2, "selection_103_gen2");
		const std::uint64_t versionAfterReloadedClick = gt.selection.snapshot().selectionVersion;
		const std::size_t notificationsAfterReloadedClick = gt.selection.notificationCount();
		check.require(versionAfterReloadedClick > versionAfterReload && notificationsAfterReloadedClick == notificationsAfterReload + 1, "reloaded_notified_once");

		// A stale key smuggled into a gen-2 intent: the resolver says Stale, the
		// selection model keeps the selection, no version/notification moves.
		{
			GL_EDITOR::SelectionIntent intent;
			intent.operation = GL_EDITOR::SelectionOperation::Replace;
			intent.source = GL_EDITOR::SelectionSource::Viewport;
			intent.generation = 2;
			intent.eventSerial = ++gt.serial;
			intent.key = oldKey;
			const bool applied = gt.selection.apply(intent, LiveResolver(world2.live));
			check.require(!applied, "stale_key_intent_rejected");
		}
		{
			// An intent stamped with the old generation is rejected before any
			// resolve.
			GL_EDITOR::SelectionIntent intent;
			intent.operation = GL_EDITOR::SelectionOperation::Replace;
			intent.generation = 1;
			intent.eventSerial = ++gt.serial;
			intent.key = newKey102;
			const bool applied = gt.selection.apply(intent, LiveResolver(world2.live));
			check.require(!applied, "old_generation_intent_rejected");
		}
		check.require(gt.selection.selectionCount() == 1 && gt.selection.snapshot().orderedKeys[0].docId == 103 && gt.selection.snapshot().selectionVersion == versionAfterReloadedClick && gt.selection.notificationCount() == notificationsAfterReloadedClick, "selection_kept_after_stale_intents");

		// Now select the reused id 102 through its new (gen-2) identity at its
		// new place (pixel C, world -1.6); the model adopts the gen-2 key.
		const PickAttempt reuse = gt.pickClick(kPixelC, kRowY, 0, newStamp);
		if (!reuse.ok)
		{
			observed = "reuse_" + reuse.failure;
			return false;
		}
		check.require(reuse.pick.status == GL_EDITOR::ResolveStatus::Hit && reuse.pick.hit.has_value() && reuse.pick.hit->key.docId == 102 && reuse.pick.hit->key.documentGeneration == 2, "reuse_click_hits_102_gen2");
		check.require(reuse.gate.status == GL_RUNTIME::PickGateStatus::Ok && gt.applyPick(reuse, 0), "reuse_applied");
		check.require(gt.selection.selectionCount() == 1 && gt.selection.snapshot().orderedKeys[0].docId == 102 && gt.selection.snapshot().orderedKeys[0].documentGeneration == 2, "selection_102_gen2");
		check.require(!GL_EDITOR::sameSelectionIdentity(oldKey, gt.selection.snapshot().orderedKeys[0]), "reused_id_new_identity");

		observed = "old_record_stale_document-generation,old_key_old-generation,reloaded_hit_103_gen2,reuse_hit_102_gen2";
		return check.ok;
	}

	// No frame has been delivered yet: a press does not start a click gesture
	// (no gestureId is minted), the history reports NoDeliveredFrame when asked
	// to pin, and the release completes no click; the selection is untouched.
	bool runNoFirstFrame(bool threaded, std::string& observed)
	{
		Checker check;
		GtSession gt(threaded);
		gt.useCapture();
		check.require(!gt.history.hasDelivered() && gt.history.lastDelivered() == nullptr && gt.history.recordCount() == 0, "no_delivered_before");
		check.require(!gt.router.pickFrame().valid, "no_pick_frame_before");

		// GT press handler: with no delivered frame there is no record to pin,
		// so the press never reaches the router as a pick gesture.
		const bool delivered = gt.history.hasDelivered();
		bool gestureStarted = false;
		if (delivered)
		{
			const GL_EDITOR::EditorMouseRouting down = gt.router.onPointerDown(GL_EDITOR::EditorPointerButton::Left, 160.0, 180.0, 0);
			gestureStarted = !down.events.empty();
		}
		check.require(!delivered && !gestureStarted, "no_gesture_started");
		check.require(gt.router.state() == GL_EDITOR::EditorInputRouterState::Idle, "router_idle");
		check.require(gt.router.gestureCount() == 0 && !gt.router.gestureActive(), "no_gesture_id_minted");
		check.require(gt.router.clickCount() == 0, "no_click_before");

		// History contract: pin is refused with NoDeliveredFrame.
		const GL_RUNTIME::PickPinResult pin = gt.history.pinGesture(1, 0);
		check.require(pin == GL_RUNTIME::PickPinResult::NoDeliveredFrame, "pin_no_delivered_frame");
		check.require(gt.history.pinnedCount() == 0 && gt.history.gestureRecord(1) == nullptr && !gt.history.gesturePinned(1), "no_pin_recorded");

		// Release without a press: no click, nothing swallowed, nothing queued.
		const GL_EDITOR::EditorMouseRouting up = gt.router.onPointerUp(GL_EDITOR::EditorPointerButton::Left, 160.0, 180.0, 0);
		check.require(up.events.empty() && !up.swallowed, "release_no_click");
		check.require(gt.router.state() == GL_EDITOR::EditorInputRouterState::Idle && gt.router.clickCount() == 0, "still_idle_no_click");
		check.require(gt.router.pendingEventCount() == 0 && gt.router.takePendingEvents().empty(), "no_pending_events");
		check.require(gt.selection.selectionCount() == 0 && gt.selection.snapshot().selectionVersion == 0 && gt.selection.notificationCount() == 0, "selection_untouched");

		// Non-vacuity: the router alone would accept the press into PendingClick
		// (it does not know about frame delivery); the no-first-frame gate is
		// what the GT applies on top of it.
		GL_EDITOR::EditorInputRouter probe;
		GL_EDITOR::EditorInputCaptureState probeCapture;
		probeCapture.uiCaptured = false;
		probeCapture.windowFocused = true;
		probeCapture.contentValid = true;
		probeCapture.allowBoxSelection = true;
		probe.setCaptureState(probeCapture);
		const GL_EDITOR::EditorMouseRouting probeDown = probe.onPointerDown(GL_EDITOR::EditorPointerButton::Left, 160.0, 180.0, 0);
		check.require(probeDown.events.size() == 1 && probeDown.events.front().action == GL_EDITOR::EditorPointerAction::PendingClickStarted, "ungated_router_would_start_click");
		check.require(probe.state() == GL_EDITOR::EditorInputRouterState::PendingClick && probe.gestureCount() == 1 && probeDown.events.front().gestureId != 0, "ungated_router_mints_gesture_id");
		probe.cancel("no-first-frame");
		check.require(probe.state() == GL_EDITOR::EditorInputRouterState::Idle && probe.clickCount() == 0, "probe_cancelled");

		observed = "no_delivered,no_gesture_started,pin_NoDeliveredFrame,release_no_click";
		return check.ok;
	}

	// A plain miss clears the selection; ctrl+miss keeps it; a stale miss is
	// rejected by the gate and never clears it.
	bool runMissClears(bool threaded, std::string& observed)
	{
		Checker check;
		GtSession gt(threaded);
		gt.useCapture();
		const Stamp stamp{ 1, 7, 3, 1 };
		const WorldSet world = buildWorld(1, { { 101, 0.0f, 0.0f }, { 102, 1.6f, 0.0f }, { 103, -1.6f, 0.0f } });
		gt.live = world.live;
		GL_EDITOR::PickFrame frame41;
		Ticket ticket41;
		std::string error;
		if (!gt.deliverFrame(stamp, false, world.frozen, &frame41, &ticket41, &error))
		{
			observed = "deliver41_" + error;
			return false;
		}

		// Plain miss on an empty selection: nothing to clear, no notification.
		const PickAttempt emptyMiss = gt.pickClick(kPixelA, kMissY, 0, stamp);
		if (!emptyMiss.ok)
		{
			observed = "empty_miss_" + emptyMiss.failure;
			return false;
		}
		check.require(emptyMiss.pick.status == GL_EDITOR::ResolveStatus::Miss && emptyMiss.gate.status == GL_RUNTIME::PickGateStatus::Ok, "empty_miss_status");
		const bool emptyApplied = gt.applyPick(emptyMiss, 0);
		check.require(!emptyApplied && gt.selection.selectionCount() == 0 && gt.selection.notificationCount() == 0, "empty_miss_noop");

		// Select A.
		const PickAttempt selectA = gt.pickClick(kPixelA, kRowY, 0, stamp);
		check.require(selectA.ok && selectA.pick.status == GL_EDITOR::ResolveStatus::Hit && selectA.pick.hit.has_value() && selectA.pick.hit->key.docId == 101, "click_hits_101");
		check.require(gt.applyPick(selectA, 0), "select_a_applied");
		check.require(gt.selection.selectionCount() == 1 && gt.selection.snapshot().selectionVersion == 1 && gt.selection.notificationCount() == 1, "selection_101_v1");

		// Plain miss: clears the selection.
		const PickAttempt miss = gt.pickClick(kPixelA, kMissY, 0, stamp);
		if (!miss.ok)
		{
			observed = "miss_" + miss.failure;
			return false;
		}
		check.require(miss.pick.status == GL_EDITOR::ResolveStatus::Miss, "miss_status");
		check.require(miss.gate.status == GL_RUNTIME::PickGateStatus::Ok, "miss_gate_ok");
		const bool cleared = gt.applyPick(miss, 0);
		check.require(cleared, "miss_clears_changed");
		check.require(gt.selection.selectionCount() == 0 && gt.selection.snapshot().selectionVersion == 2 && gt.selection.notificationCount() == 2, "miss_cleared_v2");
		const GL_RUNTIME::PickRecord missRecord = miss.record;

		// Select A again, then ctrl+miss keeps it.
		const PickAttempt selectAgain = gt.pickClick(kPixelA, kRowY, 0, stamp);
		check.require(selectAgain.ok && gt.applyPick(selectAgain, 0), "select_again");
		check.require(gt.selection.selectionCount() == 1 && gt.selection.snapshot().selectionVersion == 3 && gt.selection.notificationCount() == 3, "selection_101_v3");
		const PickAttempt ctrlMiss = gt.pickClick(kPixelA, kMissY, GLFW_MOD_CONTROL, stamp);
		if (!ctrlMiss.ok)
		{
			observed = "ctrl_miss_" + ctrlMiss.failure;
			return false;
		}
		check.require(ctrlMiss.pick.status == GL_EDITOR::ResolveStatus::Miss && ctrlMiss.event.mods == GLFW_MOD_CONTROL, "ctrl_miss_event");
		check.require(ctrlMiss.gate.status == GL_RUNTIME::PickGateStatus::Ok, "ctrl_miss_gate_ok");
		const bool ctrlApplied = gt.applyPick(ctrlMiss, GLFW_MOD_CONTROL);
		check.require(!ctrlApplied, "ctrl_miss_keeps_no_change");
		check.require(gt.selection.selectionCount() == 1 && gt.selection.snapshot().orderedKeys[0].docId == 101 && gt.selection.snapshot().selectionVersion == 3 && gt.selection.notificationCount() == 3, "ctrl_miss_kept_101_v3");

		// Stale miss: the miss record was frozen under stateRevision 7; the GT
		// has since committed stateRevision 8. The gate rejects it and the
		// selection is not cleared.
		GL_RUNTIME::PickGateState movedGate = gateFor(stamp);
		movedGate.stateRevision = 8;
		const GL_RUNTIME::PickGateResult staleGate = GL_RUNTIME::validatePickRecord(missRecord, movedGate);
		check.require(staleGate.status == GL_RUNTIME::PickGateStatus::StalePick && staleGate.reason == "state-revision", "stale_miss_state_revision");
		check.require(missRecord.frame.stateRevision == 7 && missRecord.world.stateRevision == 7, "miss_record_state_revision_7");
		PickAttempt staleMiss;
		staleMiss.pick = miss.pick;
		staleMiss.gate = staleGate;
		const bool staleApplied = gt.applyPick(staleMiss, 0);
		check.require(!staleApplied, "stale_miss_not_applied");
		check.require(gt.selection.selectionCount() == 1 && gt.selection.snapshot().orderedKeys[0].docId == 101 && gt.selection.snapshot().selectionVersion == 3 && gt.selection.notificationCount() == 3, "stale_miss_kept_101_v3");

		observed = "plain_miss_clears,ctrl_miss_keeps,stale_miss_rejected_keeps";
		return check.ok;
	}
}

namespace GL_RUNTIME
{
	bool runFrameEditorPickVerification(const std::string& runId, const std::string& execution)
	{
		(void)runId; // evidence identifies editor cases by case id (T18), not the per-run id
		const bool threaded = execution == "threaded";
		const std::string executionName = threaded ? "threaded" : "single";

		struct Subcheck
		{
			const char* name;
			bool (*run)(bool threaded, std::string& observed);
		};
		static const Subcheck kSubchecks[] = {
			{ "press-pins-ticket", &runPressPinsTicket },
			{ "moving-hit", &runMovingHit },
			{ "box-hit", &runBoxHit },
			{ "stale-projection", &runStaleProjection },
			{ "same-id-reuse", &runSameIdReuse },
			{ "no-first-frame", &runNoFirstFrame },
			{ "miss-clears", &runMissClears },
		};
		const std::size_t subcheckCount = sizeof(kSubchecks) / sizeof(kSubchecks[0]);

		int total = 0;
		int passed = 0;
		int failed = 0;
		for (std::size_t index = 0; index < subcheckCount; ++index)
		{
			std::string observed;
			bool ok = false;
			try
			{
				ok = kSubchecks[index].run(threaded, observed);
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
			std::printf("FrameEditorSubcheck id=%s sub=%s passed=%s observed=%s\n", "T18", kSubchecks[index].name, ok ? "yes" : "no", token.c_str());
			std::fflush(stdout);
		}

		const bool allPassed = failed == 0 && total == static_cast<int>(subcheckCount);
		std::printf("FrameEditorStats case=T18 subchecks=%d passed=%d failed=%d scenarios=%d\n", total, passed, failed, total);
		std::fflush(stdout);
		std::printf("FrameCheck id=%s case=editor/pick execution=%s passed=%s\n", "T18", executionName.c_str(), allPassed ? "yes" : "no");
		std::fflush(stdout);
		return allPassed;
	}
}
