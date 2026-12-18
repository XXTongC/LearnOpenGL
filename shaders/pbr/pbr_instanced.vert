#version 460 core

layout(location = 0) in vec3 aPos;
layout(location = 2) in vec2 aUV;
layout(location = 3) in vec3 aNormal;
layout(location = 4) in vec3 aTangent;

// Per-instance model matrix, uploaded as four vec4 columns (see
// mesh/instancedMesh.h, which binds "col0".."col3" with divisor 1).
layout(location = 5) in vec4 col0;
layout(location = 6) in vec4 col1;
layout(location = 7) in vec4 col2;
layout(location = 8) in vec4 col3;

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
	mat4 instanceMatrix = mat4(col0, col1, col2, col3);
	mat4 worldMatrix = perObjectModelMatrix * instanceMatrix;
	vec4 world = worldMatrix * vec4(aPos, 1.0);
	worldPosition = world.xyz;
	normal = normalize(mat3(perObjectNormalMatrix4) * mat3(instanceMatrix) * normalize(aNormal));
	vec3 tangent = normalize(mat3(worldMatrix) * aTangent);
	vec3 bitangent = normalize(cross(normal, tangent));
	TBN = mat3(tangent, bitangent, normal);
	uv = aUV;
	gl_Position = perFrameProjectionMatrix * perFrameViewMatrix * world;
}
