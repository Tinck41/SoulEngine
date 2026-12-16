cbuffer UBO : register(b0, space1) {
	float4x4 view_proj;
}

cbuffer LightInfo : register(b1, space1) {
	uint point_light_count;
	uint spot_light_count;

	uint2 padding;

	float4x4 dir_light_mat;
}

struct InstanceData {
	float4x4 model;
	uint flags;
	uint3 padding;
};

struct Input {
	float3 position : TEXCOORD0;
	float4 color : TEXCOORD1;
	float2 uv : TEXCOORD2;
	float3 normal : TEXCOORD3;
};

struct Output {
	float4 position : SV_Position;
	float4 color : TEXCOORD0;
	float2 uv : TEXCOORD1;
	float3 normal : TEXCOORD2;
	float3 frag_pos : TEXCOORD3;
	float4 frag_pos_light_space : TEXCOORD4;
	uint flags : TEXCOORD5;
	uint id : TEXCOORD6;
};

StructuredBuffer<InstanceData> DataBuffer : register(t0, space0);

Output main(Input input, uint id : SV_InstanceID) {
	Output output;

	InstanceData instance = DataBuffer[id];

	output.position = mul(view_proj, mul(instance.model, float4(input.position, 1)));
	output.color = input.color;
	output.uv = input.uv;
	output.normal = mul((float3x3)instance.model, input.normal);
	output.frag_pos = mul(instance.model, float4(input.position, 1)).xyz;
	output.frag_pos_light_space = mul(dir_light_mat, float4(output.frag_pos, 1));
	output.flags = instance.flags;
	output.id = id;

	return output;
}

