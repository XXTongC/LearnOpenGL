#pragma once

#include <cstdint>
#include <memory>
#include <string>

#include "../engine/serialization/SceneAsset.h"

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
	// Two-zone document reload (design 02 §9.1 / ADR-E016).
	//
	// prepare() runs the whole failable work in private staging containers
	// (temporary World, temporary Scene, cloned AssetRegistry) and never touches
	// the live world/scene/registry. commit() is the non-failing swap zone.
	// abort() (also the destructor when prepare/commit did not run) simply drops
	// the staging containers; the previously running document is untouched.
	struct ReloadTransactionStats
	{
		bool prepared{ false };
		bool committed{ false };
		bool previousWorldEnded{ false };
		bool renderSceneRebuilt{ false };
		bool registryCommitted{ false };
		std::uint64_t generation{ 0 };
		std::string error{};
		int actors{ 0 };
		int meshes{ 0 };
		int lights{ 0 };
		int cameras{ 0 };
		int sceneObjects{ 0 };
		int sceneRoots{ 0 };
	};

	class ReloadTransaction
	{
	public:
		explicit ReloadTransaction(GLframework::AppRuntimeContext& context);
		~ReloadTransaction();

		ReloadTransaction(const ReloadTransaction&) = delete;
		ReloadTransaction& operator=(const ReloadTransaction&) = delete;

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
		void abort();

		bool prepared() const;
		bool committed() const;
		const ReloadTransactionStats& stats() const;

	private:
		GLframework::AppRuntimeContext& mContext;
		ReloadTransactionStats mStats{};
		std::unique_ptr<GLengine::PreparedWorld> mPrepared{};
		std::unique_ptr<GLengine::AssetRegistry> mStagingRegistry{};
		std::shared_ptr<GLframework::Scene> mStagingScene{};
		bool mReplaceRenderScene{ false };
	};

	// Monotonic document generation, bumped exactly once per successful commit.
	std::uint64_t nextDocumentGeneration();
}
