#version 450

// TG Check: the live drops are made at a part of the card's pixels (all of
// them while the video card keeps up) and stretched here to the whole card.
// Catmull-Rom (bicubic): sharper than the plain linear stretching, which
// looked soft on large screens.

layout(location = 0) in vec2 v_texcoord;
layout(location = 0) out vec4 fragColor;

layout(binding = 1) uniform sampler2D s_low;

layout(std140, binding = 0) uniform Params {
	vec4 flip; // x: 1 when the picture lies bottom up (OpenGL); yz: its size
};

// Nine linear samples make the sixteen of the cubic (the weights of the
// neighbours folded in pairs).
vec3 catmullRom(vec2 uv) {
	vec2 size = max(flip.yz, vec2(1.0)); // (no textureSize in ES 1.0)
	vec2 samplePos = uv * size;
	vec2 texPos1 = floor(samplePos - 0.5) + 0.5;
	vec2 f = samplePos - texPos1;

	vec2 w0 = f * (-0.5 + f * (1.0 - 0.5 * f));
	vec2 w1 = 1.0 + f * f * (-2.5 + 1.5 * f);
	vec2 w2 = f * (0.5 + f * (2.0 - 1.5 * f));
	vec2 w3 = f * f * (-0.5 + 0.5 * f);

	vec2 w12 = w1 + w2;
	vec2 offset12 = w2 / w12;

	vec2 texPos0 = (texPos1 - 1.0) / size;
	vec2 texPos3 = (texPos1 + 2.0) / size;
	vec2 texPos12 = (texPos1 + offset12) / size;

	vec3 result = vec3(0.0);
	result += texture(s_low, vec2(texPos0.x, texPos0.y)).rgb * w0.x * w0.y;
	result += texture(s_low, vec2(texPos12.x, texPos0.y)).rgb * w12.x * w0.y;
	result += texture(s_low, vec2(texPos3.x, texPos0.y)).rgb * w3.x * w0.y;

	result += texture(s_low, vec2(texPos0.x, texPos12.y)).rgb * w0.x * w12.y;
	result += texture(s_low, vec2(texPos12.x, texPos12.y)).rgb * w12.x * w12.y;
	result += texture(s_low, vec2(texPos3.x, texPos12.y)).rgb * w3.x * w12.y;

	result += texture(s_low, vec2(texPos0.x, texPos3.y)).rgb * w0.x * w3.y;
	result += texture(s_low, vec2(texPos12.x, texPos3.y)).rgb * w12.x * w3.y;
	result += texture(s_low, vec2(texPos3.x, texPos3.y)).rgb * w3.x * w3.y;
	return clamp(result, 0.0, 1.0);
}

void main() {
	vec2 uv = v_texcoord;
	if (flip.x > 0.5) {
		uv.y = 1.0 - uv.y;
	}
	fragColor = vec4(catmullRom(uv), 1.0);
}
