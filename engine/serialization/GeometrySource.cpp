#include "engine/serialization/GeometrySource.h"

#include <sstream>

namespace GLengine
{
	namespace Serialization
	{
		GeometrySource GeometrySource::box(float length, float width, float height)
		{
			GeometrySource source;
			source.kind = GeometryKind::Box;
			source.a = length;
			source.b = width;
			source.c = height;
			return source;
		}

		GeometrySource GeometrySource::sphere(float radius, int latitude, int longitude)
		{
			GeometrySource source;
			source.kind = GeometryKind::Sphere;
			source.a = radius;
			source.intA = latitude;
			source.intB = longitude;
			return source;
		}

		GeometrySource GeometrySource::irregularSphere(
			float radius,
			int latitude,
			int longitude,
			unsigned int seed,
			float lumpiness
		)
		{
			GeometrySource source;
			source.kind = GeometryKind::IrregularSphere;
			source.a = radius;
			source.intA = latitude;
			source.intB = longitude;
			source.seed = seed;
			source.lumpiness = lumpiness;
			return source;
		}

		GeometrySource GeometrySource::torus(
			float ringRadius,
			float tubeRadius,
			int ringSegments,
			int tubeSegments
		)
		{
			GeometrySource source;
			source.kind = GeometryKind::Torus;
			source.a = ringRadius;
			source.b = tubeRadius;
			source.intA = ringSegments;
			source.intB = tubeSegments;
			return source;
		}

		GeometrySource GeometrySource::ring(float innerRadius, float outerRadius, int segments)
		{
			GeometrySource source;
			source.kind = GeometryKind::Ring;
			source.a = innerRadius;
			source.b = outerRadius;
			source.intA = segments;
			return source;
		}

		GeometrySource GeometrySource::plane(float width, float height)
		{
			GeometrySource source;
			source.kind = GeometryKind::Plane;
			source.a = width;
			source.b = height;
			return source;
		}

		GeometrySource GeometrySource::screenPlane()
		{
			GeometrySource source;
			source.kind = GeometryKind::ScreenPlane;
			return source;
		}

		GeometrySource GeometrySource::loaded(const std::string& assetPath)
		{
			GeometrySource source;
			source.kind = GeometryKind::Loaded;
			source.path = assetPath;
			return source;
		}

		const char* GeometrySource::kindName() const
		{
			switch (kind)
			{
			case GeometryKind::Box: return "box";
			case GeometryKind::Sphere: return "sphere";
			case GeometryKind::IrregularSphere: return "irregularSphere";
			case GeometryKind::Torus: return "torus";
			case GeometryKind::Ring: return "ring";
			case GeometryKind::Plane: return "plane";
			case GeometryKind::ScreenPlane: return "screenPlane";
			case GeometryKind::Loaded: return "loaded";
			default: return "unknown";
			}
		}

		GeometryKind GeometrySource::kindFromName(const std::string& name)
		{
			if (name == "box") return GeometryKind::Box;
			if (name == "sphere") return GeometryKind::Sphere;
			if (name == "irregularSphere") return GeometryKind::IrregularSphere;
			if (name == "torus") return GeometryKind::Torus;
			if (name == "ring") return GeometryKind::Ring;
			if (name == "plane") return GeometryKind::Plane;
			if (name == "screenPlane") return GeometryKind::ScreenPlane;
			if (name == "loaded") return GeometryKind::Loaded;
			return GeometryKind::Unknown;
		}

		std::shared_ptr<GLframework::Geometry> GeometrySource::rebuild(
			std::shared_ptr<GLframework::Shader> shader
		) const
		{
			if (!shader)
			{
				return nullptr;
			}

			switch (kind)
			{
			case GeometryKind::Box:
				return GLframework::Geometry::createBox(shader, a, b, c);
			case GeometryKind::Sphere:
				return GLframework::Geometry::createSphere(shader, a, intA, intB);
			case GeometryKind::IrregularSphere:
				return GLframework::Geometry::createIrregularSphere(
					shader,
					a,
					intA,
					intB,
					seed,
					lumpiness
				);
			case GeometryKind::Torus:
				return GLframework::Geometry::createTorus(shader, a, b, intA, intB);
			case GeometryKind::Ring:
				return GLframework::Geometry::createRing(shader, a, b, intA);
			case GeometryKind::Plane:
				return GLframework::Geometry::createPlane(shader, a, b);
			case GeometryKind::ScreenPlane:
				return GLframework::Geometry::createScreenPlane(shader);
			case GeometryKind::Loaded:
			default:
				// Loaded meshes are re-created by the asset resolver (assimp), not
				// by a procedural factory; the archive keeps the asset path only.
				return nullptr;
			}
		}

		std::string GeometrySource::describe() const
		{
			std::ostringstream stream;
			stream << kindName();
			switch (kind)
			{
			case GeometryKind::Box:
				stream << '(' << a << ',' << b << ',' << c << ')';
				break;
			case GeometryKind::Sphere:
				stream << '(' << a << ';' << intA << 'x' << intB << ')';
				break;
			case GeometryKind::IrregularSphere:
				stream << '(' << a << ';' << intA << 'x' << intB << ";seed=" << seed
					<< ";lump=" << lumpiness << ')';
				break;
			case GeometryKind::Torus:
				stream << '(' << a << ',' << b << ';' << intA << 'x' << intB << ')';
				break;
			case GeometryKind::Ring:
				stream << '(' << a << ',' << b << ";seg=" << intA << ')';
				break;
			case GeometryKind::Plane:
				stream << '(' << a << ',' << b << ')';
				break;
			case GeometryKind::Loaded:
				stream << '(' << path << ')';
				break;
			default:
				break;
			}
			return stream.str();
		}
	}
}
