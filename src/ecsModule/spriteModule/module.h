#pragma once

#include "ecsModule/transformModule/module.h"
#include "flecs.h"
#include "vec2.hpp"
#include "vec4.hpp"
#include "texture.h"
#include "color.h"
#include "texture_atlas.h"

#include <optional>
#include <memory>
#include <map>
#include <variant>
#include <vector>
#include <unordered_map>

namespace se {
	struct Sprite {
		std::string path;
		glm::vec2 origin;
		Color color = WHITE;
		std::optional<TextureAtlas> texture_atlas;
		std::shared_ptr<Texture> texture;
		std::optional<glm::vec2> custom_size;
	};

	struct SpriteInstance {
		glm::vec4 translation;
		glm::vec4 rotation;
		glm::vec4 scale;
		glm::vec4 color;
		glm::vec2 uv;
		glm::vec2 size;
	};

	struct SpriteModule {
		SpriteModule(flecs::world& world);
	};
}
