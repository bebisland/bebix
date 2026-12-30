shader_type spatial;
render_mode diffuse_burley, specular_schlick_ggx;


// ==================================================
// CONFIGURATION
// ==================================================

// Grid offset (meters)
const vec3 GRID_OFFSET = vec3(0, 0, 0);

// Surface
const vec3 BASE_COLOR = vec3(0.34, 0.36, 0.39);
const float SURFACE_ROUGHNESS = 0.85;
const float SURFACE_METALLIC = 0.0;
const float SURFACE_SPECULAR = 0.25;

// Grid dimensions
const float CELL_SIZE = 1.0;
const float SUBDIVISIONS = 4.0;
const float MAJOR_INTERVAL = 5.0;

// Physical line widths
const float MINOR_WIDTH = 0.006;
const float MAIN_WIDTH = 0.018;
const float MAJOR_WIDTH = 0.030;

// Grid colors
const vec3 MINOR_COLOR = vec3(0.48, 0.50, 0.53);
const vec3 MAIN_COLOR = vec3(0.72, 0.74, 0.77);
const vec3 MAJOR_COLOR = vec3(0.88, 0.90, 0.93);

// Grid opacity
const float MINOR_OPACITY = 0.30;
const float MAIN_OPACITY = 0.80;
const float MAJOR_OPACITY = 0.95;

// Checkerboard
const float CHECKER_STRENGTH = 0.10;

// Projection
const float TRIPLANAR_SHARPNESS = 12.0;

// Filtering
const float AA_STRENGTH = 1.5;
const float EPSILON = 0.00001;


// ==================================================
// VARYINGS
// ==================================================

varying vec3 grid_position;
varying vec3 grid_normal;


// ==================================================
// VERTEX
// ==================================================

void vertex() {
	vec3 object_scale = vec3(
		length(MODEL_MATRIX[0].xyz),
		length(MODEL_MATRIX[1].xyz),
		length(MODEL_MATRIX[2].xyz)
	);

	object_scale = max(
		object_scale,
		vec3(EPSILON)
	);

	grid_position = VERTEX * object_scale;

	grid_normal = normalize(
		NORMAL / object_scale
	);
}


// ==================================================
// COLOR SPACE
// ==================================================

vec3 srgb_to_linear(vec3 color) {
	return mix(
		pow(
			(color + 0.055) / 1.055,
			vec3(2.4)
		),
		color / 12.92,
		lessThan(color, vec3(0.04045))
	);
}


// ==================================================
// COORDINATE DERIVATIVES
// ==================================================

vec2 coordinate_derivatives(vec2 p) {
	vec2 dx = dFdx(p);
	vec2 dy = dFdy(p);

	return max(
		vec2(
			length(vec2(dx.x, dy.x)),
			length(vec2(dx.y, dy.y))
		),
		vec2(EPSILON)
	);
}


// ==================================================
// PRISTINE GRID
// ==================================================

float pristine_grid(
	vec2 position,
	float spacing,
	float physical_width
) {
	vec2 uv = position / spacing;

	vec2 deriv = coordinate_derivatives(uv);

	vec2 target_width = vec2(
		clamp(
			physical_width / spacing,
			EPSILON,
			0.5
		)
	);

	vec2 draw_width = min(
		max(target_width, deriv),
		vec2(0.5)
	);

	vec2 aa = deriv * AA_STRENGTH;

	vec2 grid_uv = 1.0 - abs(
		fract(uv) * 2.0 - 1.0
	);

	vec2 line = 1.0 - smoothstep(
		draw_width - aa,
		draw_width + aa,
		grid_uv
	);

	// Preserve subpixel line coverage.
	line *= clamp(
		target_width / draw_width,
		vec2(0.0),
		vec2(1.0)
	);

	// Fade into average coverage at distance.
	line = mix(
		line,
		target_width,
		clamp(
			deriv * 2.0 - 1.0,
			vec2(0.0),
			vec2(1.0)
		)
	);

	return line.x + line.y - line.x * line.y;
}


// ==================================================
// FILTERED CHECKERBOARD
// ==================================================

float checker_axis(float p, float footprint) {
	float w = max(footprint, EPSILON);

	float a = p - w * 0.5;
	float b = p + w * 0.5;

	float ia = 1.0 - abs(
		mod(a, 2.0) - 1.0
	);

	float ib = 1.0 - abs(
		mod(b, 2.0) - 1.0
	);

	return clamp(
		(ib - ia) / w,
		-1.0,
		1.0
	);
}


float filtered_checker(
	vec2 position,
	float spacing
) {
	vec2 uv = position / spacing;

	vec2 footprint = max(
		fwidth(uv),
		vec2(EPSILON)
	);

	float x = checker_axis(
		uv.x,
		footprint.x
	);

	float y = checker_axis(
		uv.y,
		footprint.y
	);

	return 0.5 - 0.5 * x * y;
}


// ==================================================
// GRID SURFACE
// ==================================================

vec3 draw_surface(vec2 p) {
	float minor_spacing = CELL_SIZE / SUBDIVISIONS;
	float major_spacing = CELL_SIZE * MAJOR_INTERVAL;

	// Checkerboard base.
	float checker = filtered_checker(
		p,
		CELL_SIZE
	);

	vec3 color = BASE_COLOR * mix(
		1.0 - CHECKER_STRENGTH,
		1.0 + CHECKER_STRENGTH,
		checker
	);

	// Minor grid.
	float minor = pristine_grid(
		p,
		minor_spacing,
		MINOR_WIDTH
	);

	// Main grid.
	float main = pristine_grid(
		p,
		CELL_SIZE,
		MAIN_WIDTH
	);

	// Major grid.
	float major = pristine_grid(
		p,
		major_spacing,
		MAJOR_WIDTH
	);

	// Distance-based detail filtering.
	vec2 footprint = coordinate_derivatives(p);

	float pixel_size = max(
		footprint.x,
		footprint.y
	);

	float minor_fade = 1.0 - smoothstep(
		minor_spacing * 0.15,
		minor_spacing * 0.65,
		pixel_size
	);

	minor *= minor_fade;

	// Blend grid layers.
	color = mix(
		color,
		MINOR_COLOR,
		minor * MINOR_OPACITY
	);

	color = mix(
		color,
		MAIN_COLOR,
		main * MAIN_OPACITY
	);

	color = mix(
		color,
		MAJOR_COLOR,
		major * MAJOR_OPACITY
	);

	return color;
}


// ==================================================
// TRIPLANAR PROJECTION
// ==================================================

vec3 triplanar_weights(vec3 normal) {
	vec3 weights = pow(
		abs(normalize(normal)),
		vec3(TRIPLANAR_SHARPNESS)
	);

	return weights / max(
		dot(weights, vec3(1.0)),
		EPSILON
	);
}


// ==================================================
// FRAGMENT
// ==================================================

void fragment() {
	// Apply physical grid offset.
	vec3 p = grid_position + GRID_OFFSET;

	vec3 weights = triplanar_weights(
		grid_normal
	);

	vec3 surface_x = draw_surface(p.zy);
	vec3 surface_y = draw_surface(p.xz);
	vec3 surface_z = draw_surface(p.xy);

	vec3 color =
		surface_x * weights.x +
		surface_y * weights.y +
		surface_z * weights.z;

	ALBEDO = OUTPUT_IS_SRGB
		? color
		: srgb_to_linear(color);

	METALLIC = SURFACE_METALLIC;
	ROUGHNESS = SURFACE_ROUGHNESS;
	SPECULAR = SURFACE_SPECULAR;
}
