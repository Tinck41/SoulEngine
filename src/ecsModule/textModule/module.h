#pragma once

#include "SDL3/SDL.h"
#include "SDL3_ttf/SDL_ttf.h"
#include "ecsModule/transformModule/module.h"
#include "flecs.h"
#include "texture.h"
#include "color.h"

#include <string>
#include <memory>
#include <unordered_map>
#include <vector>

namespace se {
	class Font;

	struct InitText {};

	struct Text2d : public std::string {
		using std::string::string;

		Text2d(std::string string) : std::string(std::move(string)) {}
	};

	struct TextComputed {
		std::string computed_text;
		glm::vec2 alignment_offset;
	};

	struct TextFont {
		std::shared_ptr<Font> handle;
		float size;
		float font_scale;
		glm::ivec2 font_dpi;
		glm::vec2 alignment;
	};

	struct TextColor : public Color {
		using Color::Color;

		TextColor(const Color& color) : Color(color) {}
	};

	struct TextOutline {
		float width;
		Color color = TRANSPARENT;
	};

	struct TextShadow {
		glm::vec2 shift;
		Color color = BLACK;
	};

	struct TextData {
		glm::ivec2 size;
		glm::vec2 alignment_offset;
		float min_width;

		TTF_Text* ttf_data;
	};

	struct TextModule {
		TextModule(flecs::world& world);
	};
}
