#version 460 core

uniform vec3 cameraPosition;
uniform vec3 atmosphereColor;
uniform float atmosphereIntensity;
uniform vec3 atmosphereSunPosition;
uniform float atmospherePlanetRadius;
uniform float atmosphereShellRadius;
uniform float atmosphereScaleHeight;

in vec3 vWorldPos;
in vec3 vCenter;

out vec4 FragColor;

void main()
{
	// Impact parameter of the view ray: how close it passes to the planet
	// centre. Rays that graze the surface (b ~ R) see the most air, rays that
	// pass far outside see none, so an exponential in (b - R) fades smoothly
	// into space instead of ending on the shell's silhouette.
	vec3 rayDirection = normalize(vWorldPos - cameraPosition);
	vec3 toCenter = cameraPosition - vCenter;
	float closestT = max(-dot(toCenter, rayDirection), 0.0);
	vec3 closestPoint = cameraPosition + rayDirection * closestT;
	float impact = length(closestPoint - vCenter);
	float altitude = max(impact - atmospherePlanetRadius, 0.0);
	float glow = exp(-altitude / max(atmosphereScaleHeight, 0.0001));

	// The geometry still has an outer silhouette: force the tail to reach zero
	// before it so the shell never shows as a disc edge.
	float shellFade = 1.0 - smoothstep(atmosphereShellRadius * 0.75, atmosphereShellRadius * 0.98, impact);

	// Rays that hit the planet already show its surface; only the rays that
	// miss it carry the halo.
	float visibility = smoothstep(atmospherePlanetRadius * 0.995, atmospherePlanetRadius * 1.005, impact);

	// Scattering happens where the limb (the closest point of the ray) faces the
	// sun, so the halo naturally thins out towards the night side. The sun
	// direction is taken from the planet centre: it is constant over the disc
	// and does not drift with the fragment position.
	vec3 limbNormal = normalize(closestPoint - vCenter);
	vec3 sunDirection = normalize(atmosphereSunPosition - vCenter);
	float dayFactor = smoothstep(-0.35, 0.5, dot(limbNormal, sunDirection));

	float strength = glow * shellFade * visibility * dayFactor * atmosphereIntensity;

	FragColor = vec4(atmosphereColor * strength, 1.0);
}
