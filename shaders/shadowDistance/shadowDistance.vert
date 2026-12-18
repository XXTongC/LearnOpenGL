#version 460 core
layout(location = 0) in vec3 aPos;
// Matches col0..col3 in pbr_instanced.vert.
layout(location = 5) in mat4 instanceMatrix;
uniform bool useInstanceMatrix;

uniform mat4 modelMatrix;
uniform mat4 lightSpaceMatrix;
out vec3 worldPosition;
void main()
{
    mat4 model = useInstanceMatrix ? modelMatrix * instanceMatrix : modelMatrix;
    worldPosition = (model * vec4(aPos, 1.0)).xyz;
    gl_Position = lightSpaceMatrix * model * vec4(aPos, 1.0);
}
