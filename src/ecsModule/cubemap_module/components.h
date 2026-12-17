#pragma once

#include "texture.h"
#include "flecs.h"

#include <memory>

namespace se {
	struct SkyboxCubemap {
		std::shared_ptr<Texture> texture;
	};

	struct SkyboxRenderer {
		flecs::entity_t shader_entity = 0;
	};

	struct ExtractedSkybox {
		flecs::entity_t entity = 0;
	};
}
