#version 460 core

// VFX effect system — ribbon fragment stage (task book 07 C5, F5).
// vLinearColor is linear HDR radiance that already contains recipe/effect
// intensity; vCoverage is the age radiance in [0,1]. The only factor applied
// here is the across-width soft profile (vUv.y=0/1 at the two edges); no source
// alpha is multiplied in again. Output is premultiplied linear HDR (ONE+ONE).

in vec2 vUv;
in float vAgeNormalized;
in vec3 vLinearColor;
in float vCoverage;

out vec4 FragColor;

void main()
{
	float across = clamp(vUv.y * 2.0 - 1.0, -1.0, 1.0);
	float profile = 1.0 - abs(across);
	profile *= profile;

	float coverage = clamp(vCoverage, 0.0, 1.0);
	vec3 radiance = vLinearColor * coverage * profile;
	FragColor = vec4(radiance, 0.0);
}
