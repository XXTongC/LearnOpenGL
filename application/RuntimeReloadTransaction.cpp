#include "RuntimeReloadTransaction.h"

#include <cmath>
#include <exception>
#include <new>
#include <set>
#include <string>
#include <utility>

#include "../engine/Actor.h"
#include "../engine/ActorAdapters.h"
#include "../engine/AssetRegistry.h"
#include "../engine/AssetSubsystem.h"
#include "../engine/Engine.h"
#include "../engine/Level.h"
#include "../engine/PreparedWorld.h"
#include "../engine/World.h"
#include "../engine/serialization/SceneAssetWorldBuilder.h"
#include "../framework/scene.h"
#include "../tools/sceneSetup/WorldSceneBuilder.h"
#include "../tools/editor/DocumentGeneration.h"
#include "AppRuntimeContext.h"
#include "RuntimeSceneDocumentReload.h"

namespace
{
	bool projectionFail(std::string* error, const std::string& message)
	{
		if (error != nullptr)
		{
			*error = message;
		}
		return false;
	}

	template <typename Vector>
	bool projectionVectorFinite(const Vector& value)
	{
		return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z);
	}

	// W6 (world-authority V09): strict projection validation. Only what
	// applyDocumentCamera / applyDocumentLights actually consume is checked:
	// the first camera row (the one the viewport binds to) and every recognised
	// light row. Rows that carry only diagnostic value (over-capacity point
	// rows, duplicate ids, inactive kinds) keep their documented inactive-slot
	// behaviour; only values that would corrupt the render inputs are rejected.
	// A light row that cannot name a light actor of the staged World is a strict
	// failure instead of a silent fallback to the default rig.
	bool validateDocumentProjection(
		const GLengine::Serialization::SceneAsset& asset,
		const GLengine::World& world,
		std::string* error
	)
	{
		using GLengine::Serialization::SceneAssetCamera;
		using GLengine::Serialization::SceneAssetLight;

		if (!asset.cameras.empty())
		{
			const SceneAssetCamera& row = asset.cameras.front();
			if (!projectionVectorFinite(row.position)
				|| !projectionVectorFinite(row.up)
				|| !projectionVectorFinite(row.right))
			{
				return projectionFail(error, "invalid camera projection: non-finite pose or view basis");
			}
			const float upLength = std::sqrt(
				row.up.x * row.up.x + row.up.y * row.up.y + row.up.z * row.up.z);
			const float rightLength = std::sqrt(
				row.right.x * row.right.x + row.right.y * row.right.y + row.right.z * row.right.z);
			if (!(upLength > 1.0e-6f) || !(rightLength > 1.0e-6f))
			{
				return projectionFail(error, "invalid camera projection: zero-length view basis");
			}
			if (!std::isfinite(row.fov) || !(row.fov > 0.0f) || !(row.fov < 180.0f))
			{
				return projectionFail(error, "invalid camera projection: fov must be inside (0, 180)");
			}
			if (!std::isfinite(row.aspect) || !(row.aspect > 0.0f))
			{
				return projectionFail(error, "invalid camera projection: aspect must be positive");
			}
			if (!std::isfinite(row.nearClip) || !(row.nearClip > 0.0f))
			{
				return projectionFail(error, "invalid camera projection: near clip must be positive");
			}
			if (!std::isfinite(row.farClip) || !(row.farClip > row.nearClip))
			{
				return projectionFail(error, "invalid camera projection: far clip must exceed near clip");
			}
		}

		std::set<std::string> boundLightRoots{};
		if (const GLengine::Level* level = world.getPersistentLevel())
		{
			for (const std::unique_ptr<GLengine::Actor>& actor : level->getActors())
			{
				if (!actor)
				{
					continue;
				}
				GLengine::SceneComponent* root = actor->getRootComponent();
				if (root != nullptr && dynamic_cast<GLengine::LightComponent*>(root) != nullptr)
				{
					boundLightRoots.insert(root->getPersistentId());
				}
			}
		}
		for (const SceneAssetLight& row : asset.lights)
		{
			const bool directional = row.className == "DirectionalLight";
			const bool point = row.className == "PointLight";
			if (!directional && !point)
			{
				// The builder already rejects unsupported classes in strict mode.
				continue;
			}
			const std::string rowLabel = std::to_string(row.id);
			if (!projectionVectorFinite(row.position) || !projectionVectorFinite(row.rotation)
				|| !projectionVectorFinite(row.color))
			{
				return projectionFail(error, "invalid light projection: light row " + rowLabel + " has non-finite fields");
			}
			if (!std::isfinite(row.intensity) || !(row.intensity >= 0.0f))
			{
				return projectionFail(error, "invalid light projection: light row " + rowLabel + " has an invalid intensity");
			}
			if (point
				&& (!std::isfinite(row.k0) || !std::isfinite(row.k1) || !std::isfinite(row.k2)
					|| row.k0 < 0.0f || row.k1 < 0.0f || row.k2 < 0.0f))
			{
				return projectionFail(error, "invalid light projection: light row " + rowLabel + " has invalid attenuation");
			}
			const std::string rootId = row.rootPersistentId.empty()
				? GLengine::Serialization::defaultSceneAssetRootPersistentId("light", row.id)
				: row.rootPersistentId;
			if (boundLightRoots.find(rootId) == boundLightRoots.end())
			{
				return projectionFail(error, "invalid light projection: light row " + rowLabel + " has no bound light component");
			}
		}
		return true;
	}
}

namespace GL_RUNTIME
{
	std::uint64_t nextDocumentGeneration()
	{
		return GL_EDITOR::advanceSharedDocumentGeneration();
	}

	ReloadTransaction::ReloadTransaction(GLframework::AppRuntimeContext& context, LoadPolicy policy)
		: mContext(context), mPolicy(policy)
	{
	}

	ReloadTransaction::~ReloadTransaction()
	{
		if (!mStats.committed)
		{
			abort();
		}
	}

	void ReloadTransaction::setSessionStampProvider(StampProvider provider)
	{
		mStampProvider = std::move(provider);
	}

	void ReloadTransaction::setPostCommitCallback(PostCommitCallback callback)
	{
		mPostCommit = std::move(callback);
	}

	void ReloadTransaction::setLifecycleObserver(LifecycleObserver observer)
	{
		mLifecycleObserver = std::move(observer);
	}

	void ReloadTransaction::setAfterPrepareHookForVerification(std::function<void()> hook)
	{
		mAfterPrepareHook = std::move(hook);
	}

	void ReloadTransaction::setGenerationAdvancedCallback(std::function<void(std::uint64_t)> callback)
	{
		mGenerationAdvanced = std::move(callback);
	}

	bool ReloadTransaction::prepared() const
	{
		return mStats.prepared;
	}

	bool ReloadTransaction::committed() const
	{
		return mStats.committed;
	}

	const ReloadTransactionStats& ReloadTransaction::stats() const
	{
		return mStats;
	}

	bool ReloadTransaction::committedWithWarning() const
	{
		return mStats.committedWithWarning;
	}

	bool ReloadTransaction::prepare(
		const GLengine::Serialization::SceneAsset& asset,
		bool replaceRenderScene
	)
	{
		mReplaceRenderScene = replaceRenderScene;
		// W6: remember the session snapshot this candidate is validated against.
		// A provider may be installed after an earlier prepare; every prepare
		// re-captures it so a retried prepare is validated against the live state.
		if (mStampProvider)
		{
			mExpectedStamp = mStampProvider();
			mHasExpectedStamp = true;
		}

		GLengine::Engine* engine = mContext.engineAttachments.engine;
		if (engine == nullptr)
		{
			mStats.error = "engine is not available";
			return false;
		}

		GLframework::Renderer* renderer = mContext.renderResources.renderer().get();
		if (renderer == nullptr)
		{
			mStats.error = "renderer is not available";
			return false;
		}

		// Keep the current world name so the replacement is a rename-free swap
		// for the probes that assert on the world name.
		std::string worldName = "World";
		if (const GLengine::World* current = engine->activeWorld())
		{
			worldName = current->getName();
		}

		mPrepared = std::make_unique<GLengine::PreparedWorld>();
		mPrepared->name = worldName;
		mPrepared->world = std::make_unique<GLengine::World>(worldName);

		mStagingRegistry = std::make_unique<GLengine::AssetRegistry>();
		if (mContext.engineAttachments.assetSubsystem != nullptr)
		{
			*mStagingRegistry = mContext.engineAttachments.assetSubsystem->getRegistry().cloneForStaging();
		}

		GLengine::Serialization::SceneAssetBuildContext buildContext{};
		buildContext.renderer = renderer;
		buildContext.assets = mStagingRegistry.get();
		buildContext.loadPolicy = mPolicy;

		GLengine::Serialization::SceneAssetBuildStats buildStats{};
		std::string error;
		const bool built = GLengine::Serialization::SceneAssetWorldBuilder::build(
			asset,
			*mPrepared->world,
			buildContext,
			&buildStats,
			&error);

		mStats.actors = buildStats.actorsCreated;
		mStats.meshes = buildStats.meshesCreated;
		mStats.lights = buildStats.lightsCreated;
		mStats.cameras = buildStats.camerasCreated;
		mStats.skippedMeshes = buildStats.skippedMeshes;
		mStats.unsupportedObjects = buildStats.unsupportedObjects;
		mStats.unsupportedLights = buildStats.unsupportedLights;
		mStats.unsupportedCameras = buildStats.unsupportedCameras;
		mStats.unsupportedMaterials = buildStats.unsupportedMaterials;
		mStats.materialErrors = buildStats.materialErrors;
		mStats.missingTextures = buildStats.missingTextures;
		mStats.unresolvedRefs = buildStats.unresolvedRefs;
		mStats.assetMissingFiles = buildStats.assetMissingFiles;
		mStats.assetErrors = buildStats.assetErrors;
		mStats.strict = mPolicy == LoadPolicy::EditorStrict;
		if (!built)
		{
			mStats.strictRejected = mStats.strict;
			mStats.error = error.empty() ? std::string("scene document build failed") : error;
			abort();
			return false;
		}

		if (replaceRenderScene)
		{
			std::shared_ptr<GLframework::Scene> scene = std::make_shared<GLframework::Scene>();
			scene->setName("World Scene (SceneDocumentReload)");
			mStagingScene = scene;
			const GL_SCENE::WorldSceneBuildStats sceneStats =
				GL_SCENE::WorldSceneBuilder::build(*mPrepared->world, scene);
			mStats.sceneObjects = sceneStats.sceneObjects;
			mStats.sceneRoots = sceneStats.rootObjects;
			mStats.renderSceneRebuilt = true;
		}

		// W6: strict candidates validate their camera/light projection in zone A,
		// before any live state is touched. A rejected projection is a Stale-free
		// prepare failure: the old world, camera, lights and selection stay.
		if (mPolicy == LoadPolicy::EditorStrict)
		{
			std::string projectionError{};
			if (!validateDocumentProjection(asset, *mPrepared->world, &projectionError))
			{
				mStats.strictRejected = true;
				mStats.error = projectionError;
				abort();
				return false;
			}
		}
		// The projection plan carries only the camera/light rows so commit never
		// needs the whole candidate document.
		mProjectionPlan = GLengine::Serialization::SceneAsset{};
		mProjectionPlan.id = asset.id;
		mProjectionPlan.cameras = asset.cameras;
		mProjectionPlan.lights = asset.lights;
		mHasProjectionPlan = true;
		mStats.cameraPlanned = !asset.cameras.empty();
		mStats.lightsPlanned = !asset.lights.empty();

		mStats.prepared = true;
		return true;
	}

	bool ReloadTransaction::applyProjectionPlan()
	{
		if (!mHasProjectionPlan)
		{
			return true;
		}
		bool ok = true;
		// W6: the camera row and light rows decide the runtime inputs only after
		// the swap; the adopted World is already the active one here.
		const bool cameraApplied = applyDocumentCamera(mProjectionPlan, mContext);
		mStats.cameraApplied = cameraApplied;
		if (mStats.cameraPlanned && !cameraApplied)
		{
			ok = false;
		}
		DocumentLightProjectionStats lightStats{};
		mStats.lightsApplied = applyDocumentLights(mProjectionPlan, mContext, nullptr, &lightStats);
		mStats.activeDirectionalId = lightStats.activeDirectionalId;
		mStats.activePointIds = lightStats.activePointIds;
		if (mStats.lightsPlanned && !mStats.lightsApplied)
		{
			ok = false;
		}
		return ok;
	}

	bool ReloadTransaction::commit()
	{
		// W6: a candidate is consumed at most once. A repeated commit is a
		// StaleCommit: nothing is exchanged and the lifecycle is not re-run.
		// Checked before touching mPrepared: the successful swap moved the
		// staged world out of the PreparedWorld, so `mPrepared->world` is null
		// after a commit and must stay reported as a duplicate, not as "not
		// prepared".
		if (mStats.committed)
		{
			mStats.duplicateCommit = true;
			mStats.error = "StaleCommit: transaction already committed";
			return false;
		}
		if (!mStats.prepared || mPrepared == nullptr || mPrepared->world == nullptr)
		{
			mStats.error = "reload transaction was not prepared";
			return false;
		}
		// A02 verification seam: runs after prepare recorded the expected stamp
		// and before the stamp is validated. Production leaves it empty; a
		// scenario mutates the session here to exercise the stale rollback path
		// through the real adoption chain.
		if (mAfterPrepareHook)
		{
			try
			{
				mAfterPrepareHook();
			}
			catch (...)
			{
				// a probe must never influence the transaction
			}
		}
		// W6: the session snapshot recorded at prepare must still be the live
		// session; an edit or a replace in between invalidates the candidate.
		if (mStampProvider && mHasExpectedStamp)
		{
			const SceneSessionStamp current = mStampProvider();
			if (current != mExpectedStamp)
			{
				mStats.staleRejected = true;
				mStats.error = "StaleCommit: session changed since prepare";
				return false;
			}
		}

		GLengine::Engine* engine = mContext.engineAttachments.engine;
		if (engine == nullptr)
		{
			mStats.error = "engine is not available at commit";
			return false;
		}
		const auto markWarning = [this](const std::string& message)
		{
			mStats.committedWithWarning = true;
			mStats.quarantineRequired = true;
			if (mStats.warning.empty())
			{
				mStats.warning = message;
			}
		};

		// --- Commit zone: swaps only, no allocation, no throwing work. ---
		engine->adoptPreparedWorld(std::move(*mPrepared));
		mStats.engineInitialized = engine->isInitialized();
		mStats.previousWorldPresent = (mPrepared->previousWorld != nullptr);
		GLengine::World* adopted = engine->activeWorld();
		mContext.engineAttachments.engineWorld = adopted;

		if (mReplaceRenderScene && mStagingScene)
		{
			mContext.renderResources.sceneOffScreen() = mStagingScene;
			// F4/F5-G: a world adopted from a scene document and rendered through
			// the world scene is the editable scene. The Inspector transform
			// provider and the gizmo gate on this flag (plus a legacy object
			// mapping per actor), so opening a document enables editing while
			// the legacy default scene stays read-only.
			mContext.engineAttachments.engineWorldEditable = true;
		}

		if (mContext.engineAttachments.assetSubsystem != nullptr && mStagingRegistry)
		{
			mContext.engineAttachments.assetSubsystem->getRegistry().commitStaged(
				std::move(*mStagingRegistry)
			);
			mStats.registryCommitted = true;
		}

		mStats.generation = nextDocumentGeneration();
		mStats.committed = true;
		// A02: the new generation is minted before any lifecycle call; observers
		// inside endPlay/beginPlay must already see the new generation bound
		// everywhere (selection generation included).
		if (mGenerationAdvanced)
		{
			try
			{
				mGenerationAdvanced(mStats.generation);
			}
			catch (...)
			{
			}
		}
		const auto observe = [this](const char* phase)
		{
			if (!mLifecycleObserver)
			{
				return;
			}
			try
			{
				mLifecycleObserver(phase);
			}
			catch (...)
			{
			}
		};

		// --- Post-commit zone (C), design 02 §9.1 order: 12 = endPlay/detach/
		// release the previous world, 13 = beginPlay/tick/input/render
		// registration of the adopted one. Failures are diagnostics only; the
		// swap already happened and must not be rolled back. ---
		if (mPrepared->previousWorld)
		{
			try
			{
				observe("beforeEndPlay");
				mPrepared->previousWorld->endPlay();
				mStats.previousWorldEnded = true;
				observe("afterEndPlay");
			}
			catch (...)
			{
				mStats.error = "endPlay failed on the previous world";
				markWarning("endPlay failed on the previous world");
			}
			mPrepared->previousWorld.reset();
			mStats.oldWorldReleased = (mPrepared->previousWorld == nullptr);
		}
		// W6: camera/light projection runs after the swap, on the adopted World.
		// It must not escape: the swap already happened, so any failure or
		// exception becomes a committed-with-warning receipt (quarantine input)
		// rather than a rollback or a double commit.
		try
		{
			if (!applyProjectionPlan())
			{
				markWarning("camera/light projection could not be applied after commit");
			}
		}
		catch (const std::exception& error)
		{
			markWarning(std::string("camera/light projection failed after commit: ") + error.what());
		}
		catch (...)
		{
			markWarning("camera/light projection failed after commit: unknown exception");
		}
		if (adopted != nullptr && engine->isInitialized())
		{
			try
			{
				observe("beforeBeginPlay");
				adopted->beginPlay();
				mStats.newWorldPlaying = adopted->isPlaying();
				observe("afterBeginPlay");
			}
			catch (...)
			{
				mStats.error = "beginPlay failed on the adopted world";
				markWarning("beginPlay failed on the adopted world");
			}
		}
		// W6: a throwing post-commit callback turns the receipt into
		// CommittedWithWarning and requests input quarantine; it never rolls the
		// swap back and never runs twice.
		if (mPostCommit)
		{
			try
			{
				mPostCommit();
			}
			catch (const std::exception& error)
			{
				markWarning(std::string("post-commit callback failed: ") + error.what());
			}
			catch (...)
			{
				markWarning("post-commit callback failed: unknown exception");
			}
		}
		return true;
	}

	void ReloadTransaction::abort()
	{
		// Idempotent: repeated abort() calls have no further effect.
		if (mStats.aborted)
		{
			return;
		}
		mStats.aborted = true;
		mStagingScene.reset();
		mStagingRegistry.reset();
		if (mPrepared)
		{
			mPrepared->world.reset();
			mPrepared->previousWorld.reset();
		}
	}
}
