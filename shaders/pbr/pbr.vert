#version 460 core

layout(location = 0) in vec3 aPos;
layout(location = 2) in vec2 aUV;
layout(location = 3) in vec3 aNormal;
layout(location = 4) in vec3 aTangent;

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

out vec2 uv;
out vec3 normal;
out vec3 worldPosition;
out mat3 TBN;

void main()
{
	vec4 world = perObjectModelMatrix * vec4(aPos, 1.0);
	worldPosition = world.xyz;
	normal = normalize(mat3(perObjectNormalMatrix4) * normalize(aNormal));
	vec3 tangent = normalize(mat3(perObjectModelMatrix) * aTangent);
	vec3 bitangent = normalize(cross(normal, tangent));
	TBN = mat3(tangent, bitangent, normal);
	uv = aUV;
	gl_Position = perFrameProjectionMatrix * perFrameViewMatrix * world;
}
