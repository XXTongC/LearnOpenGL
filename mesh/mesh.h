#pragma once
#include "../framework/object.h"
#include "../framework/geometry.h"
#include "../materials/material.h"

namespace GLframework
{
	struct WorldBounds
	{
		glm::vec3 minimum{};
		glm::vec3 maximum{};
	};

	class Mesh:public Object
	{
	public:
		Mesh(std::shared_ptr<Geometry> geometry,std::shared_ptr<Material> material)
			:mGeometry(geometry),mMaterial(material)
		{
			this->setType(ObjectType::Mesh);
		}
		~Mesh(){}
		void setGeometry(std::shared_ptr<Geometry> geometry);
		void setMaterial(std::shared_ptr<Material> material);
		std::shared_ptr<Geometry> getGeometry() const;
		std::shared_ptr<Material> getMaterial() const;
		// Read-only view of the material slot without bumping the shared_ptr
		// refcount; used by hot per-frame render loops that only need identity.
		const std::shared_ptr<Material>& getMaterialRef() const;
		// Null means the base geometry cannot conservatively bound this draw.
		const WorldBounds* worldBounds() const;
		// Zero for live meshes. A frozen render proxy keeps this source
		// identity across slots until the geometry or material is replaced.
		void setFrozenCasterId(std::uint64_t id) { mFrozenCasterId = id; }
		std::uint64_t frozenCasterId() const { return mFrozenCasterId; }
	private:
		std::uint64_t mFrozenCasterId{};
		mutable glm::mat4 mBoundsModel{ 1.0f };
		mutable WorldBounds mCachedBounds{};
		mutable bool mBoundsValid{ false };
		std::shared_ptr<Geometry> mGeometry{ nullptr };
		std::shared_ptr<Material> mMaterial{ nullptr };
	};


}
