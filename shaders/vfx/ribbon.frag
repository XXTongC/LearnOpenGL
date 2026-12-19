#version 460 core

// VFX effect system — ribbon fragment stage (task book 07 C5, F5).
// vLinearColor is linear HDR radiance that already contains recipe/effect
// intensity; vCoverage is the age radiance in [0,1]. Two softening factors
// are applied here:
//   - across-width: smoothstep profile so the glow core stays bright and the
//     edges dissolve gradually (replaces the sharper squared-tent).
//   - rounded end fade: use world-space distance from both real segment ends
//     divided by the layer width, independent of total trail length.
// Output is premultiplied linear HDR (ONE+ONE).

in vec2 vUv;
in float vAgeNormalized;
in vec3 vLinearColor;
in float vCoverage;
in vec2 vEndDistance;

out vec4 FragColor;

void main()
{
	// --- cross-width softening ---
	// Map vUv.y in [0,1] to signed [-1,1], measure distance from the centreline.
	float across = clamp(vUv.y * 2.0 - 1.0, -1.0, 1.0);
	float edge   = 1.0 - abs(across);
	// smoothstep profile: zero derivative at both edges, broader bright core
	// than the previous (1-|x|)^2.  Keeps the outer glow layer visually soft.
	float profile = edge * edge * (3.0 - 2.0 * edge);

	// Shorten the luminous profile toward both sides of each end to round
	// the cap. Interpolated arc distances preserve the fade through clipping.
	float endDistance = min(vEndDistance.x, vEndDistance.y);
	float endFade = smoothstep(0.0, 1.0, endDistance - 0.4 * across * across);

	float coverage = clamp(vCoverage, 0.0, 1.0);
	vec3 radiance = vLinearColor * coverage * profile * endFade;
	FragColor = vec4(radiance, 0.0);
}
