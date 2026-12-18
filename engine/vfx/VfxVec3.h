#pragma once

// VFX effect system — minimal 3D vector used by the CPU core.
//
// Deliberately dependency-free (no GLM, no GL): engine/trajectory and the CPU
// half of engine/vfx must be usable from headless verification without any
// rendering headers. World samples and linear-RGB colours both use this type;
// renderer-side code converts to float3 when uploading.
//
// Values are doubles so that arc-length and time interpolation keep the
// reference tolerance 1e-5 * max(1, abs(reference)) across a 62 point trail
// without float rounding drift.

#include <cmath>

namespace GL_VFX
{
	struct Vec3
	{
		double x{ 0.0 };
		double y{ 0.0 };
		double z{ 0.0 };

		constexpr Vec3() = default;
		constexpr Vec3(double xx, double yy, double zz) : x(xx), y(yy), z(zz) {}

		Vec3 operator+(const Vec3& o) const { return Vec3(x + o.x, y + o.y, z + o.z); }
		Vec3 operator-(const Vec3& o) const { return Vec3(x - o.x, y - o.y, z - o.z); }
		Vec3 operator*(double s) const { return Vec3(x * s, y * s, z * s); }
		Vec3 operator/(double s) const { return Vec3(x / s, y / s, z / s); }
		Vec3& operator+=(const Vec3& o) { x += o.x; y += o.y; z += o.z; return *this; }
		Vec3& operator-=(const Vec3& o) { x -= o.x; y -= o.y; z -= o.z; return *this; }
		Vec3& operator*=(double s) { x *= s; y *= s; z *= s; return *this; }
		bool operator==(const Vec3& o) const { return x == o.x && y == o.y && z == o.z; }
		bool operator!=(const Vec3& o) const { return !(*this == o); }

		double lengthSquared() const { return x * x + y * y + z * z; }
		double length() const { return std::sqrt(lengthSquared()); }
		bool finite() const { return std::isfinite(x) && std::isfinite(y) && std::isfinite(z); }
	};

	inline Vec3 operator*(double s, const Vec3& v) { return v * s; }
	inline Vec3 lerp(const Vec3& a, const Vec3& b, double t) { return a + (b - a) * t; }
}
