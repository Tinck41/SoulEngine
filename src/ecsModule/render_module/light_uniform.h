#pragma once

#include "glm.hpp"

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
		float padding;
	};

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

		float padding[3];
	};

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
