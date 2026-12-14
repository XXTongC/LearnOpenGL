#include "RuntimeReloadTransaction.h"

#include <new>
#include <utility>

#include "../engine/AssetRegistry.h"
#include "../engine/AssetSubsystem.h"
#include "../engine/Engine.h"
#include "../engine/PreparedWorld.h"
#include "../engine/World.h"
#include "../engine/serialization/SceneAssetWorldBuilder.h"
#include "../framework/scene.h"
#include "../tools/sceneSetup/WorldSceneBuilder.h"
#include "../tools/editor/DocumentGeneration.h"
#include "AppRuntimeContext.h"

namespace GL_RUNTIME
{
	std::uint64_t nextDocumentGeneration()
	{
		return GL_EDITOR::advanceSharedDocumentGeneration();
	}

	ReloadTransaction::ReloadTransaction(GLframework::AppRuntimeContext& context)
		: mContext(context)
	{
	}

	ReloadTransaction::~ReloadTransaction()
	{
		if (!mStats.committed)
		{
			abort();
		}
	}

	bool ReloadTransaction::prepare(
		const GLengine::Serialization::SceneAsset& asset,
		bool replaceRenderScene
	)
	{
		mReplaceRenderScene = replaceRenderScene;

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

		GLengine::Serialization::SceneAssetBuildStats buildStats{};
		std::string error;
		if (!GLengine::Serialization::SceneAssetWorldBuilder::build(
			asset,
			*mPrepared->world,
			buildContext,
			&buildStats,
			&error))
		{
			mStats.error = error.empty() ? std::string("scene document build failed") : error;
			abort();
			return false;
		}

		mStats.actors = buildStats.actorsCreated;
		mStats.meshes = buildStats.meshesCreated;
		mStats.lights = buildStats.lightsCreated;
		mStats.cameras = buildStats.camerasCreated;
		mStats.skippedMeshes = buildStats.skippedMeshes;
		mStats.unsupportedObjects = buildStats.unsupportedObjects;
		mStats.unsupportedMaterials = buildStats.unsupportedMaterials;
		mStats.materialErrors = buildStats.materialErrors;
		mStats.missingTextures = buildStats.missingTextures;
		mStats.unresolvedRefs = buildStats.unresolvedRefs;
		mStats.assetMissingFiles = buildStats.assetMissingFiles;
		mStats.strict = mStrict;

		// Strict policy (AC-E5): reject a document that would only degrade. The
		// staging world/scene/registry are dropped by abort(), so the live
		// document keeps every object, descriptor and rendered pixel.
		if (mStrict
			&& (buildStats.skippedMeshes > 0
				|| buildStats.unsupportedObjects > 0
				|| buildStats.unsupportedMaterials > 0
				|| buildStats.materialErrors > 0
				|| buildStats.missingTextures > 0
				|| buildStats.unresolvedRefs > 0
				|| buildStats.assetMissingFiles > 0))
		{
			mStats.strictRejected = true;
			mStats.error = "strict reload rejected the document: skippedMeshes="
				+ std::to_string(buildStats.skippedMeshes)
				+ " unsupportedObjects=" + std::to_string(buildStats.unsupportedObjects)
				+ " unsupportedMaterials=" + std::to_string(buildStats.unsupportedMaterials)
				+ " materialErrors=" + std::to_string(buildStats.materialErrors)
				+ " missingTextures=" + std::to_string(buildStats.missingTextures)
				+ " unresolvedRefs=" + std::to_string(buildStats.unresolvedRefs)
				+ " assetMissingFiles=" + std::to_string(buildStats.assetMissingFiles);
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

		mStats.prepared = true;
		return true;
	}

	bool ReloadTransaction::commit()
	{
		if (!mStats.prepared || mPrepared == nullptr || mPrepared->world == nullptr)
		{
			mStats.error = "reload transaction was not prepared";
			return false;
		}
		if (mStats.committed)
		{
			return true;
		}

		GLengine::Engine* engine = mContext.engineAttachments.engine;
		if (engine == nullptr)
		{
			mStats.error = "engine is not available at commit";
			return false;
		}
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

		// --- Post-commit zone (C), design 02 §9.1 order: 12 = endPlay/detach/
		// release the previous world, 13 = beginPlay/tick/input/render
		// registration of the adopted one. Failures are diagnostics only; the
		// swap already happened and must not be rolled back. ---
		if (mPrepared->previousWorld)
		{
			try
			{
				mPrepared->previousWorld->endPlay();
				mStats.previousWorldEnded = true;
			}
			catch (...)
			{
				mStats.error = "endPlay failed on the previous world";
			}
			mPrepared->previousWorld.reset();
			mStats.oldWorldReleased = (mPrepared->previousWorld == nullptr);
		}
		if (adopted != nullptr && engine->isInitialized())
		{
			try
			{
				adopted->beginPlay();
				mStats.newWorldPlaying = adopted->isPlaying();
			}
			catch (...)
			{
				mStats.error = "beginPlay failed on the adopted world";
			}
		}
		return true;
	}

	void ReloadTransaction::setStrict(bool strict)
	{
		mStrict = strict;
	}

	bool ReloadTransaction::strict() const
	{
		return mStrict;
	}

	void ReloadTransaction::abort()
	{
		mStagingScene.reset();
		mStagingRegistry.reset();
		if (mPrepared)
		{
			mPrepared->world.reset();
			mPrepared->previousWorld.reset();
		}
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
}
