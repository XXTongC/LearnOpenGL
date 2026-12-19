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
		float outer = exp(-4.0 * radius * radius) * (1.0 - smoothstep(0.65, 1.0, radius));
		float inner = 1.0 - smoothstep(0.0, 0.55, radius);
		shape = outer * 0.9 + inner * 0.6;
	}
	else
	{
		// Spark: smoothstep falloff — stays bright at the centre for longer
		// and dissolves more gradually near the edge than a simple (1-r)^2.
		float t = 1.0 - radius;
		shape = t * t * (3.0 - 2.0 * t);
	}

	vec3 radiance = vLinearColor * clamp(vCoverage, 0.0, 1.0) * shape;
	FragColor = vec4(radiance, 0.0);
}
