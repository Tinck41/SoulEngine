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
	uint flags : TEXCOORD4;
	uint id : TEXCOORD5;
};

Texture2D<float4> diffuse_map : register(t0, space2);
Texture2D<float4> specular_map : register(t1, space2);
StructuredBuffer<Material> MaterialBuffer : register(t2, space2);
StructuredBuffer<PointLight> PointLightBuffer : register(t3, space2);
StructuredBuffer<SpotLight> SpotLightBuffer : register(t4, space2);
SamplerState diffuse_smp : register(s0, space2);
SamplerState specular_smp : register(s1, space2);

static const uint TEXTURED = 1u << 0;

float3 calc_dir_light(float3 normal, float3 frag_pos, float3 view_dir, float2 uv, Material material) {
	float3 ambient = dir_light_ambient.rgb * diffuse_map.Sample(diffuse_smp, uv).rgb;

	float3 light_dir = normalize(-dir_light_direction.xyz);
	float diff = max(dot(normal, light_dir), 0);
	float3 diffuse = dir_light_diffuse.rgb * (diff * diffuse_map.Sample(diffuse_smp, uv).rgb);

	float3 view_direction = normalize(view_position - frag_pos);
	float3 reflect_direction = reflect(-light_dir, normal);
	float spec = pow(max(dot(view_direction, reflect_direction), 0), material.shininess);
	float3 specular = dir_light_specular.rgb * (spec * specular_map.Sample(specular_smp, uv).rgb);

	return (ambient + diffuse + specular);
}

float3 calc_point_light(PointLight light, float3 normal, float3 frag_pos, float3 view_dir, float2 uv, Material material) {
	float distance = length(light.position.xyz - frag_pos);
	float attenuation = 1.0 / (light.constant_k + light.linear_k * distance + 
			light.quadratic_k * (distance * distance));

	float3 ambient = light.ambient.rgb * diffuse_map.Sample(diffuse_smp, uv).rgb;

	float3 light_dir = normalize(light.position.xyz - frag_pos);
	float diff = max(dot(normal, light_dir), 0);
	float3 diffuse = light.diffuse.rgb * (diff * diffuse_map.Sample(diffuse_smp, uv).rgb);

	float3 view_direction = normalize(view_position - frag_pos);
	float3 reflect_direction = reflect(-light_dir, normal);
	float spec = pow(max(dot(view_direction, reflect_direction), 0), material.shininess);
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

	float3 view_direction = normalize(view_position - frag_pos);
	float3 reflect_direction = reflect(-light_dir, normal);
	float spec = pow(max(dot(view_direction, reflect_direction), 0), material.shininess);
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

	float3 normal = normalize(input.normal);
	float3 view_direction = normalize(view_position - input.frag_pos);

	float3 result = calc_dir_light(normal, input.frag_pos, view_direction, input.uv, material);

	for (int i = 0; i < point_light_count; ++i) {
		result += calc_point_light(PointLightBuffer[i], normal, input.frag_pos, view_direction, input.uv, material);
	}

	for (int i = 0; i < spot_light_count; ++i) {
		result += calc_spot_light(SpotLightBuffer[i], normal, input.frag_pos, view_direction, input.uv, material);
	}

	return input.color * float4(result, 1.0);
}

