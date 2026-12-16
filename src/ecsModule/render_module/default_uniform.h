#pragma once

#include "glm.hpp"

namespace se {
	struct ViewUniform {
		glm::mat4 view_proj;

		glm::vec3 view_position;
		float     _pad0;

		glm::ivec2 viewport;

		float time;
		float delta_time;
	};

	// 2D projection of a view (sprites, 2D text): the camera's screen ortho projection shifted by
	// the camera position, also for 3D cameras, whose ViewUniform holds a perspective projection.
	struct View2dUniform {
		glm::mat4 view_proj{ 1.f };
	};
}
