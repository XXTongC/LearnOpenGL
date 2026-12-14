#include "EditorGizmo.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>
#include <utility>

#include "../../third_party/imgui/imgui.h"
#include "../../engine/Actor.h"
#include "../../engine/ActorAdapters.h"
#include "../../engine/ActorComponent.h"
#include "../../engine/Level.h"
#include "../../engine/SceneComponent.h"
#include "../../engine/World.h"
#include "../../framework/object.h"
#include "../../light/light.h"
#include "../../mesh/mesh.h"
#include "DocumentGeneration.h"
#include "EditCommand.h"
#include "EditorPropertyCommands.h"
#include "EditGesture.h"

namespace GL_EDITOR
{
	namespace
	{
		constexpr float kGizmoEpsilon = 1e-6f;
		constexpr float kGizmoPi = 3.14159265358979323846f;
		constexpr int kGizmoRingSegments = 48;

		bool isFiniteVec2(const glm::vec2& value)
		{
			return std::isfinite(value.x) && std::isfinite(value.y);
		}

		bool isFiniteVec3(const glm::vec3& value)
		{
			return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z);
		}

		bool isFiniteMat4(const glm::mat4& matrix)
		{
			for (int column = 0; column < 4; ++column)
			{
				for (int row = 0; row < 4; ++row)
				{
					if (!std::isfinite(matrix[column][row]))
					{
						return false;
					}
				}
			}
			return true;
		}

		glm::vec3 axisVector(int axis)
		{
			if (axis == 0) return glm::vec3(1.0f, 0.0f, 0.0f);
			if (axis == 1) return glm::vec3(0.0f, 1.0f, 0.0f);
			return glm::vec3(0.0f, 0.0f, 1.0f);
		}

		// World-space basis vectors of the ring that rotates around `axis`.
		void ringBasis(int axis, glm::vec3* u, glm::vec3* v)
		{
			if (axis == 0)
			{
				*u = glm::vec3(0.0f, 1.0f, 0.0f);
				*v = glm::vec3(0.0f, 0.0f, 1.0f);
			}
			else if (axis == 1)
			{
				*u = glm::vec3(0.0f, 0.0f, 1.0f);
				*v = glm::vec3(1.0f, 0.0f, 0.0f);
			}
			else
			{
				*u = glm::vec3(1.0f, 0.0f, 0.0f);
				*v = glm::vec3(0.0f, 1.0f, 0.0f);
			}
		}

		bool projectGizmoPoint(const EditorGizmoView& view, const glm::vec3& world, glm::vec2* outScreen)
		{
			if (!outScreen || !isFiniteVec3(world))
			{
				return false;
			}
			const glm::mat4 viewProjection = view.projection * view.view;
			const glm::vec4 clip = viewProjection * glm::vec4(world, 1.0f);
			if (!std::isfinite(clip.x) || !std::isfinite(clip.y) || !std::isfinite(clip.z) || !std::isfinite(clip.w))
			{
				return false;
			}
			if (clip.w <= kGizmoEpsilon)
			{
				return false;
			}
			const float ndcX = clip.x / clip.w;
			const float ndcY = clip.y / clip.w;
			if (!std::isfinite(ndcX) || !std::isfinite(ndcY))
			{
				return false;
			}
			outScreen->x = static_cast<float>(view.contentRect.x) + (ndcX * 0.5f + 0.5f) * static_cast<float>(view.contentRect.width);
			outScreen->y = static_cast<float>(view.contentRect.y) + (0.5f - ndcY * 0.5f) * static_cast<float>(view.contentRect.height);
			return isFiniteVec2(*outScreen);
		}

		float distancePointToSegment(const glm::vec2& point, const glm::vec2& a, const glm::vec2& b, float* outT = nullptr)
		{
			const glm::vec2 ab = b - a;
			const float lengthSquared = glm::dot(ab, ab);
			float t = 0.0f;
			if (lengthSquared > 1e-12f)
			{
				t = glm::clamp(glm::dot(point - a, ab) / lengthSquared, 0.0f, 1.0f);
			}
			if (outT)
			{
				*outT = t;
			}
			return glm::length(point - (a + ab * t));
		}

		bool pointInConvexQuad(const glm::vec2& point, const glm::vec2 quad[4])
		{
			bool hasPositive = false;
			bool hasNegative = false;
			for (int i = 0; i < 4; ++i)
			{
				const glm::vec2 a = quad[i];
				const glm::vec2 b = quad[(i + 1) % 4];
				const float cross = (b.x - a.x) * (point.y - a.y) - (b.y - a.y) * (point.x - a.x);
				if (cross > kGizmoEpsilon) hasPositive = true;
				if (cross < -kGizmoEpsilon) hasNegative = true;
			}
			return !(hasPositive && hasNegative);
		}

		struct PlaneHandleAxes
		{
			int axisA{ -1 };
			int axisB{ -1 };
			int normal{ -1 };
		};

		PlaneHandleAxes planeHandleAxes(EditorGizmoHandle handle)
		{
			switch (handle)
			{
			case EditorGizmoHandle::TranslateXY: return { 0, 1, 2 };
			case EditorGizmoHandle::TranslateXZ: return { 0, 2, 1 };
			case EditorGizmoHandle::TranslateYZ: return { 1, 2, 0 };
			default: return {};
			}
		}

		EditorGizmoHandle axisHandle(EditorGizmoMode mode, int axis)
		{
			if (mode == EditorGizmoMode::Translate)
			{
				if (axis == 0) return EditorGizmoHandle::TranslateX;
				if (axis == 1) return EditorGizmoHandle::TranslateY;
				return EditorGizmoHandle::TranslateZ;
			}
			if (mode == EditorGizmoMode::Rotate)
			{
				if (axis == 0) return EditorGizmoHandle::RotateX;
				if (axis == 1) return EditorGizmoHandle::RotateY;
				return EditorGizmoHandle::RotateZ;
			}
			if (axis == 0) return EditorGizmoHandle::ScaleX;
			if (axis == 1) return EditorGizmoHandle::ScaleY;
			return EditorGizmoHandle::ScaleZ;
		}

		ImU32 gizmoAxisColor(int axis)
		{
			if (axis == 0) return IM_COL32(0xE0, 0x5A, 0x5A, 0xFF);
			if (axis == 1) return IM_COL32(0x5F, 0xD0, 0x6A, 0xFF);
			return IM_COL32(0x5A, 0x9B, 0xE0, 0xFF);
		}

		ImU32 gizmoActiveColor()
		{
			return IM_COL32(0xFF, 0xB3, 0x47, 0xFF);
		}

		ImU32 gizmoColorFor(EditorGizmoHandle handle, EditorGizmoHandle activeHandle)
		{
			if (handle == activeHandle)
			{
				return gizmoActiveColor();
			}
			const int axis = editorGizmoHandleAxis(handle);
			return axis >= 0 ? gizmoAxisColor(axis) : gizmoActiveColor();
		}

		ImU32 gizmoFillFor(EditorGizmoHandle handle, EditorGizmoHandle activeHandle, float alpha)
		{
			const ImU32 color = gizmoColorFor(handle, activeHandle);
			ImVec4 value = ImGui::ColorConvertU32ToFloat4(color);
			value.w = alpha;
			return ImGui::ColorConvertFloat4ToU32(value);
		}

		std::shared_ptr<GLframework::Object> ownedObjectOfSceneComponent(GLengine::SceneComponent* sceneComponent);

		// Resolves the live SceneComponent for a drag/undo. The owning render
		// object is matched first (works for components without a persistent
		// id, e.g. hand-built probe worlds); a non-empty persistent id is the
		// fallback when the mirror object was rebuilt with the same identity.
		GLengine::SceneComponent* findSceneComponentByPersistentId(
			GLengine::World* world,
			const std::string& persistentId,
			const GLframework::Object* object = nullptr)
		{
			if (!world || (persistentId.empty() && object == nullptr))
			{
				return nullptr;
			}
			GLengine::Level* level = world->getPersistentLevel();
			if (!level)
			{
				return nullptr;
			}
			for (const auto& actor : level->getActors())
			{
				if (!actor)
				{
					continue;
				}
				for (const auto& component : actor->getComponents())
				{
					auto* sceneComponent = dynamic_cast<GLengine::SceneComponent*>(component.get());
					if (!sceneComponent)
					{
						continue;
					}
					if (object != nullptr && ownedObjectOfSceneComponent(sceneComponent).get() == object)
					{
						return sceneComponent;
					}
					if (!persistentId.empty() && sceneComponent->getPersistentId() == persistentId)
					{
						return sceneComponent;
					}
				}
			}
			return nullptr;
		}

		std::shared_ptr<GLframework::Object> ownedObjectOfSceneComponent(GLengine::SceneComponent* sceneComponent)
		{
			if (!sceneComponent)
			{
				return nullptr;
			}
			if (auto* legacy = dynamic_cast<GLengine::LegacyObjectComponent*>(sceneComponent))
			{
				return legacy->getObject();
			}
			if (auto* mesh = dynamic_cast<GLengine::MeshComponent*>(sceneComponent))
			{
				return std::static_pointer_cast<GLframework::Object>(mesh->getMesh());
			}
			if (auto* light = dynamic_cast<GLengine::LightComponent*>(sceneComponent))
			{
				return std::static_pointer_cast<GLframework::Object>(light->getLight());
			}
			return nullptr;
		}

		// Intersects the camera ray through a logical-pixel point with the plane
		// (planePoint, planeNormal). Works for perspective and orthographic
		// projections by unprojecting the near/far points through the inverse
		// view-projection.
		bool gizmoRayPlanePoint(
			const EditorGizmoView& view,
			const glm::vec2& screen,
			const glm::vec3& planePoint,
			const glm::vec3& planeNormal,
			glm::vec3* outPoint)
		{
			if (!outPoint || view.contentRect.width <= 0.0 || view.contentRect.height <= 0.0)
			{
				return false;
			}
			const float ndcX = static_cast<float>((screen.x - static_cast<float>(view.contentRect.x)) / static_cast<float>(view.contentRect.width) * 2.0 - 1.0);
			const float ndcY = static_cast<float>(1.0 - (screen.y - static_cast<float>(view.contentRect.y)) / static_cast<float>(view.contentRect.height) * 2.0);
			const glm::mat4 inverseViewProjection = glm::inverse(view.projection * view.view);
			if (!isFiniteMat4(inverseViewProjection))
			{
				return false;
			}
			const glm::vec4 nearHomogeneous = inverseViewProjection * glm::vec4(ndcX, ndcY, -1.0f, 1.0f);
			const glm::vec4 farHomogeneous = inverseViewProjection * glm::vec4(ndcX, ndcY, 1.0f, 1.0f);
			if (!std::isfinite(nearHomogeneous.w) || !std::isfinite(farHomogeneous.w)
				|| std::fabs(nearHomogeneous.w) < 1e-9f || std::fabs(farHomogeneous.w) < 1e-9f)
			{
				return false;
			}
			const glm::vec3 nearPoint = glm::vec3(nearHomogeneous) / nearHomogeneous.w;
			const glm::vec3 farPoint = glm::vec3(farHomogeneous) / farHomogeneous.w;
			if (!isFiniteVec3(nearPoint) || !isFiniteVec3(farPoint))
			{
				return false;
			}
			const glm::vec3 direction = farPoint - nearPoint;
			const float denominator = glm::dot(direction, planeNormal);
			if (std::fabs(denominator) < 1e-8f)
			{
				return false;
			}
			const float t = glm::dot(planePoint - nearPoint, planeNormal) / denominator;
			if (!std::isfinite(t))
			{
				return false;
			}
			*outPoint = nearPoint + direction * t;
			return isFiniteVec3(*outPoint);
		}

		float planeQuadDistance(const EditorGizmoScreenLayout& layout, EditorGizmoHandle handle, const glm::vec2& cursor)
		{
			const PlaneHandleAxes axes = planeHandleAxes(handle);
			if (axes.axisA < 0 || axes.axisB < 0)
			{
				return std::numeric_limits<float>::infinity();
			}
			const glm::vec2 a = layout.axisTip[axes.axisA] - layout.pivot;
			const glm::vec2 b = layout.axisTip[axes.axisB] - layout.pivot;
			const glm::vec2 quad[4] = {
				layout.pivot + a * kEditorGizmoPlaneInnerFactor + b * kEditorGizmoPlaneInnerFactor,
				layout.pivot + a * kEditorGizmoPlaneOuterFactor + b * kEditorGizmoPlaneInnerFactor,
				layout.pivot + a * kEditorGizmoPlaneOuterFactor + b * kEditorGizmoPlaneOuterFactor,
				layout.pivot + a * kEditorGizmoPlaneInnerFactor + b * kEditorGizmoPlaneOuterFactor,
			};
			if (!pointInConvexQuad(cursor, quad))
			{
				return std::numeric_limits<float>::infinity();
			}
			const glm::vec2 center = layout.pivot + (a + b) * (0.5f * (kEditorGizmoPlaneInnerFactor + kEditorGizmoPlaneOuterFactor));
			return glm::length(cursor - center);
		}

		// Distance from the cursor to the projected rotation ring of `axis`.
		float ringDistance(const EditorGizmoView& view, const EditorGizmoScreenLayout& layout, const glm::vec3& pivotWorld, int axis, const glm::vec2& cursor)
		{
			glm::vec3 u, v;
			ringBasis(axis, &u, &v);
			float best = std::numeric_limits<float>::infinity();
			glm::vec2 previous{ 0.0f };
			bool hasPrevious = false;
			for (int i = 0; i <= kGizmoRingSegments; ++i)
			{
				const float angle = (2.0f * kGizmoPi * static_cast<float>(i)) / static_cast<float>(kGizmoRingSegments);
				const glm::vec3 world = pivotWorld + (u * std::cos(angle) + v * std::sin(angle)) * layout.ringRadiusWorld;
				glm::vec2 screen{ 0.0f };
				if (!projectGizmoPoint(view, world, &screen))
				{
					hasPrevious = false;
					continue;
				}
				if (hasPrevious)
				{
					best = std::min(best, distancePointToSegment(cursor, previous, screen));
				}
				previous = screen;
				hasPrevious = true;
			}
			return best;
		}

		bool vec3NearlyEqual(const glm::vec3& a, const glm::vec3& b, float epsilon = 1e-7f)
		{
			return std::fabs(a.x - b.x) <= epsilon && std::fabs(a.y - b.y) <= epsilon && std::fabs(a.z - b.z) <= epsilon;
		}
	}

	const char* editorGizmoModeName(EditorGizmoMode mode)
	{
		switch (mode)
		{
		case EditorGizmoMode::Translate: return "translate";
		case EditorGizmoMode::Rotate: return "rotate";
		case EditorGizmoMode::Scale: return "scale";
		default: return "unknown";
		}
	}

	const char* editorGizmoHandleName(EditorGizmoHandle handle)
	{
		switch (handle)
		{
		case EditorGizmoHandle::TranslateX: return "TranslateX";
		case EditorGizmoHandle::TranslateY: return "TranslateY";
		case EditorGizmoHandle::TranslateZ: return "TranslateZ";
		case EditorGizmoHandle::TranslateXY: return "TranslateXY";
		case EditorGizmoHandle::TranslateXZ: return "TranslateXZ";
		case EditorGizmoHandle::TranslateYZ: return "TranslateYZ";
		case EditorGizmoHandle::RotateX: return "RotateX";
		case EditorGizmoHandle::RotateY: return "RotateY";
		case EditorGizmoHandle::RotateZ: return "RotateZ";
		case EditorGizmoHandle::ScaleX: return "ScaleX";
		case EditorGizmoHandle::ScaleY: return "ScaleY";
		case EditorGizmoHandle::ScaleZ: return "ScaleZ";
		case EditorGizmoHandle::ScaleUniform: return "ScaleUniform";
		default: return "None";
		}
	}

	const char* editorGizmoFieldName(EditorGizmoField field)
	{
		switch (field)
		{
		case EditorGizmoField::Location: return "Location";
		case EditorGizmoField::Rotation: return "Rotation";
		case EditorGizmoField::Scale: return "Scale";
		default: return "Unknown";
		}
	}

	bool editorGizmoHandleIsTranslate(EditorGizmoHandle handle)
	{
		switch (handle)
		{
		case EditorGizmoHandle::TranslateX:
		case EditorGizmoHandle::TranslateY:
		case EditorGizmoHandle::TranslateZ:
		case EditorGizmoHandle::TranslateXY:
		case EditorGizmoHandle::TranslateXZ:
		case EditorGizmoHandle::TranslateYZ:
			return true;
		default:
			return false;
		}
	}

	bool editorGizmoHandleIsRotate(EditorGizmoHandle handle)
	{
		return handle == EditorGizmoHandle::RotateX || handle == EditorGizmoHandle::RotateY || handle == EditorGizmoHandle::RotateZ;
	}

	bool editorGizmoHandleIsScale(EditorGizmoHandle handle)
	{
		switch (handle)
		{
		case EditorGizmoHandle::ScaleX:
		case EditorGizmoHandle::ScaleY:
		case EditorGizmoHandle::ScaleZ:
		case EditorGizmoHandle::ScaleUniform:
			return true;
		default:
			return false;
		}
	}

	bool editorGizmoHandleMatchesMode(EditorGizmoHandle handle, EditorGizmoMode mode)
	{
		switch (mode)
		{
		case EditorGizmoMode::Translate: return editorGizmoHandleIsTranslate(handle);
		case EditorGizmoMode::Rotate: return editorGizmoHandleIsRotate(handle);
		case EditorGizmoMode::Scale: return editorGizmoHandleIsScale(handle);
		default: return false;
		}
	}

	int editorGizmoHandleAxis(EditorGizmoHandle handle)
	{
		switch (handle)
		{
		case EditorGizmoHandle::TranslateX:
		case EditorGizmoHandle::RotateX:
		case EditorGizmoHandle::ScaleX:
			return 0;
		case EditorGizmoHandle::TranslateY:
		case EditorGizmoHandle::RotateY:
		case EditorGizmoHandle::ScaleY:
			return 1;
		case EditorGizmoHandle::TranslateZ:
		case EditorGizmoHandle::RotateZ:
		case EditorGizmoHandle::ScaleZ:
			return 2;
		// Plane handles: the axis index is the plane normal.
		case EditorGizmoHandle::TranslateXY: return 2;
		case EditorGizmoHandle::TranslateXZ: return 1;
		case EditorGizmoHandle::TranslateYZ: return 0;
		default: return -1;
		}
	}

	EditorGizmoView makeEditorGizmoView(const PickFrame& frame)
	{
		EditorGizmoView view{};
		view.valid = frame.valid;
		view.documentGeneration = frame.documentGeneration;
		view.contentRect = frame.contentRect;
		// PickFrame stores the matrices row-major (frame[row * 4 + column]),
		// glm is column-major (matrix[column][row]).
		for (int column = 0; column < 4; ++column)
		{
			for (int row = 0; row < 4; ++row)
			{
				view.view[column][row] = frame.viewMatrix[row * 4 + column];
				view.projection[column][row] = frame.projectionMatrix[row * 4 + column];
			}
		}
		return view;
	}

	bool resolveEditorGizmoTarget(
		GLengine::World* world,
		bool worldEditable,
		const std::shared_ptr<GLframework::Object>& object,
		EditorGizmoTarget* out)
	{
		if (!out)
		{
			return false;
		}
		*out = EditorGizmoTarget{};
		if (!object || !world)
		{
			return false;
		}
		GLengine::Level* level = world->getPersistentLevel();
		if (!level)
		{
			return false;
		}
		GLengine::SceneComponent* found = nullptr;
		for (const auto& actor : level->getActors())
		{
			if (!actor)
			{
				continue;
			}
			for (const auto& component : actor->getComponents())
			{
				auto* sceneComponent = dynamic_cast<GLengine::SceneComponent*>(component.get());
				if (!sceneComponent)
				{
					continue;
				}
				if (ownedObjectOfSceneComponent(sceneComponent).get() == object.get())
				{
					found = sceneComponent;
					break;
				}
			}
			if (found)
			{
				break;
			}
		}
		if (!found)
		{
			return false;
		}

		const GLengine::Transform transform = found->getRelativeTransform();
		out->relativeLocation = glm::vec3(transform.location.x, transform.location.y, transform.location.z);
		out->relativeRotation = glm::vec3(transform.rotation.x, transform.rotation.y, transform.rotation.z);
		out->relativeScale = glm::vec3(transform.scale.x, transform.scale.y, transform.scale.z);
		out->worldPosition = found->getWorldPosition();
		out->parentWorld = found->getParent() ? found->getParent()->getWorldMatrix() : glm::mat4(1.0f);
		out->parentWorldInverse = glm::inverse(out->parentWorld);
		out->objectSerial = object->getSerialId();
		out->documentGeneration = sharedDocumentGeneration();
		out->persistentId = found->getPersistentId();
		if (out->persistentId.empty())
		{
			out->persistentId = "object-id:" + std::to_string(found->getObjectId());
		}
		out->writable = worldEditable && object->getType() != GLframework::ObjectType::InstancedMesh;
		if (!isFiniteMat4(out->parentWorld) || !isFiniteMat4(out->parentWorldInverse) || !isFiniteVec3(out->worldPosition))
		{
			out->writable = false;
		}

		GLengine::World* capturedWorld = world;
		std::shared_ptr<GLframework::Object> mirror = object;
		const std::string persistentId = out->persistentId;
		out->resolveComponent = [capturedWorld, persistentId, mirror]() -> GLengine::SceneComponent*
		{
			return findSceneComponentByPersistentId(capturedWorld, persistentId, mirror.get());
		};
		out->writeField = [capturedWorld, persistentId, mirror](EditorGizmoField field, const glm::vec3& value)
		{
			GLengine::SceneComponent* component = findSceneComponentByPersistentId(capturedWorld, persistentId, mirror.get());
			if (!component)
			{
				throw std::runtime_error("gizmo target unavailable");
			}
			if (!applyEditorGizmoField(*component, mirror.get(), field, value))
			{
				throw std::runtime_error("gizmo write failed");
			}
		};
		return true;
	}

	bool applyEditorGizmoField(
		GLengine::SceneComponent& component,
		GLframework::Object* mirrorObject,
		EditorGizmoField field,
		const glm::vec3& value)
	{
		if (!mirrorObject || !isFiniteVec3(value))
		{
			return false;
		}
		const GLengine::Transform previous = component.getRelativeTransform();
		GLengine::Transform transform = previous;
		switch (field)
		{
		case EditorGizmoField::Location:
			transform.location = GLengine::Vector3{ value.x, value.y, value.z };
			break;
		case EditorGizmoField::Rotation:
			transform.rotation = GLengine::Vector3{ value.x, value.y, value.z };
			break;
		case EditorGizmoField::Scale:
			transform.scale = GLengine::Vector3{ value.x, value.y, value.z };
			break;
		default:
			return false;
		}
		component.setRelativeTransform(transform);
		// F4-2: syncLegacyRenderMirror is the single mirror write path. It writes
		// the absolute world matrix (parent chain included) and refreshes every
		// descendant mirror, so a component nested under a mirror-less parent or
		// a dragged parent component never leaves its mirror behind.
		if (!syncLegacyRenderMirror(component, transform))
		{
			// Failed mirror sync: restore the authority so component and mirror
			// never diverge, and let the caller surface the failure.
			component.setRelativeTransform(previous);
			syncLegacyRenderMirror(component, previous);
			return false;
		}
		return true;
	}

	bool computeEditorGizmoScreenLayout(
		const EditorGizmoView& view,
		const glm::vec3& pivotWorld,
		EditorGizmoScreenLayout* out)
	{
		if (!out)
		{
			return false;
		}
		*out = EditorGizmoScreenLayout{};
		if (!view.valid || !isFiniteVec3(pivotWorld) || view.contentRect.width <= 0.0 || view.contentRect.height <= 0.0)
		{
			return false;
		}
		if (!isFiniteMat4(view.view) || !isFiniteMat4(view.projection))
		{
			return false;
		}
		glm::vec2 pivotScreen{ 0.0f };
		if (!projectGizmoPoint(view, pivotWorld, &pivotScreen))
		{
			return false;
		}
		const glm::vec4 viewPosition = view.view * glm::vec4(pivotWorld, 1.0f);
		float worldPerPixel = 0.0f;
		if (std::fabs(view.projection[3][3]) < kGizmoEpsilon)
		{
			// Perspective: pixels per world unit at the pivot depth.
			const float tanHalfFov = 1.0f / view.projection[1][1];
			const float depth = -viewPosition.z;
			if (!(depth > kGizmoEpsilon) || !std::isfinite(tanHalfFov) || !std::isfinite(depth))
			{
				return false;
			}
			worldPerPixel = 2.0f * depth * tanHalfFov / static_cast<float>(view.contentRect.height);
		}
		else
		{
			// Orthographic: m11 = 2 / (top - bottom).
			worldPerPixel = 2.0f / (view.projection[1][1] * static_cast<float>(view.contentRect.height));
		}
		if (!(worldPerPixel > 0.0f) || !std::isfinite(worldPerPixel))
		{
			return false;
		}
		out->pivot = pivotScreen;
		out->pixelsPerWorldUnit = 1.0f / worldPerPixel;
		out->axisWorldLength = kEditorGizmoAxisLogicalPixels * worldPerPixel;
		out->ringRadiusWorld = kEditorGizmoRingLogicalPixels * worldPerPixel;
		for (int axis = 0; axis < 3; ++axis)
		{
			const glm::vec3 tipWorld = pivotWorld + axisVector(axis) * out->axisWorldLength;
			if (!projectGizmoPoint(view, tipWorld, &out->axisTip[axis]))
			{
				return false;
			}
		}
		out->valid = true;
		return true;
	}

	EditorGizmoHit pickEditorGizmoHandle(
		const EditorGizmoView& view,
		EditorGizmoMode mode,
		const glm::vec3& pivotWorld,
		double x,
		double y)
	{
		EditorGizmoHit result{};
		if (!std::isfinite(x) || !std::isfinite(y))
		{
			return result;
		}
		EditorGizmoScreenLayout layout{};
		if (!computeEditorGizmoScreenLayout(view, pivotWorld, &layout))
		{
			return result;
		}
		const glm::vec2 cursor(static_cast<float>(x), static_cast<float>(y));
		float bestScore = std::numeric_limits<float>::infinity();
		float bestDistance = 0.0f;
		EditorGizmoHandle bestHandle = EditorGizmoHandle::None;

		const float tolerance = kEditorGizmoHandleToleranceLogicalPixels;
		auto consider = [&](EditorGizmoHandle handle, float distance, float bias)
		{
			if (!(distance <= tolerance) || !std::isfinite(distance))
			{
				return;
			}
			const float score = distance - bias;
			if (score < bestScore)
			{
				bestScore = score;
				bestDistance = distance;
				bestHandle = handle;
			}
		};

		if (mode == EditorGizmoMode::Translate)
		{
			// Plane squares first (they sit on top of the axis lines)...
			const EditorGizmoHandle planes[3] = { EditorGizmoHandle::TranslateXY, EditorGizmoHandle::TranslateXZ, EditorGizmoHandle::TranslateYZ };
			for (const EditorGizmoHandle plane : planes)
			{
				const float distance = planeQuadDistance(layout, plane, cursor);
				if (std::isfinite(distance))
				{
					consider(plane, distance, 1.0f);
				}
			}
			// ...then the axis segments (t from the inner 18% to the tip).
			for (int axis = 0; axis < 3; ++axis)
			{
				float t = 0.0f;
				const float distance = distancePointToSegment(cursor, layout.pivot, layout.axisTip[axis], &t);
				if (t >= 0.18f)
				{
					consider(axisHandle(mode, axis), distance, 0.0f);
				}
			}
		}
		else if (mode == EditorGizmoMode::Rotate)
		{
			for (int axis = 0; axis < 3; ++axis)
			{
				consider(axisHandle(mode, axis), ringDistance(view, layout, pivotWorld, axis, cursor), 0.0f);
			}
		}
		else if (mode == EditorGizmoMode::Scale)
		{
			const float centerHalf = kEditorGizmoCenterHalfLogicalPixels;
			if (std::fabs(cursor.x - layout.pivot.x) <= centerHalf && std::fabs(cursor.y - layout.pivot.y) <= centerHalf)
			{
				consider(EditorGizmoHandle::ScaleUniform, glm::length(cursor - layout.pivot), 1.0f);
			}
			for (int axis = 0; axis < 3; ++axis)
			{
				float t = 0.0f;
				const float distance = distancePointToSegment(cursor, layout.pivot, layout.axisTip[axis], &t);
				if (t >= 0.18f)
				{
					consider(axisHandle(mode, axis), distance, 0.0f);
				}
			}
		}

		result.handle = bestHandle;
		result.distance = bestDistance;
		return result;
	}

	void drawEditorGizmo(
		const EditorGizmoView& view,
		EditorGizmoMode mode,
		const glm::vec3& pivotWorld,
		EditorGizmoHandle activeHandle)
	{
		if (!view.valid)
		{
			return;
		}
		EditorGizmoScreenLayout layout{};
		if (!computeEditorGizmoScreenLayout(view, pivotWorld, &layout))
		{
			return;
		}
		ImDrawList* drawList = ImGui::GetBackgroundDrawList();
		if (!drawList)
		{
			return;
		}
		const ImVec2 pivot(layout.pivot.x, layout.pivot.y);
		auto toImVec2 = [](const glm::vec2& value) { return ImVec2(value.x, value.y); };

		if (mode == EditorGizmoMode::Translate || mode == EditorGizmoMode::Scale)
		{
			if (mode == EditorGizmoMode::Translate)
			{
				const EditorGizmoHandle planes[3] = { EditorGizmoHandle::TranslateXY, EditorGizmoHandle::TranslateXZ, EditorGizmoHandle::TranslateYZ };
				for (const EditorGizmoHandle plane : planes)
				{
					const PlaneHandleAxes axes = planeHandleAxes(plane);
					if (axes.axisA < 0 || axes.axisB < 0)
					{
						continue;
					}
					const glm::vec2 a = layout.axisTip[axes.axisA] - layout.pivot;
					const glm::vec2 b = layout.axisTip[axes.axisB] - layout.pivot;
					const ImVec2 quad[4] = {
						toImVec2(layout.pivot + a * kEditorGizmoPlaneInnerFactor + b * kEditorGizmoPlaneInnerFactor),
						toImVec2(layout.pivot + a * kEditorGizmoPlaneOuterFactor + b * kEditorGizmoPlaneInnerFactor),
						toImVec2(layout.pivot + a * kEditorGizmoPlaneOuterFactor + b * kEditorGizmoPlaneOuterFactor),
						toImVec2(layout.pivot + a * kEditorGizmoPlaneInnerFactor + b * kEditorGizmoPlaneOuterFactor),
					};
					const bool active = plane == activeHandle;
					drawList->AddConvexPolyFilled(quad, 4, gizmoFillFor(plane, activeHandle, active ? 0.55f : 0.22f));
					drawList->AddPolyline(quad, 4, gizmoColorFor(plane, activeHandle), ImDrawFlags_Closed, active ? 3.0f : 1.5f);
				}
			}
			for (int axis = 0; axis < 3; ++axis)
			{
				const EditorGizmoHandle handle = axisHandle(mode, axis);
				const bool active = handle == activeHandle;
				const ImU32 color = gizmoColorFor(handle, activeHandle);
				const float thickness = active ? 3.0f : 2.0f;
				const ImVec2 tip = toImVec2(layout.axisTip[axis]);
				drawList->AddLine(pivot, tip, color, thickness);
				const glm::vec2 direction = glm::normalize(layout.axisTip[axis] - layout.pivot);
				const glm::vec2 perpendicular(-direction.y, direction.x);
				if (mode == EditorGizmoMode::Translate)
				{
					const glm::vec2 base = layout.axisTip[axis] - direction * 10.0f;
					const ImVec2 arrow[3] = {
						toImVec2(layout.axisTip[axis] + direction * 3.0f),
						toImVec2(base + perpendicular * 5.0f),
						toImVec2(base - perpendicular * 5.0f),
					};
					drawList->AddTriangleFilled(arrow[0], arrow[1], arrow[2], color);
				}
				else
				{
					const ImVec2 squareMin(tip.x - 5.0f, tip.y - 5.0f);
					const ImVec2 squareMax(tip.x + 5.0f, tip.y + 5.0f);
					drawList->AddRectFilled(squareMin, squareMax, color);
				}
			}
			if (mode == EditorGizmoMode::Scale)
			{
				const bool active = activeHandle == EditorGizmoHandle::ScaleUniform;
				const ImVec2 min(pivot.x - kEditorGizmoCenterHalfLogicalPixels, pivot.y - kEditorGizmoCenterHalfLogicalPixels);
				const ImVec2 max(pivot.x + kEditorGizmoCenterHalfLogicalPixels, pivot.y + kEditorGizmoCenterHalfLogicalPixels);
				drawList->AddRectFilled(min, max, gizmoFillFor(EditorGizmoHandle::ScaleUniform, activeHandle, active ? 0.55f : 0.28f));
				drawList->AddRect(min, max, active ? gizmoActiveColor() : IM_COL32(0xE8, 0xE8, 0xE8, 0xFF), 0.0f, 0, active ? 2.5f : 1.5f);
			}
			return;
		}

		if (mode == EditorGizmoMode::Rotate)
		{
			for (int axis = 0; axis < 3; ++axis)
			{
				const EditorGizmoHandle handle = axisHandle(mode, axis);
				const bool active = handle == activeHandle;
				const ImU32 color = gizmoColorFor(handle, activeHandle);
				const float thickness = active ? 3.0f : 2.0f;
				glm::vec3 u, v;
				ringBasis(axis, &u, &v);
				std::vector<ImVec2> points;
				points.reserve(kGizmoRingSegments + 1);
				for (int i = 0; i <= kGizmoRingSegments; ++i)
				{
					const float angle = (2.0f * kGizmoPi * static_cast<float>(i)) / static_cast<float>(kGizmoRingSegments);
					const glm::vec3 world = pivotWorld + (u * std::cos(angle) + v * std::sin(angle)) * layout.ringRadiusWorld;
					glm::vec2 screen{ 0.0f };
					if (!projectGizmoPoint(view, world, &screen))
					{
						if (points.size() >= 2)
						{
							drawList->AddPolyline(points.data(), static_cast<int>(points.size()), color, ImDrawFlags_None, thickness);
						}
						points.clear();
						continue;
					}
					points.push_back(ImVec2(screen.x, screen.y));
				}
				if (points.size() >= 2)
				{
					drawList->AddPolyline(points.data(), static_cast<int>(points.size()), color, ImDrawFlags_None, thickness);
				}
			}
		}
	}

	EditorGizmoController::EditorGizmoController(EditCommandStack& stack)
		: mStack(&stack)
	{
	}

	EditorGizmoController::~EditorGizmoController() = default;

	void EditorGizmoController::clearActive()
	{
		mActive = false;
		mGesture.reset();
		mHandle = EditorGizmoHandle::None;
		mField = EditorGizmoField::Location;
		mAxisIndex = -1;
		mAxisWorld = glm::vec3(0.0f);
		mLayout = EditorGizmoScreenLayout{};
	}

	EditorGizmoHit EditorGizmoController::hitTest(
		const EditorGizmoView& view,
		const EditorGizmoTarget& target,
		double x,
		double y) const
	{
		if (!target.writable || !view.valid || view.documentGeneration != target.documentGeneration)
		{
			return EditorGizmoHit{};
		}
		return pickEditorGizmoHandle(view, mMode, target.worldPosition, x, y);
	}

	bool EditorGizmoController::beginDrag(
		const EditorGizmoView& view,
		const EditorGizmoTarget& target,
		EditorGizmoHandle handle,
		double x,
		double y,
		std::string* error)
	{
		auto reject = [this, error](const char* reason)
		{
			++mRejectedCount;
			mLastResult = EditorGizmoDragResult{};
			mLastResult.reason = reason;
			if (error)
			{
				*error = reason;
			}
			return false;
		};
		if (mActive)
		{
			return reject("drag-active");
		}
		if (!view.valid)
		{
			return reject("view-invalid");
		}
		if (!target.writable)
		{
			return reject("target-readonly");
		}
		if (!std::isfinite(x) || !std::isfinite(y))
		{
			return reject("pointer-invalid");
		}
		if (!editorGizmoHandleMatchesMode(handle, mMode))
		{
			return reject("handle-mode-mismatch");
		}
		if (view.documentGeneration != target.documentGeneration)
		{
			return reject("stale-target");
		}
		if (!target.resolveComponent || !target.writeField || !target.resolveComponent())
		{
			return reject("target-unavailable");
		}
		EditorGizmoScreenLayout layout{};
		if (!computeEditorGizmoScreenLayout(view, target.worldPosition, &layout))
		{
			return reject("layout-invalid");
		}

		EditorGizmoField field = EditorGizmoField::Location;
		if (mMode == EditorGizmoMode::Rotate) field = EditorGizmoField::Rotation;
		else if (mMode == EditorGizmoMode::Scale) field = EditorGizmoField::Scale;

		glm::vec3 current{ 0.0f };
		if (field == EditorGizmoField::Location) current = target.relativeLocation;
		else if (field == EditorGizmoField::Rotation) current = target.relativeRotation;
		else current = target.relativeScale;

		auto gesture = std::make_unique<EditGesture>(*mStack);
		SetVec3Command::Writer writer = [writeField = target.writeField, field](const glm::vec3& value)
		{
			writeField(field, value);
		};
		const std::string label = std::string("Gizmo ") + editorGizmoModeName(mMode);
		const CommandApplyResult begin = gesture->beginGesture(label, target.resolveComponent, writer, current);
		if (!begin.ok)
		{
			++mRejectedCount;
			mLastResult = EditorGizmoDragResult{};
			mLastResult.reason = begin.reason.empty() ? "gesture-begin-failed" : begin.reason;
			if (error)
			{
				*error = mLastResult.reason;
			}
			return false;
		}

		mGesture = std::move(gesture);
		mActive = true;
		mHandle = handle;
		mField = field;
		mView = view;
		mObjectSerial = target.objectSerial;
		mDocumentGeneration = target.documentGeneration;
		mStartWorldPosition = target.worldPosition;
		mStartLocation = target.relativeLocation;
		mStartRotation = target.relativeRotation;
		mStartScale = target.relativeScale;
		mParentWorldInverse = target.parentWorldInverse;
		mAxisIndex = editorGizmoHandleAxis(handle);
		mAxisWorld = mAxisIndex >= 0 ? axisVector(mAxisIndex) : glm::vec3(0.0f);
		mStartX = x;
		mStartY = y;
		mLayout = layout;
		mCurrentValue = current;
		mLastWorldDelta = glm::vec3(0.0f);
		mLastResult = EditorGizmoDragResult{};
		mLastResult.ok = true;
		mLastResult.value = current;
		++mDragCount;
		return true;
	}

	bool EditorGizmoController::computeDragValue(double x, double y, glm::vec3* value, glm::vec3* worldDelta) const
	{
		if (!value || !worldDelta || !mActive || !std::isfinite(x) || !std::isfinite(y))
		{
			return false;
		}
		*value = mCurrentValue;
		*worldDelta = glm::vec3(0.0f);
		const glm::vec2 cursor(static_cast<float>(x), static_cast<float>(y));
		const glm::vec2 start(static_cast<float>(mStartX), static_cast<float>(mStartY));
		const glm::vec2 pivot = mLayout.pivot;
		const glm::vec2 axisScreen[3] = {
			mLayout.axisTip[0] - mLayout.pivot,
			mLayout.axisTip[1] - mLayout.pivot,
			mLayout.axisTip[2] - mLayout.pivot,
		};

		if (mMode == EditorGizmoMode::Translate)
		{
			const PlaneHandleAxes plane = planeHandleAxes(mHandle);
			if (plane.axisA >= 0 && plane.axisB >= 0 && plane.normal >= 0)
			{
				const glm::vec3 normal = axisVector(plane.normal);
				glm::vec3 startPoint{ 0.0f };
				glm::vec3 currentPoint{ 0.0f };
				if (!gizmoRayPlanePoint(mView, start, mStartWorldPosition, normal, &startPoint)
					|| !gizmoRayPlanePoint(mView, cursor, mStartWorldPosition, normal, &currentPoint))
				{
					return false;
				}
				const glm::vec3 delta = currentPoint - startPoint;
				if (!isFiniteVec3(delta))
				{
					return false;
				}
				*worldDelta = delta;
				*value = glm::vec3(mParentWorldInverse * glm::vec4(mStartWorldPosition + delta, 1.0f));
				return isFiniteVec3(*value);
			}
			const int axis = mAxisIndex;
			if (axis < 0 || axis > 2)
			{
				return false;
			}
			const glm::vec2 screenAxis = axisScreen[axis];
			const float lengthSquared = glm::dot(screenAxis, screenAxis);
			if (!(lengthSquared > 1e-6f))
			{
				return false;
			}
			const float s = glm::dot(cursor - start, screenAxis) / lengthSquared;
			const glm::vec3 delta = axisVector(axis) * (s * mLayout.axisWorldLength);
			if (!isFiniteVec3(delta))
			{
				return false;
			}
			*worldDelta = delta;
			*value = glm::vec3(mParentWorldInverse * glm::vec4(mStartWorldPosition + delta, 1.0f));
			return isFiniteVec3(*value);
		}

		if (mMode == EditorGizmoMode::Rotate)
		{
			const int axis = mAxisIndex;
			if (axis < 0 || axis > 2)
			{
				return false;
			}
			const float startAngle = std::atan2(start.y - pivot.y, start.x - pivot.x);
			const float currentAngle = std::atan2(cursor.y - pivot.y, cursor.x - pivot.x);
			float deltaAngle = currentAngle - startAngle;
			while (deltaAngle > kGizmoPi) deltaAngle -= 2.0f * kGizmoPi;
			while (deltaAngle < -kGizmoPi) deltaAngle += 2.0f * kGizmoPi;
			// Rotation about a world axis whose positive direction faces the
			// camera appears counter-clockwise in world space, which is a
			// negative atan2 delta in screen space (y grows downwards).
			const glm::mat4 inverseView = glm::inverse(mView.view);
			const glm::vec3 eye(inverseView[3]);
			glm::vec3 toCamera = eye - mStartWorldPosition;
			const float distance = glm::length(toCamera);
			if (distance > 1e-6f)
			{
				toCamera /= distance;
			}
			else
			{
				toCamera = glm::vec3(0.0f, 0.0f, 1.0f);
			}
			const float sign = glm::dot(axisVector(axis), toCamera) >= 0.0f ? -1.0f : 1.0f;
			const float degrees = glm::degrees(deltaAngle) * sign;
			if (!std::isfinite(degrees))
			{
				return false;
			}
			*value = mStartRotation;
			(*value)[axis] += degrees;
			return isFiniteVec3(*value);
		}

		if (mMode == EditorGizmoMode::Scale)
		{
			float s = 0.0f;
			if (mHandle == EditorGizmoHandle::ScaleUniform)
			{
				s = (start.y - cursor.y) / kEditorGizmoAxisLogicalPixels;
			}
			else
			{
				const int axis = mAxisIndex;
				if (axis < 0 || axis > 2)
				{
					return false;
				}
				const glm::vec2 screenAxis = axisScreen[axis];
				const float lengthSquared = glm::dot(screenAxis, screenAxis);
				if (!(lengthSquared > 1e-6f))
				{
					return false;
				}
				s = glm::dot(cursor - start, screenAxis) / lengthSquared;
			}
			float factor = 1.0f + s;
			if (!std::isfinite(factor))
			{
				return false;
			}
			if (factor < 0.05f)
			{
				factor = 0.05f;
			}
			if (mHandle == EditorGizmoHandle::ScaleUniform)
			{
				*value = mStartScale * factor;
			}
			else
			{
				*value = mStartScale;
				(*value)[mAxisIndex] = mStartScale[mAxisIndex] * factor;
			}
			return isFiniteVec3(*value);
		}

		return false;
	}

	EditorGizmoDragResult EditorGizmoController::updateDrag(double x, double y)
	{
		if (!mActive || !mGesture)
		{
			mLastResult = EditorGizmoDragResult{};
			mLastResult.reason = "no-active-drag";
			return mLastResult;
		}
		glm::vec3 value{ 0.0f };
		glm::vec3 worldDelta{ 0.0f };
		if (!computeDragValue(x, y, &value, &worldDelta))
		{
			mLastResult = EditorGizmoDragResult{};
			mLastResult.reason = "drag-invalid";
			return mLastResult;
		}
		const bool changed = !vec3NearlyEqual(value, mCurrentValue);
		const CommandApplyResult preview = mGesture->updateGesture(value);
		if (!preview.ok)
		{
			mLastResult = EditorGizmoDragResult{};
			mLastResult.reason = preview.reason.empty() ? "write-failed" : preview.reason;
			return mLastResult;
		}
		mCurrentValue = value;
		mLastWorldDelta = worldDelta;
		mLastResult = EditorGizmoDragResult{};
		mLastResult.ok = true;
		mLastResult.changed = changed;
		mLastResult.value = value;
		mLastResult.worldDelta = worldDelta;
		return mLastResult;
	}

	EditorGizmoDragResult EditorGizmoController::endDrag()
	{
		if (!mActive || !mGesture)
		{
			mLastResult = EditorGizmoDragResult{};
			mLastResult.reason = "no-active-drag";
			return mLastResult;
		}
		const std::uint64_t committedBefore = mGesture->getCommittedCount();
		const glm::vec3 previewValue = mGesture->getPreviewValue();
		const CommandApplyResult result = mGesture->endGesture();
		const bool committed = result.ok && mGesture->getCommittedCount() > committedBefore;
		clearActive();
		if (committed)
		{
			++mCommitCount;
		}
		mLastResult = EditorGizmoDragResult{};
		mLastResult.ok = result.ok;
		mLastResult.changed = committed;
		mLastResult.value = previewValue;
		mLastResult.reason = result.reason;
		return mLastResult;
	}

	bool EditorGizmoController::cancelDrag(const std::string& reason)
	{
		mLastCancelReason = reason;
		if (!mActive || !mGesture)
		{
			return false;
		}
		const CommandApplyResult result = mGesture->cancelGesture();
		clearActive();
		++mCancelCount;
		mLastResult = EditorGizmoDragResult{};
		mLastResult.ok = result.ok;
		mLastResult.reason = reason;
		return result.ok;
	}

	bool EditorGizmoController::onDocumentGeneration(std::uint64_t generation)
	{
		if (!mActive || generation == mDocumentGeneration)
		{
			return false;
		}
		cancelDrag("document-generation-changed");
		return true;
	}
}
