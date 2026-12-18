#pragma once
#include "../framework/object.h"
#include "../framework/geometry.h"
#include "../materials/material.h"

namespace GLframework
{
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
	private:
		std::shared_ptr<Geometry> mGeometry{ nullptr };
		std::shared_ptr<Material> mMaterial{ nullptr };
	};


}
