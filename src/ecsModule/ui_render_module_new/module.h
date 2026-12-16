#pragma once

#include "ecsModule/transformModule/module.h"
#include "ecsModule/cameraModule/module.h"
#include "SDL3_ttf/SDL_ttf.h"
#include "flecs.h"
#include "glm.hpp"

namespace se {
	struct UiRenderModule {
		UiRenderModule(flecs::world& world);

		TTF_TextEngine* text_engine;
	};

}
