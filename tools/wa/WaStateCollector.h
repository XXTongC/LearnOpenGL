#pragma once

// W0 / W7: one collector that turns the editor's live state into a single
// comparable record. The World Authority verification asserts over it instead
// of inspecting ad-hoc fields in every check, and W7 reuses the same record
// (plus the timing summary at the bottom) for its "static frame" statistics.
//
// What is collected, and from where:
//   document generation      - the shared EditorDocument generation
//   transaction state        - EditTransactionLog revisions / dirty / depth
//   command state            - EditCommandStack state revision / operation
//                              serial / undo depth / redo depth / undo bytes
//   selection                - SelectionSnapshot version, count, canonical keys
//   display                  - RuntimeFrameDisplaySnapshot fields (frame id,
//                              projection version, camera, node count, matrix
//                              checksum) and the live worldProjectionVersion()
//   world                    - actor / component counts from the live World
//   document bindings        - WorldIndex row bindings (total / resolved)
//   fault                    - caller-supplied: the editor currently has no
//                              single fault flag, so a sample sequence that
//                              injects a failure sets this explicitly
//
// The collector is read-only: it never mutates the editor or the world.

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <string>
#include <vector>

#include <glm/glm.hpp>

#include "../editor/DocumentGeneration.h"
#include "../editor/EditCommand.h"
#include "../editor/EditorDocument.h"
#include "../editor/EditorSelectionState.h"
#include "../editor/SelectionIdentity.h"
#include "../editor/WorldAuthority.h"
#include "../sceneSetup/WorldSceneBuilder.h"
#include "../../application/RuntimeFrameRunner.h"
#include "../../engine/Actor.h"
#include "../../engine/Level.h"
#include "../../engine/SceneComponent.h"
#include "../../engine/World.h"
#include "../../engine/serialization/SceneAsset.h"

namespace WAIntegration
{
	struct WaStateSnapshot
	{
		// Editor identity.
		std::uint64_t generation{ 0 };
		bool dirty{ false };
		bool commandDirty{ false };
		bool transactionDirty{ false };

		// EditTransactionLog.
		std::uint64_t stateRevision{ 0 };
		std::uint64_t savedStateRevision{ 0 };
		std::uint64_t operationSerial{ 0 };
		std::uint64_t transactionRevision{ 0 };
		std::uint64_t transactionSavedRevision{ 0 };
		std::size_t transactionDepth{ 0 };
		std::size_t transactionRedoDepth{ 0 };

		// EditCommandStack.
		std::size_t undoDepth{ 0 };
		std::size_t redoDepth{ 0 };
		std::size_t commandUndoBytes{ 0 };
		// The shared command stack exposes no redo-bytes getter; recorded as 0
		// until one exists (see 09-write-path-audit "uncovered").
		std::size_t commandRedoBytes{ 0 };

		// Selection (from the SelectionSnapshot the caller captured).
		bool hasSelection{ false };
		std::uint64_t selectionVersion{ 0 };
		std::size_t selectionCount{ 0 };
		std::string selectionKeys{};

		// Display (from RuntimeFrameDisplayRecorder::snapshot() or a synthetic
		// snapshot in headless checks) and the live projection version.
		bool hasDisplay{ false };
		bool displayValid{ false };
		std::uint64_t displayFrameId{ 0 };
		std::uint64_t displayProjectionVersion{ 0 };
		std::uint64_t liveProjectionVersion{ 0 };
		glm::vec3 cameraPosition{ 0.0f };
		glm::vec3 cameraUp{ 0.0f };
		glm::vec3 cameraRight{ 0.0f };
		float cameraAspect{ 0.0f };
		int framebufferWidth{ 0 };
		int framebufferHeight{ 0 };
		std::size_t displaySceneNodeCount{ 0 };
		std::uint64_t displayMatrixChecksum{ 0 };

		// World.
		std::size_t worldActors{ 0 };
		std::size_t worldComponents{ 0 };
		std::size_t indexEntries{ 0 };
		std::size_t indexAmbiguous{ 0 };
		std::size_t rowBindingsTotal{ 0 };
		std::size_t rowBindingsResolved{ 0 };

		// Failure flag (caller supplied).
		bool fault{ false };

		// Saved document location.
		bool hasPath{ false };
		std::string path{};
		std::string fileHash{};
	};

	struct WaStateInputs
	{
		const GLengine::World* world{ nullptr };
		GL_EDITOR::DocumentGeneration generation{ GL_EDITOR::kInitialDocumentGeneration };
		const GL_EDITOR::EditCommandStack* commands{ nullptr };
		const GL_EDITOR::EditTransactionLog* transactions{ nullptr };
		const GL_EDITOR::EditorDocument* document{ nullptr };
		const GL_EDITOR::SelectionSnapshot* selection{ nullptr };
		GL_RUNTIME::RuntimeFrameDisplaySnapshot display{};
		bool hasDisplay{ false };
		const GLengine::Serialization::SceneAsset* asset{ nullptr };
		bool fault{ false };
		bool worldEditable{ true };
		GL_EDITOR::WorldSceneOrigin origin{ GL_EDITOR::WorldSceneOrigin::Document };
	};

	inline std::string waCanonicalSelectionKey(const GL_EDITOR::SelectionKey& key)
	{
		return std::to_string(static_cast<int>(key.domain))
			+ "/" + std::to_string(static_cast<int>(key.kind))
			+ ":" + std::to_string(key.docId)
			+ ":" + key.persistentId
			+ ":" + std::to_string(key.serialId);
	}

	inline WaStateSnapshot collectWaState(const WaStateInputs& inputs)
	{
		using namespace GL_EDITOR;
		WaStateSnapshot state;
		state.generation = inputs.generation;
		state.fault = inputs.fault;

		if (inputs.commands != nullptr)
		{
			state.stateRevision = inputs.commands->getStateRevision();
			state.operationSerial = inputs.commands->getOperationSerial();
			state.undoDepth = inputs.commands->getDepth();
			state.redoDepth = inputs.commands->getRedoDepth();
			state.commandDirty = inputs.commands->isDirty();
			state.commandUndoBytes = inputs.commands->byteBudget();
			state.savedStateRevision = inputs.commands->getSavedStateRevision();
		}
		if (inputs.transactions != nullptr)
		{
			state.transactionRevision = inputs.transactions->getStateRevision();
			state.transactionSavedRevision = inputs.transactions->getSavedStateRevision();
			state.transactionDepth = inputs.transactions->getDepth();
			state.transactionRedoDepth = inputs.transactions->getRedoDepth();
			state.transactionDirty = inputs.transactions->isDirty();
			if (!state.transactionDirty && inputs.commands == nullptr)
			{
				// No command stack: the transaction log is the only revision owner.
				state.stateRevision = state.transactionRevision;
				state.operationSerial = inputs.transactions->getOperationSerial();
			}
		}
		if (inputs.document != nullptr)
		{
			state.dirty = inputs.document->isDirty();
			if (inputs.commands == nullptr)
			{
				state.savedStateRevision = state.transactionSavedRevision;
			}
			state.path = inputs.document->path();
			state.hasPath = !state.path.empty();
			if (state.hasPath)
			{
				state.fileHash = GLengine::Serialization::SceneAsset::fileHash(state.path);
			}
		}
		else
		{
			state.dirty = state.commandDirty || state.transactionDirty;
		}

		if (inputs.selection != nullptr)
		{
			state.hasSelection = true;
			state.selectionVersion = inputs.selection->selectionVersion;
			state.selectionCount = inputs.selection->orderedKeys.size();
			for (std::size_t index = 0; index < inputs.selection->orderedKeys.size(); ++index)
			{
				if (index > 0)
				{
					state.selectionKeys += ",";
				}
				state.selectionKeys += waCanonicalSelectionKey(inputs.selection->orderedKeys[index]);
			}
		}

		state.hasDisplay = inputs.hasDisplay;
		if (inputs.hasDisplay)
		{
			const GL_RUNTIME::RuntimeFrameDisplaySnapshot& display = inputs.display;
			state.displayValid = display.valid;
			state.displayFrameId = display.frameId;
			state.displayProjectionVersion = display.projectionVersion;
			state.cameraPosition = display.cameraPosition;
			state.cameraUp = display.cameraUp;
			state.cameraRight = display.cameraRight;
			state.cameraAspect = display.cameraAspect;
			state.framebufferWidth = display.framebufferWidth;
			state.framebufferHeight = display.framebufferHeight;
			state.displaySceneNodeCount = display.sceneNodeCount;
			state.displayMatrixChecksum = display.matrixChecksum;
		}
		state.liveProjectionVersion = GL_SCENE::worldProjectionVersion();

		if (inputs.world != nullptr)
		{
			const GLengine::World& world = *inputs.world;
			const GLengine::Level* level = world.getPersistentLevel();
			if (level != nullptr)
			{
				for (const auto& actorPtr : level->getActors())
				{
					const GLengine::Actor* actor = actorPtr.get();
					if (actor == nullptr)
					{
						continue;
					}
					state.worldActors += 1;
					for (const auto& componentPtr : actor->getComponents())
					{
						if (dynamic_cast<const GLengine::SceneComponent*>(componentPtr.get()) != nullptr)
						{
							state.worldComponents += 1;
						}
					}
				}
			}
			const WorldCommitStamp commit = makeWorldCommitStamp(inputs.generation, inputs.commands);
			const WorldSessionAccess access = makeWorldSessionAccess(inputs.worldEditable, inputs.origin, true);
			const WorldIndex index = WorldIndex::build(world, commit, access);
			state.indexEntries = index.entryCount();
			state.indexAmbiguous = index.ambiguousCount();
			if (inputs.asset != nullptr)
			{
				WorldIndex bound = index;
				bound.bindSceneAssetRows(*inputs.asset);
				state.rowBindingsTotal = bound.rowCount();
				auto countRow = [&bound, &state](const char* kind, int id)
				{
					if (id <= 0)
					{
						return;
					}
					WorldResolvedTarget target{};
					bound.resolveRow(std::string(kind) + "#" + std::to_string(id), false, &target);
					if (target.outcome == WorldResolveOutcome::Hit || target.outcome == WorldResolveOutcome::ReadOnly)
					{
						state.rowBindingsResolved += 1;
					}
				};
				for (const GLengine::Serialization::SceneAssetObject& row : inputs.asset->objects)
				{
					countRow("object", row.id);
				}
				for (const GLengine::Serialization::SceneAssetLight& row : inputs.asset->lights)
				{
					countRow("light", row.id);
				}
				for (const GLengine::Serialization::SceneAssetCamera& row : inputs.asset->cameras)
				{
					countRow("camera", row.id);
				}
			}
		}
		return state;
	}

	// One-line rendering used by the stats output and failure details.
	inline std::string formatWaState(const WaStateSnapshot& state)
	{
		auto flag = [](bool value) -> std::string { return value ? "yes" : "no"; };
		std::string text;
		text += "generation=" + std::to_string(state.generation);
		text += " dirty=" + flag(state.dirty);
		text += " stateRevision=" + std::to_string(state.stateRevision);
		text += " savedStateRevision=" + std::to_string(state.savedStateRevision);
		text += " operationSerial=" + std::to_string(state.operationSerial);
		text += " txnRevision=" + std::to_string(state.transactionRevision);
		text += " txnDepth=" + std::to_string(state.transactionDepth);
		text += " txnRedo=" + std::to_string(state.transactionRedoDepth);
		text += " undo=" + std::to_string(state.undoDepth);
		text += " redo=" + std::to_string(state.redoDepth);
		text += " undoBytes=" + std::to_string(state.commandUndoBytes);
		text += " selectionVersion=" + std::to_string(state.selectionVersion);
		text += " selectionCount=" + std::to_string(state.selectionCount);
		text += " selectionKeys=" + (state.selectionKeys.empty() ? std::string("-") : state.selectionKeys);
		text += " display=" + (state.hasDisplay ? std::string(state.displayValid ? "valid" : "invalid") : std::string("none"));
		text += " frameId=" + std::to_string(state.displayFrameId);
		text += " projectionVersion=" + std::to_string(state.displayProjectionVersion);
		text += " liveProjectionVersion=" + std::to_string(state.liveProjectionVersion);
		text += " cameraPos=(" + std::to_string(state.cameraPosition.x) + "," + std::to_string(state.cameraPosition.y)
			+ "," + std::to_string(state.cameraPosition.z) + ")";
		text += " displayNodes=" + std::to_string(state.displaySceneNodeCount);
		text += " matrixChecksum=" + std::to_string(state.displayMatrixChecksum);
		text += " worldActors=" + std::to_string(state.worldActors);
		text += " worldComponents=" + std::to_string(state.worldComponents);
		text += " indexEntries=" + std::to_string(state.indexEntries);
		text += " rowBindings=" + std::to_string(state.rowBindingsResolved) + "/" + std::to_string(state.rowBindingsTotal);
		text += " fault=" + flag(state.fault);
		text += " path=" + (state.hasPath ? state.path : std::string("-"));
		text += " fileHash=" + (state.fileHash.empty() ? std::string("-") : state.fileHash);
		return text;
	}

	// W7 timing helper: nearest-rank percentiles over a list of durations in
	// milliseconds. Empty input yields zeros.
	struct WaTimingSummary
	{
		std::size_t count{ 0 };
		double minMs{ 0.0 };
		double p50Ms{ 0.0 };
		double p95Ms{ 0.0 };
		double maxMs{ 0.0 };
		double totalMs{ 0.0 };
	};

	inline WaTimingSummary summarizeWaTimings(std::vector<double> samples)
	{
		WaTimingSummary summary;
		summary.count = samples.size();
		if (samples.empty())
		{
			return summary;
		}
		for (double sample : samples)
		{
			summary.totalMs += sample;
		}
		std::sort(samples.begin(), samples.end());
		auto rank = [&samples](double percentile) -> double
		{
			const double position = percentile * static_cast<double>(samples.size() - 1);
			const std::size_t index = static_cast<std::size_t>(position + 0.5);
			return samples[index < samples.size() ? index : samples.size() - 1];
		};
		summary.minMs = samples.front();
		summary.p50Ms = rank(0.50);
		summary.p95Ms = rank(0.95);
		summary.maxMs = samples.back();
		return summary;
	}

	inline std::string formatWaTiming(const char* label, const WaTimingSummary& summary)
	{
		char buffer[256];
		std::snprintf(
			buffer,
			sizeof(buffer),
			"%s: samples=%zu min=%.3fms p50=%.3fms p95=%.3fms max=%.3fms total=%.3fms",
			label,
			summary.count,
			summary.minMs,
			summary.p50Ms,
			summary.p95Ms,
			summary.maxMs,
			summary.totalMs
		);
		return std::string(buffer);
	}

	// Document-row vs World-authority readers used by the W0 state-sequence
	// checks. The document rows are edited directly by the routed command
	// (World is the authority; the row follows at projection/export time), so
	// both sides are read explicitly.
	inline bool waReadAssetObjectLocation(
		const GLengine::Serialization::SceneAsset& asset,
		int objectId,
		glm::vec3* out
	)
	{
		for (const GLengine::Serialization::SceneAssetObject& object : asset.objects)
		{
			if (object.id == objectId)
			{
				if (out != nullptr)
				{
					*out = glm::vec3(object.position.x, object.position.y, object.position.z);
				}
				return true;
			}
		}
		return false;
	}

	inline bool waReadWorldActorLocation(
		const GLengine::World& world,
		const std::string& actorPersistentId,
		glm::vec3* out
	)
	{
		const GLengine::Level* level = world.getPersistentLevel();
		if (level == nullptr)
		{
			return false;
		}
		for (const auto& actorPtr : level->getActors())
		{
			const GLengine::Actor* actor = actorPtr.get();
			if (actor == nullptr || actor->getPersistentId() != actorPersistentId)
			{
				continue;
			}
			const GLengine::SceneComponent* root = actor->getRootComponent();
			if (root == nullptr)
			{
				return false;
			}
			const GLengine::Vector3& location = root->getRelativeTransform().location;
			if (out != nullptr)
			{
				*out = glm::vec3(location.x, location.y, location.z);
			}
			return true;
		}
		return false;
	}
}
