#pragma once

#include "flecs.h"
#include "vec3.hpp"
#include "mat4x4.hpp"

namespace se {
	struct Dirty {};

	struct Transform {
		glm::vec3 translation{ 0.f, 0.f, 0.f };
		glm::vec3 scale{ 1.f, 1.f, 1.f };
		glm::vec3 rotation{ 0.f, 0.f, 0.f }; // Flecs constructs components without value-init: no default means garbage

		glm::mat4 matrix{ 1.f };
	};

	struct GlobalTransform : public Transform {
		GlobalTransform() = default;
		GlobalTransform(Transform&& transform) : Transform(transform) {}
	};

	struct TransformModule {
		TransformModule(flecs::world& world);
	};
}
