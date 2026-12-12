#include "engine/serialization/GeometrySource.h"

#include <sstream>

#include "application/assimpLoader.h"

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
			std::shared_ptr<GLframework::Shader> shader,
			std::string* error
		) const
		{
			if (!shader)
			{
				if (error != nullptr)
				{
					*error = "no shader";
				}
				return nullptr;
			}

			std::shared_ptr<GLframework::Geometry> geometry;
			switch (kind)
			{
			case GeometryKind::Box:
				geometry = GLframework::Geometry::createBox(shader, a, b, c);
				break;
			case GeometryKind::Sphere:
				geometry = GLframework::Geometry::createSphere(shader, a, intA, intB);
				break;
			case GeometryKind::IrregularSphere:
				geometry = GLframework::Geometry::createIrregularSphere(
					shader,
					a,
					intA,
					intB,
					seed,
					lumpiness
				);
				break;
			case GeometryKind::Torus:
				geometry = GLframework::Geometry::createTorus(shader, a, b, intA, intB);
				break;
			case GeometryKind::Ring:
				geometry = GLframework::Geometry::createRing(shader, a, b, intA);
				break;
			case GeometryKind::Plane:
				geometry = GLframework::Geometry::createPlane(shader, a, b);
				break;
			case GeometryKind::ScreenPlane:
				geometry = GLframework::Geometry::createScreenPlane(shader);
				break;
			case GeometryKind::Loaded:
				// P2-3: the archive keeps only the asset path; the production
				// resolver imports it through AssimpLoader with the shader the
				// bound material class selected.
				geometry = GL_APPLICATION::AssimpLoader::loadGeometry(path, shader, error);
				break;
			case GeometryKind::Unknown:
			default:
				if (error != nullptr)
				{
					*error = "unknown geometry kind";
				}
				return nullptr;
			}

			// Back-reference so a rebuilt geometry can describe its own source
			// without a lookup table (the scene archive writes it verbatim).
			if (geometry)
			{
				geometry->setSourceRecipe(describe());
			}
			return geometry;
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
