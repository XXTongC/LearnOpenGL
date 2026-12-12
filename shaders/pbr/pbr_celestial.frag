#version 460 core

const int MAX_POINT_LIGHTS = 4;

struct DirectionalLight
{
	vec3 color;
	vec3 direction;
	float specularIntensity;
	float intensity;
};

struct PointLight
{
	vec3 color;
	vec3 position;
	float specularIntensity;
	float k2;
	float k1;
	float k0;
};

in vec2 uv;
in vec3 normal;
in vec3 worldPosition;
in mat3 TBN;

out vec4 FragColor;

uniform DirectionalLight directionalLight;
uniform PointLight pointLights[MAX_POINT_LIGHTS];
uniform int POINT_LIGHT_NUM;

uniform vec3 ambientColor;
layout(std140, binding = 0) uniform PerObjectUniforms
{
	mat4 perObjectModelMatrix;
	mat4 perObjectNormalMatrix4;
	vec4 perObjectCameraPositionOpacity;
};

layout(std140, binding = 1) uniform PerFrameUniforms
{
	mat4 perFrameViewMatrix;
	mat4 perFrameProjectionMatrix;
};

uniform vec3 pbrAlbedo;
uniform float pbrMetallic;
uniform float pbrRoughness;
uniform float pbrAo;
uniform vec3 pbrEmissiveColor;
uniform float pbrEmissiveIntensity;
uniform int useAlphaMask;
uniform float alphaCutoff;

uniform sampler2D albedoMap;
uniform sampler2D metallicMap;
uniform sampler2D roughnessMap;
uniform sampler2D aoMap;
uniform sampler2D emissiveMap;
uniform sampler2D normalMap;
uniform samplerCube irradianceMap;
uniform samplerCube prefilterMap;
uniform sampler2D brdfLut;
uniform int useAlbedoMap;
uniform int useMetallicMap;
uniform int useRoughnessMap;
uniform int useAoMap;
uniform int useEmissiveMap;
uniform int useNormalMap;
uniform int metallicMapChannel;
uniform int roughnessMapChannel;
uniform int aoMapChannel;
uniform int useIBL;
uniform float iblDiffuseStrength;
uniform float iblSpecularStrength;
uniform float iblMaxReflectionLod;

// Day/night split: same light model as pbr.frag, but the night hemisphere
// fades to an emissive city-light map instead of pure black.
uniform sampler2D celestialNightMap;
uniform int useCelestialNightMap;
uniform vec3 celestialSunPosition;
uniform float celestialNightIntensity;
uniform float celestialNightAmbient;
uniform float celestialTermStart;
uniform float celestialTermEnd;

#include "pbr_lighting.glsl"
#include "pbr_csm_shadow.glsl"
#include "pbr_point_shadow.glsl"

float selectTextureChannel(vec4 value, int channel)
{
	if (channel == 1)
	{
		return value.g;
	}
	if (channel == 2)
	{
		return value.b;
	}
	if (channel == 3)
	{
		return value.a;
	}
	return value.r;
}

void main()
{
	vec3 n = normalize(normal);
	if (useNormalMap == 1)
	{
		vec3 tangentNormal = texture(normalMap, uv).rgb * 2.0 - vec3(1.0);
		n = normalize(TBN * tangentNormal);
	}

	vec3 v = normalize(perObjectCameraPositionOpacity.xyz - worldPosition);

	vec3 albedo = pbrAlbedo;
	float albedoAlpha = 1.0;
	if (useAlbedoMap == 1)
	{
		vec4 albedoSample = texture(albedoMap, uv);
		albedo = pow(albedoSample.rgb, vec3(2.2));
		albedoAlpha = albedoSample.a;
	}
	if (useAlphaMask == 1 && albedoAlpha < alphaCutoff)
	{
		discard;
	}

	float metallic = clamp(pbrMetallic, 0.0, 1.0);
	if (useMetallicMap == 1)
	{
		metallic = selectTextureChannel(texture(metallicMap, uv), metallicMapChannel);
	}

	float roughness = clamp(pbrRoughness, 0.04, 1.0);
	if (useRoughnessMap == 1)
	{
		roughness = clamp(selectTextureChannel(texture(roughnessMap, uv), roughnessMapChannel), 0.04, 1.0);
	}

	float ao = clamp(pbrAo, 0.0, 1.0);
	if (useAoMap == 1)
	{
		ao = selectTextureChannel(texture(aoMap, uv), aoMapChannel);
	}

	vec3 lightColor = directionalLight.color * directionalLight.intensity;
	vec3 lightDirection = normalize(-directionalLight.direction);
	float directionalShadow = calculateCsmShadow(worldPosition, n, lightDirection);
	vec3 color = calculatePbrLight(lightColor, lightDirection, n, v, albedo, metallic, roughness) * (1.0 - directionalShadow);

	for (int i = 0; i < POINT_LIGHT_NUM && i < MAX_POINT_LIGHTS; ++i)
	{
		vec3 l = pointLights[i].position - worldPosition;
		float distance = length(l);
		l = normalize(l);
		float attenuation = 1.0 / max(pointLights[i].k2 * distance * distance + pointLights[i].k1 * distance + pointLights[i].k0, 0.0001);
		float pointShadow = calculatePbrPointShadow(worldPosition, pointLights[i].position, i);
		color += calculatePbrLight(pointLights[i].color * attenuation, l, n, v, albedo, metallic, roughness) * (1.0 - pointShadow);
	}

	vec3 emissive = pbrEmissiveColor * pbrEmissiveIntensity;
	if (useEmissiveMap == 1)
	{
		emissive += texture(emissiveMap, uv).rgb * pbrEmissiveIntensity;
	}

	vec3 ambient = ambientColor * albedo * ao;
	if (useIBL == 1)
	{
		ambient = calculateIblAmbient(n, v, albedo, metallic, roughness, ao);
	}

	// Terminator blend relative to the sun direction (the sun sits at the
	// scene origin, all bodies orbit around it).
	vec3 sunDirection = normalize(celestialSunPosition - worldPosition);
	float sunAmount = dot(n, sunDirection);
	float dayBlend = smoothstep(celestialTermStart, celestialTermEnd, sunAmount);
	if (useCelestialNightMap == 0)
	{
		dayBlend = 1.0;
	}

	// The day term is mixed in by dayBlend below, so ambient/emissive are
	// added once here instead of being attenuated twice.
	vec3 day = color + ambient + emissive;
	vec3 night = albedo * celestialNightAmbient;
	if (useCelestialNightMap == 1)
	{
		// The light map is authored in sRGB like the albedo, so decode it the
		// same way before mixing; otherwise the lights read about a stop hot.
		vec3 lightMap = pow(texture(celestialNightMap, uv).rgb, vec3(2.2));
		night += lightMap * celestialNightIntensity;
	}

	vec3 result = mix(night, day, dayBlend);
	FragColor = vec4(result, perObjectCameraPositionOpacity.w);
}
