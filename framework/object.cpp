#include "object.h"
#include "RenderRevision.h"
#include <atomic>

using namespace GLframework;

namespace
{
	std::atomic<std::uint64_t> gTransformRevision{ 0 };
}

std::uint64_t Object::getTransformRevision()
{
	return submittedTransformRevision ? *submittedTransformRevision : gTransformRevision.load();
}

glm::vec3 Object::getDirection() const
{
	auto modelMatrix = glm::mat3(this->getModelMatrix());
	glm::vec3 direction = glm::normalize(-modelMatrix[2]);
	return direction;
}

float Object::getAngleX() const
{
	return mAngleX;
}

float Object::getAngleY() const
{
	return mAngleY;
}

float Object::getAngleZ() const
{
	return mAngleZ;
}

glm::vec3 Object::getPosition() const
{
	return mPosition;
}

glm::mat4 Object::getModelMatrix() const
{
	return ensureWorldMatrix();
}

void Object::setWorldMatrix(const glm::mat4& matrix)
{
	// F2-7 (ADR-E020): the absolute matrix from the engine-side world replaces
	// the parent*local composition for the render mirror (no second parent
	// transform, no TRS decomposition). A later legacy TRS setter clears the
	// override, so the old path keeps its exact behavior.
	mWorldMatrix = matrix;
	mWorldMatrixOverride = true;
	mNormalDirty = true;
	markWorldDirty();
	mWorldDirty = false;
}

const glm::mat3& Object::getNormalMatrix() const
{
	ensureWorldMatrix();
	if (mNormalDirty)
	{
		mNormalMatrix = glm::transpose(glm::inverse(glm::mat3(mWorldMatrix)));
		mNormalDirty = false;
	}
	return mNormalMatrix;
}

const glm::mat4& Object::ensureWorldMatrix() const
{
	if (mWorldMatrixOverride)
	{
		return mWorldMatrix;
	}

	if (mWorldDirty)
	{
		// F2-6: the parent link is weak, so lock it for the duration of the
		// query instead of dereferencing it directly.
		const std::shared_ptr<Object> parent = mParent.lock();
		const glm::mat4 parentModelMatrix = parent
			? parent->ensureWorldMatrix()
			: glm::mat4(1.0f);

		mWorldMatrix = parentModelMatrix
			* glm::translate(glm::mat4(1.0f), mPosition)
			* buildLocalMatrix();

		mWorldDirty = false;
		mNormalDirty = true;
	}
	return mWorldMatrix;
}

glm::mat4 Object::buildLocalMatrix() const
{
	if (mLocalDirty)
	{
		//˳������ -> ��ת -> ƽ��
		glm::mat4 transform{ 1.0f };

		transform = glm::scale(transform, mScale);

		//��ת˳��pitch yaw roll
		transform = glm::rotate(transform, glm::radians(mAngleX), glm::vec3(1.0f, 0.0f, 0.0f));
		transform = glm::rotate(transform, glm::radians(mAngleY), glm::vec3(0.0f, 1.0f, 0.0f));
		transform = glm::rotate(transform, glm::radians(mAngleZ), glm::vec3(0.0f, 0.0f, 1.0f));

		mLocalMatrix = transform;
		mLocalDirty = false;
	}
	return mLocalMatrix;
}

void Object::markWorldDirty()
{
	if (!submittedTransformRevision) ++gTransformRevision;
	mWorldDirty = true;
	mNormalDirty = true;
	for (const auto& child : mChildren)
	{
		if (child != nullptr)
		{
			child->markWorldDirty();
		}
	}
}

glm::vec3 Object::getScale() const
{
	return mScale;
}

void Object::rotateX(float angle)
{
	mWorldMatrixOverride = false;
	mAngleX += angle;
	mLocalDirty = true;
	markWorldDirty();
}

void Object::rotateY(float angle)
{
	mWorldMatrixOverride = false;
	mAngleY += angle;
	mLocalDirty = true;
	markWorldDirty();
}

void Object::rotateZ(float angle)
{
	mWorldMatrixOverride = false;
	mAngleZ += angle;
	mLocalDirty = true;
	markWorldDirty();
}

void Object::setPosition(glm::vec3 pos)
{
	mWorldMatrixOverride = false;
	mPosition = pos;
	markWorldDirty();
}

void Object::setScale(glm::vec3 scale)
{
	mWorldMatrixOverride = false;
	mScale = scale;
	mLocalDirty = true;
	markWorldDirty();
}

void Object::setCastShadow(bool value)
{
	if (mCastShadow == value)
	{
		return;
	}
	mCastShadow = value;
}

bool Object::getCastShadow() const
{
	return mCastShadow;
}

void Object::setSerialId(std::uint64_t value)
{
	mSerialId = value;
}

std::uint64_t Object::getSerialId() const
{
	return mSerialId;
}

std::uint64_t Object::allocateSerialId()
{
	static std::atomic<std::uint64_t> counter{ 0 };
	return ++counter;
}

void Object::setName(const std::string& name)
{
	mName = name;
}

std::string Object::getName() const
{
	return mName;
}

void Object::addChild(std::shared_ptr<Object> obj)
{
	if (!obj || obj.get() == this)
	{
		std::cout << "obj cannot be added as its own child. \n";
		return;
	}

	// F2-6: reject cycles (obj being one of our ancestors). A weak parent link
	// no longer leaks in this case, but the hierarchy walk would still recurse
	// forever.
	for (std::shared_ptr<Object> ancestor = getParent(); ancestor; ancestor = ancestor->getParent())
	{
		if (ancestor == obj)
		{
			std::cout << "obj cannot be added as a child of its descendant. \n";
			return;
		}
	}

	// 1. ����Ƿ�����������������
	if(std::find(mChildren.begin(), mChildren.end(), obj) !=mChildren.end())
	{
		std::cout << "obj has been added in this Object. \n";
		return;
	}

	// 2. ���뺢��
	mChildren.push_back(obj);
	// 3. �����¼���ĺ������ĸ�����˭
	obj->mParent = this->getShared();
	obj->markWorldDirty();
}

std::vector<std::shared_ptr<Object>> Object::getChildren()
{
	return mChildren;
}

std::shared_ptr<Object> Object::getParent()
{
	return mParent.lock();
}

void Object::addParent(std::shared_ptr<Object> obj)
{
	if (obj.get() == this)
	{
		std::cout << "obj cannot be its own parent. \n";
		return;
	}

	mParent = obj;
	markWorldDirty();
}

bool Object::removeChild(const std::shared_ptr<Object>& obj)
{
	if (!obj)
	{
		return false;
	}

	const auto it = std::find(mChildren.begin(), mChildren.end(), obj);
	if (it == mChildren.end())
	{
		return false;
	}
	mChildren.erase(it);
	// F6: only clear the back link when it still points at this parent; the
	// child is usually going to be re-attached to another parent right away.
	if (const auto parent = obj->mParent.lock(); parent.get() == this)
	{
		obj->mParent.reset();
	}
	obj->markWorldDirty();
	return true;
}

ObjectType Object::getType() const
{
	return mType;
}

void Object::setType(ObjectType type)
{
	mType = type;
}

void Object::setAngleX(float angle)
{
	mWorldMatrixOverride = false;
	mAngleX = angle;
	mLocalDirty = true;
	markWorldDirty();
}

void Object::setAngleY(float angle)
{
	mWorldMatrixOverride = false;
	mAngleY = angle;
	mLocalDirty = true;
	markWorldDirty();
}

void Object::setAngleZ(float angle)
{
	mWorldMatrixOverride = false;
	mAngleZ = angle;
	mLocalDirty = true;
	markWorldDirty();
}
