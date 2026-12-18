#pragma once

#include "VisibilityView.h"
#include <memory>
#include <vector>

class Camera;

namespace GLframework
{
	class Mesh;
	class Object;
	class Scene;

	class RenderQueue
	{
	public:
		void build(const std::shared_ptr<Scene>& scene, Camera* camera);
		// C7: merges per-frame VFX attachment meshes into the render queues.
		// The extra list is classified like scene meshes (PBR / legacy, opaque
		// only) and visibility-tested, but its entries never enter the scene
		// tree, the shadow candidates or the transparent queues. The original
		// build(scene, camera) is equivalent to passing an empty extra list.
		void build(const std::shared_ptr<Scene>& scene, Camera* camera, const std::vector<std::shared_ptr<Mesh>>& extraOpaqueMeshes);
		void clear();
		// All opaque candidates, independent of camera visibility. Each shadow
		// pass applies its own cast flags and light view.
		const auto& getShadowCandidates() const { return mShadowCandidates; }
		const VisibilityStats& visibilityStats() const { return mVisibility; }

		const std::vector<std::shared_ptr<Mesh>>& getOpacityObjects() const;
		const std::vector<std::shared_ptr<Mesh>>& getTransparentObjects() const;
		const std::vector<std::shared_ptr<Mesh>>& getLegacyOpacityObjects() const;
		const std::vector<std::shared_ptr<Mesh>>& getLegacyTransparentObjects() const;
		const std::vector<std::shared_ptr<Mesh>>& getPbrOpacityObjects() const;
		const std::vector<std::shared_ptr<Mesh>>& getPbrTransparentObjects() const;
		// The merged VFX attachment meshes (in presentation order). They are a
		// subset of getOpacityObjects() / the PBR or legacy opaque queues and
		// are never part of getShadowCandidates().
		const std::vector<std::shared_ptr<Mesh>>& getExtraOpaqueObjects() const { return mExtraOpaqueObjects; }

	private:
		void projectObject(const std::shared_ptr<Object>& object, const VisibilityView& view);
		void enqueue(const std::shared_ptr<Mesh>& mesh, const VisibilityView& view);
		void enqueueExtra(const std::shared_ptr<Mesh>& mesh, const VisibilityView& view);
		VisibilityStats mVisibility{};
		std::vector<std::shared_ptr<Mesh>> mShadowCandidates;
		std::vector<std::shared_ptr<Mesh>> mExtraOpaqueObjects;
		void sortTransparentObjects(Camera* camera, std::vector<std::shared_ptr<Mesh>>& objects);

		std::vector<std::shared_ptr<Mesh>> mOpacityObjects;
		std::vector<std::shared_ptr<Mesh>> mTransparentObjects;
		std::vector<std::shared_ptr<Mesh>> mLegacyOpacityObjects;
		std::vector<std::shared_ptr<Mesh>> mLegacyTransparentObjects;
		std::vector<std::shared_ptr<Mesh>> mPbrOpacityObjects;
		std::vector<std::shared_ptr<Mesh>> mPbrTransparentObjects;
	};
}
