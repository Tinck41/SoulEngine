#pragma once

#include "SDL3/SDL.h"
#include "flecs.h"

#include <vector>

namespace se {
	struct Material {
		SDL_GPUGraphicsPipeline* pipeline;
		std::vector<SDL_GPUSampler*> samplers;

		std::vector<flecs::entity_t> vertex_uniforms;
		std::vector<flecs::entity_t> fragment_uniforms;
	};
}
