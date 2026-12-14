#pragma once

#include <vector>

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include "engine/ActorComponent.h"
#include "engine/Transform.h"

namespace GLengine
{
	class SceneComponent : public ActorComponent
	{
	public:
		explicit SceneComponent(std::string name = {});
		~SceneComponent() override;

		const Transform& getRelativeTransform() const;
		void setRelativeTransform(const Transform& transform);

		// F2-7 (ADR-E020): the authoritative world matrix of the component. It
		// is composed exactly like GLframework::Object (parent * translation *
		// scale * rotation X/Y/Z) so the render mirror built from it stays
		// pixel-identical to the legacy TRS path. The cache is invalidated by
		// any relative transform or hierarchy change, including ancestors'.
		const glm::mat4& getWorldMatrix() const;
		glm::vec3 getWorldPosition() const;

		SceneComponent* getParent() const;
		const std::vector<SceneComponent*>& getChildren() const;
		// F6-1: returns false when the attachment would create a cycle (the
		// caller keeps the old parent). Attaching to the current parent or to
		// nullptr is a successful no-op / detach.
		bool wouldCreateAttachmentCycle(const SceneComponent* newParent) const;
		bool attachTo(SceneComponent* parent);
		void detachFromParent();

	private:
		glm::mat4 buildLocalMatrix() const;
		void markWorldDirty();

		Transform mRelativeTransform{};
		// F2-6: component hierarchy is non-owning. Actor (via its component
		// vector) owns every component; a parent only observes its children and
		// a child only observes its parent, so the graph can never own itself.
		SceneComponent* mParent{ nullptr };
		std::vector<SceneComponent*> mChildren{};
		mutable glm::mat4 mWorldMatrix{ 1.0f };
		mutable bool mWorldDirty{ true };
	};
}
