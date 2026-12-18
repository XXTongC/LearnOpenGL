#version 460 core

// VFX effect system — sprite vertex stage (task book 07 C5, F5).
// The quad is expanded in the camera plane from world-space instance data;
// no per-view vertex buffer is uploaded. Attribute 6 is an integer primitive
// category (0 = core, 1 = spark) and does not use normalised float conversion.

layout(location = 0) in vec2 aCorner;
layout(location = 1) in vec3 aCenter;
layout(location = 2) in float aWorldRadius;
layout(location = 3) in vec3 aLinearColor;
layout(location = 4) in float aCoverage;
layout(location = 5) in float aRotation;
layout(location = 6) in uint aPrimitive;

uniform mat4 uView;
uniform mat4 uProjection;
uniform vec3 uCameraRight;
uniform vec3 uCameraUp;

out vec2 vLocal;
out vec3 vLinearColor;
out float vCoverage;
flat out uint vPrimitive;

void main()
{
	float cosRot = cos(aRotation);
	float sinRot = sin(aRotation);
	vec2 rotated = vec2(aCorner.x * cosRot - aCorner.y * sinRot, aCorner.x * sinRot + aCorner.y * cosRot);
	vec3 worldCenter = aCenter;
	vec3 worldPosition = worldCenter + (uCameraRight * rotated.x + uCameraUp * rotated.y) * aWorldRadius;

	vLocal = aCorner;
	vLinearColor = aLinearColor;
	vCoverage = aCoverage;
	vPrimitive = aPrimitive;
	gl_Position = uProjection * uView * vec4(worldPosition, 1.0);
}
