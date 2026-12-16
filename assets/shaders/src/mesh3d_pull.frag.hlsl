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
	float padding;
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
	float3 padding;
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
};

Texture2D<float4> diffuse_map : register(t0, space2);
Texture2D<float4> specular_map : register(t1, space2);
Texture2D<float> shadow_map : register(t2, space2);
StructuredBuffer<Material> MaterialBuffer : register(t3, space2);
StructuredBuffer<PointLight> PointLightBuffer : register(t4, space2);
StructuredBuffer<SpotLight> SpotLightBuffer : register(t5, space2);
SamplerState diffuse_smp : register(s0, space2);
SamplerState specular_smp : register(s1, space2);
SamplerState shadow_smp : register(s2, space2);

static const uint TEXTURED = 1u << 0;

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

float3 calc_point_light(PointLight light, float3 normal, float3 frag_pos, float3 view_dir, float2 uv, Material material) {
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

	return (ambient + diffuse + specular);
}

float3 calc_spot_light(SpotLight light, float3 normal, float3 frag_pos, float3 view_dir, float2 uv, Material material) {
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

	return (ambient + diffuse + specular);
}

float4 main(Input input) : SV_Target0 {
	Material material = MaterialBuffer[input.id];

	float3 light_dir = normalize(-dir_light_direction.xyz);
	float bias = max(0.05 * (1.0 - dot(input.normal, light_dir)), 0.005);  
	float shadow = calculate_shadow(input.frag_pos_light_space, bias);

	float3 normal = normalize(input.normal);
	float3 view_direction = normalize(view_position - input.frag_pos);

	float3 result = calc_dir_light(normal, input.frag_pos, view_direction, input.uv, shadow, material);

	for (int i = 0; i < point_light_count; ++i) {
		result += calc_point_light(PointLightBuffer[i], normal, input.frag_pos, view_direction, input.uv, material);
	}

	for (int i = 0; i < spot_light_count; ++i) {
		result += calc_spot_light(SpotLightBuffer[i], normal, input.frag_pos, view_direction, input.uv, material);
	}

	return input.color * float4(result, 1.0);
}

