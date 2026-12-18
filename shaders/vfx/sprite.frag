#version 460 core

// VFX effect system — sprite fragment stage (task book 07 C5, F5).
// Linear HDR radiance is premultiplied by the procedural quad falloff and the
// age radiance (coverage); no source alpha is multiplied in again. Output is
// blended ONE + ONE and keeps the destination alpha untouched.

in vec2 vLocal;
in vec3 vLinearColor;
in float vCoverage;
flat in uint vPrimitive;

out vec4 FragColor;

void main()
{
	float radius = length(vLocal);
	if (radius >= 1.0)
	{
		discard;
	}

	float shape;
	if (vPrimitive == 0u)
	{
		// Bright core: hot centre plus a smaller inner core.
		float outer = exp(-4.0 * radius * radius);
		float inner = smoothstep(0.55, 0.0, radius);
		shape = outer * 0.9 + inner * 0.6;
	}
	else
	{
		// Spark: soft round falloff to zero at the quad edge.
		float t = 1.0 - radius;
		shape = t * t;
	}

	vec3 radiance = vLinearColor * clamp(vCoverage, 0.0, 1.0) * shape;
	FragColor = vec4(radiance, 0.0);
}
