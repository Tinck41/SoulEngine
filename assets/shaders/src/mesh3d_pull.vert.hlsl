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
	float4x4 normal_matrix;
	uint flags;
	uint3 padding;
};

struct Input {
	float3 position : TEXCOORD0;
	float4 color : TEXCOORD1;
	float2 uv : TEXCOORD2;
	float3 normal : TEXCOORD3;
	float4 tangent : TEXCOORD4;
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
	float3x3 TBN : TEXCOORD7;
};

StructuredBuffer<InstanceData> DataBuffer : register(t0, space0);

Output main(Input input, uint id : SV_InstanceID) {
	Output output;

	InstanceData instance = DataBuffer[id];

	float3 N = normalize(mul((float3x3)instance.normal_matrix, input.normal));
	float3 T = normalize(mul((float3x3)instance.model, input.tangent.xyz));

	T = normalize(T - dot(T, N) * N);

	float3 B = cross(N, T) * input.tangent.w;

	float3x3 TBN = transpose(float3x3(T, B, N));

	output.position = mul(view_proj, mul(instance.model, float4(input.position, 1)));
	output.color = input.color;
	output.uv = input.uv;
	output.normal = N;
	output.frag_pos = mul(instance.model, float4(input.position, 1)).xyz;
	output.frag_pos_light_space = mul(dir_light_mat, float4(output.frag_pos, 1));
	output.flags = instance.flags;
	output.id = id;
	output.TBN = TBN;

	return output;
}

