#pragma once

#include <memory>
#include <string>

#include "framework/geometry.h"

namespace GLengine
{
	namespace Serialization
	{
		// Which Geometry factory produced (or should rebuild) a mesh. Geometry
		// holds GL buffers only, so a scene archive has to remember the factory
		// call that made it; GeometrySource is that record. It covers every
		// factory the engine currently exposes; loaded meshes keep the asset path
		// instead of a procedural recipe.
		enum class GeometryKind
		{
			Unknown,
			Box,
			Sphere,
			IrregularSphere,
			Torus,
			Ring,
			Plane,
			ScreenPlane,
			Loaded
		};

		struct GeometrySource
		{
			GeometryKind kind{ GeometryKind::Unknown };

			// Generic parameter slots; the meaning depends on kind:
			//   Box             : a=length b=width c=height
			//   Sphere          : a=radius intA=latitude intB=longitude
			//   IrregularSphere : a=radius intA=latitude intB=longitude seed lumpiness
			//   Torus           : a=ringRadius b=tubeRadius intA=ringSegments intB=tubeSegments
			//   Ring            : a=innerRadius b=outerRadius intA=segments
			//   Plane           : a=width b=height
			float a{ 0.0f };
			float b{ 0.0f };
			float c{ 0.0f };
			int intA{ 0 };
			int intB{ 0 };
			unsigned int seed{ 0u };
			float lumpiness{ 0.35f };
			std::string path;

			static GeometrySource box(float length, float width, float height);
			static GeometrySource sphere(float radius, int latitude, int longitude);
			static GeometrySource irregularSphere(
				float radius,
				int latitude,
				int longitude,
				unsigned int seed,
				float lumpiness = 0.35f
			);
			static GeometrySource torus(
				float ringRadius,
				float tubeRadius,
				int ringSegments,
				int tubeSegments
			);
			static GeometrySource ring(float innerRadius, float outerRadius, int segments);
			static GeometrySource plane(float width, float height);
			static GeometrySource screenPlane();
			static GeometrySource loaded(const std::string& assetPath);

			const char* kindName() const;
			static GeometryKind kindFromName(const std::string& name);

			// Rebuild the GL geometry from this record. Returns nullptr for
			// Unknown/unsupported kinds, or when the shader is null. P2-3: the
			// Loaded kind imports `path` through AssimpLoader; `error` receives the
			// importer's diagnostic so the scene-asset builder can report a
			// downgrade instead of silently dropping the mesh.
			std::shared_ptr<GLframework::Geometry> rebuild(
				std::shared_ptr<GLframework::Shader> shader,
				std::string* error = nullptr
			) const;

			// Human readable one-line summary used by diagnostics output.
			std::string describe() const;
		};
	}
}
