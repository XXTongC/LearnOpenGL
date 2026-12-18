#version 460 core

layout(location = 0) in vec3 aPos;
// Matches col0..col3 in pbr_instanced.vert.
layout(location = 5) in mat4 instanceMatrix;
uniform bool useInstanceMatrix;

uniform mat4 lightMatrix;  // lightProjection * lightView
uniform mat4 modelMatrix;

void main()
{
    mat4 model = useInstanceMatrix ? modelMatrix * instanceMatrix : modelMatrix;
    gl_Position = lightMatrix * model * vec4(aPos, 1.0);
}
