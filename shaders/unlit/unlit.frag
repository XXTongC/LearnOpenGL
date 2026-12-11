#version 460 core

uniform sampler2D unlitDiffuse;
uniform float unlitIntensity;
uniform float unlitOpacity;

in vec2 uv;

out vec4 FragColor;

void main()
{
	vec4 texel = texture(unlitDiffuse, uv);
	FragColor = vec4(texel.rgb * unlitIntensity, texel.a * unlitOpacity);
}
