#version 330 core
// One draw. Instance zero fills the water. Subsequent instances only shade
// a small rectangle around their lens, in back-to-front order.
uniform vec2 extent;
uniform float phase;
layout(location = 0) in vec4 lens;  // centre, radius, softness
layout(location = 1) in vec3 path;  // phase, age at start, distance to rise
out vec2 point;
out vec2 uv;
flat out float softness;
flat out float blur;
flat out float offset;

void main() {
	vec2 corner = vec2(gl_VertexID & 1, gl_VertexID >> 1);
	offset = path.x;
	blur = lens.w;
	softness = -1.0;
	uv = vec2(0);
	point = corner * extent;
	if (gl_InstanceID > 0) {
		float time = phase * 6.28318530718;
		float wave = sin(time + offset);
		vec2 centre = lens.xy;
		float radius = lens.z;
		if (path.z > 0.0) {
			float age = fract(phase + path.y);
			radius *= smoothstep(0.0, 1.0, min(age, 1.0 - age) * 6.0);
			centre += vec2(18.0 * wave, path.z * (0.5 - age));
		} else if (lens.w > 0.0) {
			centre += vec2(18.0 * wave, 32.0 * cos(time + offset));
		} else {
			centre += vec2(13.0 * wave, 22.0 * cos(time + 2.0 * offset));
		}
		softness = lens.w + 0.6 / max(0.1, radius);
		uv = (corner * 2.0 - 1.0) * (1.06 + 2.0 * softness);
		point = centre + uv * radius * vec2(1.0 + 0.025 * wave, 1.0 - 0.025 * wave);
	}
	gl_Position = vec4(point / extent * vec2(2, -2) + vec2(-1, 1), 0, 1);
}
