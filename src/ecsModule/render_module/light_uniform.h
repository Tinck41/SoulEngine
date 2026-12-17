#pragma once

#include "glm.hpp"

#include <cstdint>

namespace se {
	struct PhongMaterial {
		float shininess;
		float padding[3];
	};

	struct PhongDirLight {
		glm::vec4 direction;

		glm::vec4 ambient;
		glm::vec4 diffuse;
		glm::vec4 specular;
	};

	struct PhongPointLight {
		glm::vec4 position;

		glm::vec4 ambient;
		glm::vec4 diffuse;
		glm::vec4 specular;

		float linear;
		float constant;
		float quadratic;

		// first of the light's 6 entries (one per cube face) in the ShadowViewData buffer; -1: no shadow
		std::int32_t shadow_index = -1;
	};
	static_assert(sizeof(PhongPointLight) == 80, "PhongPointLight must match struct PointLight in mesh3d_pull.frag.hlsl");

	// One shadow view (a point light cube face or a spot light) in the ShadowViewData buffer
	// (struct ShadowView in mesh3d_pull.frag.hlsl): the view_proj its atlas tile was rendered with.
	struct ShadowViewData {
		glm::mat4 view_proj;
		glm::vec4 uv_rect; // tile in atlas uv: xy origin, zw size
		glm::vec4 params;  // x: world size of one shadow texel at unit distance from the light
	};
	static_assert(sizeof(ShadowViewData) == 96, "ShadowViewData must match struct ShadowView");

	struct PhongSpotLight {
		glm::vec4 position;
		glm::vec4 direction;

		glm::vec4 ambient;
		glm::vec4 diffuse;
		glm::vec4 specular;

		float cut_off_angle;
		float outer_cut_off_angle;

		float linear;
		float constant;
		float quadratic;

		// entry in the ShadowViewData buffer; -1: no shadow
		std::int32_t shadow_index = -1;
		float padding[2];
	};
	static_assert(sizeof(PhongSpotLight) == 112, "PhongSpotLight must match struct SpotLight in mesh3d_pull.frag.hlsl");

	// cbuffer LightInfo in mesh3d_pull.vert.hlsl (b1, space1) and mesh3d_pull.frag.hlsl (b2, space3):
	// uint, uint, 8 bytes of padding, float4x4 => 80 bytes.
	struct LightData {
		uint32_t point_light_count = 0;
		uint32_t spot_light_count = 0;
		float _padd[2];
		glm::mat4 dir_light_mat{ 1.f };
	};
	static_assert(sizeof(LightData) == 80, "LightData must match cbuffer LightInfo");

	// cbuffer DirLight in mesh3d_pull.frag.hlsl (b1, space3): 4 x float4 => 64 bytes.
	struct DirLightUniform {
		glm::vec4 direction;

		glm::vec4 ambient;
		glm::vec4 diffuse;
		glm::vec4 specular;
	};
	static_assert(sizeof(DirLightUniform) == 64, "DirLightUniform must match cbuffer DirLight");
}
