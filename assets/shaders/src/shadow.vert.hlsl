cbuffer UBO : register(b0, space1) {
	float4x4 light_view_proj;
};

struct InstanceData {
	float4x4 model;
	float4x4 normal_matrix;
	uint4 flags_padding;
};

StructuredBuffer<InstanceData> DataBuffer : register(t0, space0);

float4 main(float3 position : POSITION, uint id : SV_InstanceID) : SV_Position {
	return mul(light_view_proj, mul(DataBuffer[id].model, float4(position, 1.0)));
}
