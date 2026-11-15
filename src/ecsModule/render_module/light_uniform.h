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

	struct LightData {
		uint32_t point_light_count = 0;
		uint32_t spot_light_count = 0;
		float _padd[2];
	};
}
