#pragma once

#include <memory>
#include <string>

#include "PropertySchema.h"

class Camera;

namespace GLframework
{
	class Light;
	class Object;
	class Shadow;
}

namespace GL_EDITOR
{
	struct WorldObjectTransformRoute;

	std::string getCameraTypeName(Camera* camera);
	std::string getObjectDisplayName(const std::shared_ptr<GLframework::Object>& object);
	std::string getObjectTypeName(const std::shared_ptr<GLframework::Object>& object);
	std::string getShadowTypeName(const std::shared_ptr<GLframework::Shadow>& shadow);
	PropertyBuilder buildCameraPropertySchema(Camera* camera);
	PropertyBuilder buildLightPropertySchema(const std::shared_ptr<GLframework::Light>& light);
	PropertyBuilder buildObjectTransformPropertySchema(const std::shared_ptr<GLframework::Object>& object);
	// World-authority W2: object transform Inspector fields routed through the
	// owning World SceneComponent and the command history. Read-only fields
	// (with a reason) when the object is not bound to a live editable World
	// entity; the legacy direct Object setters are never a fallback.
	PropertyBuilder buildWorldObjectTransformPropertySchema(
		const std::shared_ptr<GLframework::Object>& object,
		WorldObjectTransformRoute& route);
	PropertyBuilder buildShadowPropertySchema(const std::shared_ptr<GLframework::Shadow>& shadow);
}
