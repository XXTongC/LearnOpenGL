#version 460 core

uniform mat4 modelMatrix;
uniform mat4 viewMatrix;
uniform mat4 projectionMatrix;
uniform mat3 normalMatrix;

in vec3 aPos;
in vec3 aNormal;

out vec3 vWorldPos;
out vec3 vCenter;

void main()
{
	vec4 worldPosition = modelMatrix * vec4(aPos, 1.0);
	vWorldPos = worldPosition.xyz;
	vCenter = vec3(modelMatrix[3][0], modelMatrix[3][1], modelMatrix[3][2]);
	gl_Position = projectionMatrix * viewMatrix * worldPosition;
}
