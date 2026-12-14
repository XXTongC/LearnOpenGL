#include "engine/SceneComponent.h"

#include <algorithm>
#include <utility>

#include <glm/glm.hpp>

using namespace GLengine;

SceneComponent::SceneComponent(std::string name)
	: ActorComponent(std::move(name))
{
}

SceneComponent::~SceneComponent()
{
	// Detach first so the parent's child list never keeps a dangling pointer,
	// then orphan the children (they are owned by the Actor, not by us).
	detachFromParent();
	for (SceneComponent* child : mChildren)
	{
		if (child)
		{
			child->mParent = nullptr;
		}
	}
}

const Transform& SceneComponent::getRelativeTransform() const
{
	return mRelativeTransform;
}

void SceneComponent::setRelativeTransform(const Transform& transform)
{
	mRelativeTransform = transform;
	markWorldDirty();
}

const glm::mat4& SceneComponent::getWorldMatrix() const
{
	if (mWorldDirty)
	{
		const glm::mat4 parentMatrix = mParent
			? mParent->getWorldMatrix()
			: glm::mat4(1.0f);
		mWorldMatrix = parentMatrix
			* glm::translate(glm::mat4(1.0f), glm::vec3(
				mRelativeTransform.location.x,
				mRelativeTransform.location.y,
				mRelativeTransform.location.z))
			* buildLocalMatrix();
		mWorldDirty = false;
	}
	return mWorldMatrix;
}

glm::vec3 SceneComponent::getWorldPosition() const
{
	const glm::mat4& worldMatrix = getWorldMatrix();
	return glm::vec3(worldMatrix[3]);
}

glm::mat4 SceneComponent::buildLocalMatrix() const
{
	// Same composition as GLframework::Object::buildLocalMatrix (scale, then
	// rotation X/Y/Z); the translation term is applied by getWorldMatrix. F2-7
	// keeps the two paths bit-compatible so mirrored renders do not shift.
	glm::mat4 transform{ 1.0f };
	const Transform& relative = mRelativeTransform;
	transform = glm::scale(transform, glm::vec3(
		relative.scale.x,
		relative.scale.y,
		relative.scale.z));
	transform = glm::rotate(transform, glm::radians(relative.rotation.x), glm::vec3(1.0f, 0.0f, 0.0f));
	transform = glm::rotate(transform, glm::radians(relative.rotation.y), glm::vec3(0.0f, 1.0f, 0.0f));
	transform = glm::rotate(transform, glm::radians(relative.rotation.z), glm::vec3(0.0f, 0.0f, 1.0f));
	return transform;
}

void SceneComponent::markWorldDirty()
{
	mWorldDirty = true;
	for (SceneComponent* child : mChildren)
	{
		if (child)
		{
			child->markWorldDirty();
		}
	}
}

SceneComponent* SceneComponent::getParent() const
{
	return mParent;
}

const std::vector<SceneComponent*>& SceneComponent::getChildren() const
{
	return mChildren;
}

bool SceneComponent::wouldCreateAttachmentCycle(const SceneComponent* newParent) const
{
	// F2-6/F6-1: the parent being one of our descendants would close a loop.
	for (const SceneComponent* ancestor = newParent; ancestor; ancestor = ancestor->mParent)
	{
		if (ancestor == this)
		{
			return true;
		}
	}
	return false;
}

bool SceneComponent::attachTo(SceneComponent* parent)
{
	if (mParent == parent)
	{
		return true;
	}

	if (parent == this || wouldCreateAttachmentCycle(parent))
	{
		// F6-1: structured rejection instead of the silent F2-6 early return;
		// the hierarchy is left untouched so callers can roll back the command.
		return false;
	}

	detachFromParent();
	mParent = parent;
	if (mParent)
	{
		mParent->mChildren.push_back(this);
	}
	markWorldDirty();
	return true;
}

void SceneComponent::detachFromParent()
{
	if (!mParent)
	{
		return;
	}

	auto& siblings = mParent->mChildren;
	siblings.erase(std::remove(siblings.begin(), siblings.end(), this), siblings.end());
	mParent = nullptr;
	markWorldDirty();
}
