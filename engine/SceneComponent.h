#pragma once

#include <vector>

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

		SceneComponent* getParent() const;
		const std::vector<SceneComponent*>& getChildren() const;
		void attachTo(SceneComponent* parent);
		void detachFromParent();

	private:
		Transform mRelativeTransform{};
		// F2-6: component hierarchy is non-owning. Actor (via its component
		// vector) owns every component; a parent only observes its children and
		// a child only observes its parent, so the graph can never own itself.
		SceneComponent* mParent{ nullptr };
		std::vector<SceneComponent*> mChildren{};
	};
}
