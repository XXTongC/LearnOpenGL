#version 460 core

// VFX effect system — ribbon strip vertex stage (task book 07 C5, F5).
// Positions are world space; the fragment stage emits linear HDR premultiplied
// radiance and the pass blends ONE + ONE with depth writes disabled.

layout(location = 0) in vec3 aPosition;
layout(location = 1) in vec2 aUv;
layout(location = 2) in float aAgeNormalized;
layout(location = 3) in vec3 aLinearColor;
layout(location = 4) in float aCoverage;
layout(location = 5) in vec2 aEndDistance;

uniform mat4 uView;
uniform mat4 uProjection;

out vec2 vUv;
out float vAgeNormalized;
out vec3 vLinearColor;
out float vCoverage;
out vec2 vEndDistance;

void main()
{
	vUv = aUv;
	vAgeNormalized = aAgeNormalized;
	vLinearColor = aLinearColor;
	vCoverage = aCoverage;
	vEndDistance = aEndDistance;
	gl_Position = uProjection * uView * vec4(aPosition, 1.0);
}
