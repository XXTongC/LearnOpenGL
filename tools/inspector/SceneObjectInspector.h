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

namespace GLengine
{
	class World;
}

namespace GL_EDITOR
{
	struct EditorPanelContext;
	struct WorldObjectTransformRoute;

	std::string getCameraTypeName(Camera* camera);
	std::string getObjectDisplayName(const std::shared_ptr<GLframework::Object>& object);
	std::string getObjectTypeName(const std::shared_ptr<GLframework::Object>& object);
	std::string getShadowTypeName(const std::shared_ptr<GLframework::Shadow>& shadow);
	// W7 (task-23): the legacy renderer-object Light/Camera inspectors are
	// editable only outside an editable World-authority session. Inside it the
	// fields are emitted read-only (and a hint points at the Engine World
	// Light/Camera components, which edit through WorldResolved commands).
	bool legacyInspectorEditable(const GLengine::World* engineWorld, bool engineWorldEditable);
	bool legacyInspectorEditable(const EditorPanelContext& panelContext);
	const char* legacyLightInspectorReadOnlyHint();
	const char* legacyCameraInspectorReadOnlyHint();
	PropertyBuilder buildCameraPropertySchema(Camera* camera, bool editable = true);
	PropertyBuilder buildLightPropertySchema(const std::shared_ptr<GLframework::Light>& light, bool editable = true);
	// World-authority W2: object transform Inspector fields routed through the
	// owning World SceneComponent and the command history. Read-only fields
	// (with a reason) when the object is not bound to a live editable World
	// entity; the legacy direct Object setters are never a fallback.
	PropertyBuilder buildWorldObjectTransformPropertySchema(
		const std::shared_ptr<GLframework::Object>& object,
		WorldObjectTransformRoute& route);
	PropertyBuilder buildShadowPropertySchema(const std::shared_ptr<GLframework::Shadow>& shadow);
}
