#pragma once

#include "flecs.h"
#include "glm.hpp"
#include "SDL3/SDL_gpu.h"
#include "gpu_buffer.h"

#include <cstdint>
#include <memory>

namespace se {
	// What collection puts into ExtractedRenderData<ExtractedSprite>; the extractor turns it into a SpriteInstance.
	struct ExtractedSprite {
		flecs::entity_t entity = 0;

		glm::vec2 translation;
		glm::vec3 rotation;
		glm::vec2 scale;
		glm::vec4 color;

		glm::vec2 size;          // texture region size in pixels (atlas frame or the whole texture)
		glm::vec2 uv;            // region origin in pixels
		glm::vec2 texture_size;
	};

	struct CirlceUniform {
		float radius;
		float softness;
		glm::vec2 center;
	};

	// Tags of the instance vertex buffer (RenderDataExtractor) and of the global quad index buffer.
	struct SpriteInstanceData {};
	struct SpriteQuadIndices {};

	// Default sprite shader. Set up by an observer when added.
	struct SpriteRenderer {
		flecs::entity_t shader_entity = 0;
	};

	struct SpriteRenderModule {
		SpriteRenderModule(flecs::world& world);
	};
}
