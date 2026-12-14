#version 330 core
uniform vec2 extent;
uniform float phase;
uniform bool night;
uniform vec3 ground;
uniform float wash;
in vec2 point;
in vec2 uv;
flat in float softness;
flat in float blur;
flat in float offset;
out vec4 pixel;

float bell(float x) { return exp(-x*x); }
float unit(float x) { return clamp(x, 0.0, 1.0); }

void main() {
	float time = phase * 6.28318530718;
	float fade = unit((1500.0 - point.y) / 300.0);
	float veil = wash * unit((0.8 - point.x / extent.x) / 0.35);
	if (softness < 0.0) {
		float depth = point.y / 1500.0;
		float u = (point.x - 290.0) / (150.0 + point.y);
		float f = u + 0.045 * sin(time + 2.0*u);
		float rays = 0.5 + 0.22*cos(16.0*f) + 0.16*sin(37.0*f) + 0.12*sin(69.0*f + time);
		float light = (0.44*bell(1.35*u) + 0.82*rays*bell(1.9*u)) * exp(-6.5*depth);
		vec3 water = night ? mix(vec3(0,77,140), vec3(1,28,57), depth)
		                   : mix(vec3(45,171,244), vec3(174,225,255), depth);
		vec3 sun = night ? vec3(38,248,255) : vec3(255);
		vec3 colour = mix(water, sun, unit(light)) / 255.0;
		pixel = vec4(mix(ground, colour, fade * (1.0 - veil)), 1.0);
		return;
	}
	float d = 1.0 - length(uv);
	float s = max(softness, 0.46 * fwidth(d));
	if (d < -2.0 * s) discard;
	float face = unit(0.5 + d / (2.0 * s));
	float tilt = 0.16 * cos(time + offset);
	float arc = pow(unit(abs(dot(vec2(0.64 + tilt, 0.76), uv))), 4.0);
	float band = (d - 0.09) / (0.091 + s);
	float tint = 0.5 + 0.5 * sin(6.0*(uv.y - uv.x) + 4.0*band + time + offset);
	vec3 film = mix(vec3(143,255,250), vec3(255,164,247), tint);
	film = mix(film, vec3(255,255,161), bell((uv.y - uv.x)*3.0 - sin(time + offset)));
	if (night) film = mix(vec3(28,211,255), vec3(15,252,215), unit(0.5*(uv.x+uv.y+1.0)));

	// Accumulate the lens as a premultiplied colour. The framebuffer keeps
	// the water and deeper bubbles visible through its transparent centre.
	vec4 glass = vec4(night ? vec3(0,51,100) : vec3(82,177,247), 1) * face * (0.48 - 0.18*uv.y);
	glass = mix(glass, vec4(film, 1), unit((0.26 + 1.1*arc) * bell(band) * face));
	vec4 white = vec4(255,255,255,1);
	glass = mix(glass, white, (0.12 + 0.72*arc) * bell((d - 0.045)/(0.026 + s)) * face);
	glass = mix(glass, white, 0.36 * bell((uv.y + 0.91)/0.048) * bell((uv.x + 0.21)*2.7) * face);
	vec4 edge = night ? vec4(63,236,255,1) : white;
	glass = mix(glass, edge, 0.95 * bell(d / (0.009 + s)));
	vec2 glint = vec2(0.50 + tilt, -0.58 + tilt*0.52);
	float spot = length(uv - glint) / (0.075 + s);
	glass = mix(glass, white, unit((bell(spot) + 0.46*bell(spot*0.4)) * face));
	pixel = vec4(mix(glass.rgb/255.0, ground*glass.a, veil), glass.a) * fade / (1.0 + 23.0*blur);
}
