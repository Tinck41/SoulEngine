struct Output {
	float4 position : SV_Position;
	float3 uv       : TEXCOORD1;
};

cbuffer ViewUniform : register(b0, space1) {
	float4x4 view_proj : packoffset(c0);
	float3   view_pos  : packoffset(c4);
};

static const float3 vertices[] = {
	{ -1.0f,  1.0f, -1.0f },
	{ -1.0f, -1.0f, -1.0f },
	{  1.0f, -1.0f, -1.0f },
	{  1.0f, -1.0f, -1.0f },
	{  1.0f,  1.0f, -1.0f },
	{ -1.0f,  1.0f, -1.0f },

	{ -1.0f, -1.0f,  1.0f },
	{ -1.0f, -1.0f, -1.0f },
	{ -1.0f,  1.0f, -1.0f },
	{ -1.0f,  1.0f, -1.0f },
	{ -1.0f,  1.0f,  1.0f },
	{ -1.0f, -1.0f,  1.0f },

	{ 1.0f, -1.0f, -1.0f,},
	{ 1.0f, -1.0f,  1.0f,},
	{ 1.0f,  1.0f,  1.0f,},
	{ 1.0f,  1.0f,  1.0f,},
	{ 1.0f,  1.0f, -1.0f,},
	{ 1.0f, -1.0f, -1.0f,},

	{ -1.0f, -1.0f,  1.0f },
	{ -1.0f,  1.0f,  1.0f },
	{  1.0f,  1.0f,  1.0f },
	{  1.0f,  1.0f,  1.0f },
	{  1.0f, -1.0f,  1.0f },
	{ -1.0f, -1.0f,  1.0f },

	{ -1.0f,  1.0f, -1.0f },
	{  1.0f,  1.0f, -1.0f },
	{  1.0f,  1.0f,  1.0f },
	{  1.0f,  1.0f,  1.0f },
	{ -1.0f,  1.0f,  1.0f },
	{ -1.0f,  1.0f, -1.0f },

	{ -1.0f, -1.0f, -1.0f },
	{ -1.0f, -1.0f,  1.0f },
	{  1.0f, -1.0f, -1.0f },
	{  1.0f, -1.0f, -1.0f },
	{ -1.0f, -1.0f,  1.0f },
	{  1.0f, -1.0f,  1.0f }
};

Output main(uint id : SV_VertexID) {
	Output output;

	float3 position = vertices[id];

	output.position = mul(view_proj, float4(position + view_pos, 1.0)).xyww;
	output.uv = position;

	return output;
}

