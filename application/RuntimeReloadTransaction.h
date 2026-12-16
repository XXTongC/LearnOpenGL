#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "../engine/serialization/SceneAssetWorldBuilder.h"

namespace GLengine
{
	class AssetRegistry;
	class World;
	struct PreparedWorld;
}

namespace GLframework
{
	class Scene;
	struct AppRuntimeContext;
}

namespace GL_RUNTIME
{
	using GLengine::Serialization::LoadPolicy;

	// ISS-W08 (W6): snapshot of the session state a prepared candidate was
	// validated against. `generation` is the shared document generation,
	// `stateRevision` / `operationSerial` come from the edit command stack.
	// A commit whose expected snapshot no longer matches the live session is a
	// StaleCommit: nothing is exchanged and the old document stays active.
	struct SceneSessionStamp
	{
		std::uint64_t generation{ 0 };
		std::uint64_t stateRevision{ 0 };
		std::uint64_t operationSerial{ 0 };

		bool operator==(const SceneSessionStamp& other) const
		{
			return generation == other.generation
				&& stateRevision == other.stateRevision
				&& operationSerial == other.operationSerial;
		}
		bool operator!=(const SceneSessionStamp& other) const { return !(*this == other); }
	};

	// Two-zone document reload (design 02 §9.1 / ADR-E016).
	//
	// prepare() runs the whole failable work in private staging containers
	// (temporary World, temporary Scene, cloned AssetRegistry) and never touches
	// the live world/scene/registry. commit() is the non-failing swap zone.
	// abort() (also the destructor when prepare/commit did not run) simply drops
	// the staging containers; the previously running document is untouched.
	//
	// W6 additions: the camera/light projection plan is derived and validated in
	// prepare() and only applied after a successful commit. A candidate can be
	// consumed at most once (a repeated commit returns StaleCommit and never
	// re-runs the lifecycle). Post-commit callback / lifecycle exceptions turn
	// the receipt into CommittedWithWarning and request input quarantine.
	struct ReloadTransactionStats
	{
		bool prepared{ false };
		bool committed{ false };
		bool committedWithWarning{ false };
		bool quarantineRequired{ false };
		bool duplicateCommit{ false };
		bool staleRejected{ false };
		bool aborted{ false };
		bool previousWorldEnded{ false };
		bool newWorldPlaying{ false };
		bool oldWorldReleased{ false };
		bool renderSceneRebuilt{ false };
		bool registryCommitted{ false };
		bool strict{ false };
		bool strictRejected{ false };
		bool engineInitialized{ false };
		bool previousWorldPresent{ false };
		// W6: camera/light projection plan accepted in prepare and applied at
		// commit, with the resulting render-input statistics.
		bool cameraPlanned{ false };
		bool cameraApplied{ false };
		bool lightsPlanned{ false };
		bool lightsApplied{ false };
		int activeDirectionalId{ 0 };
		std::vector<int> activePointIds{};
		std::uint64_t generation{ 0 };
		std::string error{};
		std::string warning{};
		int actors{ 0 };
		int meshes{ 0 };
		int lights{ 0 };
		int cameras{ 0 };
		int sceneObjects{ 0 };
		int sceneRoots{ 0 };
		int skippedMeshes{ 0 };
		int unsupportedObjects{ 0 };
		int unsupportedLights{ 0 };
		int unsupportedCameras{ 0 };
		int unsupportedMaterials{ 0 };
		int materialErrors{ 0 };
		int missingTextures{ 0 };
		int unresolvedRefs{ 0 };
		int assetMissingFiles{ 0 };
		int assetErrors{ 0 };
	};

	class ReloadTransaction
	{
	public:
		using PostCommitCallback = std::function<void()>;
		using StampProvider = std::function<SceneSessionStamp()>;

		explicit ReloadTransaction(
			GLframework::AppRuntimeContext& context,
			LoadPolicy policy = LoadPolicy::RuntimeCompat);
		~ReloadTransaction();

		ReloadTransaction(const ReloadTransaction&) = delete;
		ReloadTransaction& operator=(const ReloadTransaction&) = delete;

		// W6: optional session snapshot validation. `provider` is queried at
		// prepare (recorded as the expected snapshot) and again at commit; if
		// the live session moved in between the commit is rejected as
		// StaleCommit. Without a provider only the shared generation is checked.
		void setSessionStampProvider(StampProvider provider);

		// W6: optional post-commit callback executed after the swap and the
		// endPlay/beginPlay order. An exception is reported in the receipt as
		// CommittedWithWarning and sets quarantineRequired.
		void setPostCommitCallback(PostCommitCallback callback);

		// A02: optional observation seam around the lifecycle calls of a commit.
		// Phases: "beforeEndPlay", "afterEndPlay", "beforeBeginPlay",
		// "afterBeginPlay". Production leaves it empty; the session verification
		// installs it to read the document / World / selection generation /
		// history from inside the real file-menu adoption chain. Exceptions are
		// swallowed so a probe can never change the commit outcome.
		using LifecycleObserver = std::function<void(const char* phase)>;
		void setLifecycleObserver(LifecycleObserver observer);

		// A02: verification seam that runs at the start of commit(), after prepare
		// recorded the expected stamp and before the stamp is validated. A scenario
		// mutates the document session here to prove the stale-commit rollback path
		// in the real chain. Production leaves it empty.
		void setAfterPrepareHookForVerification(std::function<void()> hook);

		// A02: called right after the new generation has been minted and before
		// the old World's endPlay / the new World's beginPlay run, so observers
		// inside the lifecycle see the new generation everywhere (selection
		// generation included).
		void setGenerationAdvancedCallback(std::function<void(std::uint64_t)> callback);

		// Zone A: build the document into staging containers. The live World,
		// Scene and AssetRegistry are not modified; any failure leaves the
		// previous document fully usable and is reported in stats().error.
		bool prepare(
			const GLengine::Serialization::SceneAsset& asset,
			bool replaceRenderScene
		);

		// Zone B: adopt the prepared world/scene/registry. Only noexcept work
		// happens here (unique_ptr/shared_ptr/map swaps, beginPlay). The previous
		// world is ended right after the swap; an endPlay failure is recorded in
		// the stats but does not roll the commit back (design §9.1 C).
		bool commit();

		// Zone A failure path: drop staging and keep the previous document.
		// Idempotent: repeated abort() calls have no further effect.
		void abort();

		bool prepared() const;
		bool committed() const;
		const ReloadTransactionStats& stats() const;
		bool committedWithWarning() const;

	private:
		bool applyProjectionPlan();

		GLframework::AppRuntimeContext& mContext;
		ReloadTransactionStats mStats{};
		std::unique_ptr<GLengine::PreparedWorld> mPrepared{};
		std::unique_ptr<GLengine::AssetRegistry> mStagingRegistry{};
		std::shared_ptr<GLframework::Scene> mStagingScene{};
		bool mReplaceRenderScene{ false };
		LoadPolicy mPolicy;
		// W6: projection plan staged in prepare. Only the camera/light rows are
		// kept so commit never needs the whole candidate document.
		GLengine::Serialization::SceneAsset mProjectionPlan{};
		bool mHasProjectionPlan{ false };
		bool mHasExpectedStamp{ false };
		SceneSessionStamp mExpectedStamp{};
		StampProvider mStampProvider{};
		PostCommitCallback mPostCommit{};
		LifecycleObserver mLifecycleObserver{};
		std::function<void()> mAfterPrepareHook{};
		std::function<void(std::uint64_t)> mGenerationAdvanced{};
	};

	// Monotonic document generation, bumped exactly once per successful commit.
	std::uint64_t nextDocumentGeneration();
}
