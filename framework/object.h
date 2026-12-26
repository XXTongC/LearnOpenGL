#pragma once
#include "core.h"
#include <cstdint>
#include <memory>
#include <string>

namespace GLframework
{
	enum class ObjectType
	{
		Object,
		Mesh,
		Scene,
		InstancedMesh,
		Light,
	};

	class Object : public std::enable_shared_from_this<Object>
	{
	public:
		
		Object(glm::vec3 position = glm::vec3{0.0f}, float anglex= 0.0f, float angley = 0.0f, float anglez = 0.0f, glm::vec3 scale =glm::vec3{1.0f},ObjectType object = ObjectType::Object)
			:mPosition(position),mAngleX(anglex),mAngleY(angley),mAngleZ(anglez),mScale(scale),mType(object),mSerialId(allocateSerialId())
		{}
		virtual ~Object()
		{
			std::cout << "object destroy" << std::endl;
		}
		std::shared_ptr<Object> getShared() { return shared_from_this(); }
		//parent and children
		void addChild (	std::shared_ptr<Object> obj);
		void addParent(	std::shared_ptr<Object> obj);
		// F6: detach a child without destroying it. Used by the structure
		// commands to remove a render mirror from the scene graph while the
		// World actor's snapshot still owns the object for undo.
		bool removeChild(const std::shared_ptr<Object>& obj);
		std::shared_ptr<Object>						getParent();
		std::vector<std::shared_ptr<Object>>		getChildren();
		const auto& childrenView() const { return mChildren; }

		//setType
		ObjectType getType() const;
		void setType(ObjectType type);

		void setPosition(glm::vec3 pos);
		glm::vec3 getPosition() const;
		//������ת
		void rotateX(float angle);
		void rotateY(float angle);
		void rotateZ(float angle);

		//������ת��
		void setAngleX(float angle);
		void setAngleY(float angle);
		void setAngleZ(float angle);

		float getAngleX() const;
		float getAngleY() const;
		float getAngleZ() const;

		void setScale(glm::vec3 scale);
		glm::vec3 getScale() const;

		void setName(const std::string& name);
		// Shadow casters can opt out individually (the asteroid belt does, its
		// thousands of boulders would otherwise flood the shadow atlas).
		void setCastShadow(bool value);
		bool getCastShadow() const;
		std::string getName() const;

		// Stable identity used by the scene archive. 0 means "not assigned yet";
		// the editor/scene builder assigns ids once and the archive persists them.
		void setSerialId(std::uint64_t value);
		std::uint64_t getSerialId() const;
		static std::uint64_t allocateSerialId();

		glm::mat4 getModelMatrix() const;

		// F2-7 (ADR-E020): absolute world matrix override supplied by the engine-side
		// SceneComponent world cache. The legacy TRS path is untouched; a later local
		// TRS setter clears the override again.
		void setWorldMatrix(const glm::mat4& matrix);
		const glm::mat3& getNormalMatrix() const;
		glm::vec3 getDirection() const;

		// Monotonic counter bumped whenever any object transform or hierarchy
		// changes (including children of a moved parent). Shadow-map caches use
		// it to skip re-rendering depth that cannot have changed.
		static std::uint64_t getTransformRevision();

		// A render proxy owns its hierarchy. Never follow a link back
		// into the producer's scene, even for a dirty parent transform.
		void copyRenderNode(const Object& source, const std::shared_ptr<Object>& parent)
		{
			// The producer's child vector and parent are never render data.
			mPosition = source.mPosition;
			mAngleX = source.mAngleX;
			mAngleY = source.mAngleY;
			mAngleZ = source.mAngleZ;
			mScale = source.mScale;
			mName = source.mName;
			mSerialId = source.mSerialId;
			mCastShadow = source.mCastShadow;
			mType = source.mType;
			mWorldMatrix = source.mWorldMatrix;
			mNormalMatrix = source.mNormalMatrix;
			mLocalMatrix = source.mLocalMatrix;
			mWorldDirty = source.mWorldDirty;
			mNormalDirty = source.mNormalDirty;
			mLocalDirty = source.mLocalDirty;
			mWorldMatrixOverride = source.mWorldMatrixOverride;
			mChildren.clear();
			mParent = parent;
			if (parent) parent->mChildren.push_back(shared_from_this());
		}

	protected:
		glm::vec3 mPosition{ 0.0f };
		float mAngleX{ 0.0f };
		float mAngleY{ 0.0f };
		float mAngleZ{ 0.0f };
		glm::vec3 mScale{ 1.0f };
		std::string mName{};
		std::uint64_t mSerialId{ 0 };
		bool mCastShadow{ true };
		std::vector<std::shared_ptr<Object>>	mChildren;
		// F2-6 (ADR-E011): the parent link is a non-owning observer. Children are
		// owned by mChildren (Scene roots own their trees), so a strong parent
		// reference here would close an ownership cycle and leak every hierarchy.
		std::weak_ptr<Object>					mParent{};
		
		ObjectType mType;

	private:
		const glm::mat4& ensureWorldMatrix() const;
		glm::mat4        buildLocalMatrix() const;
		void             markWorldDirty();

		mutable glm::mat4 mWorldMatrix{ 1.0f };
		mutable glm::mat3 mNormalMatrix{ 1.0f };
		mutable glm::mat4 mLocalMatrix{ 1.0f };
		mutable bool      mWorldDirty{ true };
		mutable bool      mNormalDirty{ true };
		mutable bool      mLocalDirty{ true };
		bool              mWorldMatrixOverride{ false };
	};
}
