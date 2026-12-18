cbuffer UBO : register(b0, space3) {
	float4x4 view_proj;
	float3 view_position;
}

cbuffer DirLight : register(b1, space3) {
	float4 dir_light_direction;

	float4 dir_light_ambient;
	float4 dir_light_diffuse;
	float4 dir_light_specular;
}

cbuffer LightInfo : register(b2, space3) {
	uint point_light_count;
	uint spot_light_count;

	float2 padding;
	float4x4 pad;
}

struct PointLight {
	float4 position;

	float4 ambient;
	float4 diffuse;
	float4 specular;

	float linear_k;
	float constant_k;
	float quadratic_k;

	int shadow_index; // first of the light's 6 ShadowViews entries (one per cube face); -1: no shadow
};

// One shadow view (a point light cube face or a spot light): the view_proj its atlas tile was rendered with.
struct ShadowView {
	float4x4 view_proj;
	float4 uv_rect; // tile in atlas uv: xy origin, zw size
	float4 params;  // x: world size of one shadow texel at unit distance from the light
};

struct SpotLight {
	float4 position;
	float4 direction;

	float4 ambient;
	float4 diffuse;
	float4 specular;

	float cut_off_angle;
	float outer_cut_off_angle;

	float linear_k;
	float constant_k;
	float quadratic_k;

	int shadow_index; // ShadowViews entry; -1: no shadow
	float2 padding;
};

struct Material {
	float shininess;
	float3 padding;
};

struct Input {
	float4 color : TEXCOORD0;
	float2 uv : TEXCOORD1;
	float3 normal : TEXCOORD2;
	float3 frag_pos : TEXCOORD3;
	float4 frag_pos_light_space : TEXCOORD4;
	uint flags : TEXCOORD5;
	uint id : TEXCOORD6;
	float3x3 TBN : TEXCOORD7;
};

// sampled textures first (t0..t3), then storage buffers (t4..t7)
Texture2D<float4> diffuse_map : register(t0, space2);
Texture2D<float4> specular_map : register(t1, space2);
Texture2D<float4> normal_map : register(t2, space2);
Texture2D<float> shadow_map : register(t3, space2);
Texture2D<float> shadow_atlas : register(t4, space2);
StructuredBuffer<Material> MaterialBuffer : register(t5, space2);
StructuredBuffer<PointLight> PointLightBuffer : register(t6, space2);
StructuredBuffer<SpotLight> SpotLightBuffer : register(t7, space2);
StructuredBuffer<ShadowView> ShadowViews : register(t8, space2);
SamplerState diffuse_smp : register(s0, space2);
SamplerState specular_smp : register(s1, space2);
SamplerState normal_smp : register(s2, space2);
SamplerState shadow_smp : register(s3, space2);
SamplerState shadow_atlas_smp : register(s4, space2);

static const uint TEXTURED = 1u << 0;
static const uint HAS_NORMAL_MAP = 1u << 1;

float calculate_shadow(float4 frag_pos_light_space, float bias) {
	float3 proj_coords = frag_pos_light_space.xyz / frag_pos_light_space.w;

	if (proj_coords.z > 1.0) {
		return 0.0;
	}

	float2 uv = float2(
		proj_coords.x * 0.5 + 0.5,
		0.5 - proj_coords.y * 0.5
	);

	uint width, height;
	shadow_map.GetDimensions(width, height);

	float2 texel_size = 1.0 / float2(width, height);

	float current_depth = proj_coords.z;
	float shadow = 0.0;

	for (int x = -1; x <= 1; ++x) {
		for (int y = -1; y <= 1; ++y) {
			float2 offset = float2(x, y) * texel_size;
			float pcf_depth = shadow_map.Sample( shadow_smp, uv + offset).r;

			shadow += current_depth - bias > pcf_depth ? 1.0 : 0.0;
		}
	}

	return shadow / 9.0;
}

// Cube face by the major axis of the light -> fragment vector: +X, -X, +Y, -Y, +Z, -Z.
uint cube_face(float3 d) {
	float3 a = abs(d);

	if (a.x >= a.y && a.x >= a.z) {
		return d.x > 0.0 ? 0u : 1u;
	}

	if (a.y >= a.z) {
		return d.y > 0.0 ? 2u : 3u;
	}

	return d.z > 0.0 ? 4u : 5u;
}

// Shadow from one atlas view, 0: lit, 1: fully shadowed. distance: light -> fragment.
float sample_shadow_view(ShadowView view, float3 frag_pos, float3 normal, float distance) {
	// normal offset bias: one shadow texel spans params.x * distance world units here
	float3 sample_pos = frag_pos + normal * view.params.x * distance * 1.5;

	float4 clip = mul(view.view_proj, float4(sample_pos, 1.0));

	// behind the light
	if (clip.w <= 0.0) {
		return 0.0;
	}

	float3 ndc = clip.xyz / clip.w;

	// outside the view (spot light cone) or beyond the shadow range
	if (any(abs(ndc.xy) > 1.0) || ndc.z > 1.0) {
		return 0.0;
	}

	uint width, height;
	shadow_atlas.GetDimensions(width, height);

	float2 texel = 1.0 / float2(width, height);
	float2 uv = view.uv_rect.xy + float2(ndc.x * 0.5 + 0.5, 0.5 - ndc.y * 0.5) * view.uv_rect.zw;

	// PCF taps must stay inside the tile: the neighbours belong to other views
	float2 uv_min = view.uv_rect.xy + texel * 0.5;
	float2 uv_max = view.uv_rect.xy + view.uv_rect.zw - texel * 0.5;

	float shadow = 0.0;

	for (int x = -1; x <= 1; ++x) {
		for (int y = -1; y <= 1; ++y) {
			float2 tap = clamp(uv + float2(x, y) * texel, uv_min, uv_max);

			// SampleLevel: no derivatives inside the per-light loops
			float depth = shadow_atlas.SampleLevel(shadow_atlas_smp, tap, 0).r;

			shadow += ndc.z - 0.00005 > depth ? 1.0 : 0.0;
		}
	}

	return shadow / 9.0;
}

float calc_point_shadow(PointLight light, float3 frag_pos, float3 normal) {
	if (light.shadow_index < 0) {
		return 0.0;
	}

	float3 to_frag = frag_pos - light.position.xyz;
	ShadowView view = ShadowViews[light.shadow_index + cube_face(to_frag)];

	return sample_shadow_view(view, frag_pos, normal, length(to_frag));
}

float calc_spot_shadow(SpotLight light, float3 frag_pos, float3 normal) {
	if (light.shadow_index < 0) {
		return 0.0;
	}

	return sample_shadow_view(ShadowViews[light.shadow_index], frag_pos, normal, length(frag_pos - light.position.xyz));
}

float3 calc_dir_light(float3 normal, float3 frag_pos, float3 view_dir, float2 uv, float shadow, Material material) {
	float3 ambient = dir_light_ambient.rgb * diffuse_map.Sample(diffuse_smp, uv).rgb;

	float3 light_dir = normalize(-dir_light_direction.xyz);
	float diff = max(dot(normal, light_dir), 0);
	float3 diffuse = dir_light_diffuse.rgb * (diff * diffuse_map.Sample(diffuse_smp, uv).rgb);

	float3 half_way_dir = normalize(light_dir + view_dir);
	float spec = pow(max(dot(view_dir, half_way_dir), 0), material.shininess);
	float3 specular = dir_light_specular.rgb * (spec * specular_map.Sample(specular_smp, uv).rgb);

	return (ambient + (1.0 - shadow) * (diffuse + specular));
}

float3 calc_point_light(PointLight light, float3 normal, float3 frag_pos, float3 view_dir, float2 uv, float shadow, Material material) {
	float distance = length(light.position.xyz - frag_pos);
	float attenuation = 1.0 / (light.constant_k + light.linear_k * distance + 
			light.quadratic_k * (distance * distance));

	float3 ambient = light.ambient.rgb * diffuse_map.Sample(diffuse_smp, uv).rgb;

	float3 light_dir = normalize(light.position.xyz - frag_pos);
	float diff = max(dot(normal, light_dir), 0);
	float3 diffuse = light.diffuse.rgb * (diff * diffuse_map.Sample(diffuse_smp, uv).rgb);

	float3 half_way_dir = normalize(light_dir + view_dir);
	float spec = pow(max(dot(view_dir, half_way_dir), 0), material.shininess);
	float3 specular = light.specular.rgb * (spec * specular_map.Sample(specular_smp, uv).rgb);

	ambient *= attenuation;
	diffuse *= attenuation;
	specular *= attenuation;

	return (ambient + (1.0 - shadow) * (diffuse + specular));
}

float3 calc_spot_light(SpotLight light, float3 normal, float3 frag_pos, float3 view_dir, float2 uv, float shadow, Material material) {
	float3 light_dir = normalize(light.position.xyz - frag_pos);
	float theta = dot(light_dir, normalize(-light.direction.xyz));
	float epsilon  = light.cut_off_angle - light.outer_cut_off_angle;
	float intensity = clamp((theta - light.outer_cut_off_angle) / epsilon, 0.0, 1.0);

	float distance = length(light.position.xyz - frag_pos);
	float attenuation = 1.0 / (light.constant_k + light.linear_k * distance + 
			light.quadratic_k * (distance * distance));


	float3 ambient = light.ambient.rgb * diffuse_map.Sample(diffuse_smp, uv).rgb;

	float diff = max(dot(normal, light_dir), 0);
	float3 diffuse = light.diffuse.rgb * (diff * diffuse_map.Sample(diffuse_smp, uv).rgb);

	float3 half_way_dir = normalize(light_dir + view_dir);
	float spec = pow(max(dot(view_dir, half_way_dir), 0), material.shininess);
	float3 specular = light.specular.rgb * (spec * specular_map.Sample(specular_smp, uv).rgb);

	ambient *= attenuation;
	diffuse *= attenuation;
	specular *= attenuation;

	diffuse *= intensity;
	specular *= intensity;

	return (ambient + (1.0 - shadow) * (diffuse + specular));
}

float4 main(Input input) : SV_Target0 {
	Material material = MaterialBuffer[input.id];

	float3 geometric_normal = normalize(input.normal);
	float3 normal = geometric_normal;

	if (input.flags & HAS_NORMAL_MAP) {
		normal = normal_map.Sample(normal_smp, input.uv).rgb;
		normal = normal * 2.0 - 1.0;
		normal = normalize(mul(input.TBN, normal));
	}

	float3 light_dir = normalize(-dir_light_direction.xyz);
	float bias = max(0.05 * (1.0 - dot(geometric_normal, light_dir)), 0.005);
	float shadow = calculate_shadow(input.frag_pos_light_space, bias);

	float3 view_direction = normalize(view_position - input.frag_pos);

	float3 result = calc_dir_light(normal, input.frag_pos, view_direction, input.uv, shadow, material);

	for (uint p = 0; p < point_light_count; ++p) {
		PointLight light = PointLightBuffer[p];
		float point_shadow = calc_point_shadow(light, input.frag_pos, geometric_normal);

		result += calc_point_light(light, normal, input.frag_pos, view_direction, input.uv, point_shadow, material);
	}

	for (uint s = 0; s < spot_light_count; ++s) {
		SpotLight spot = SpotLightBuffer[s];
		float spot_shadow = calc_spot_shadow(spot, input.frag_pos, geometric_normal);

		result += calc_spot_light(spot, normal, input.frag_pos, view_direction, input.uv, spot_shadow, material);
	}

	return input.color * float4(result, 1.0);
}

