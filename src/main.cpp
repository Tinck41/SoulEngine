#include "core/application.h"
#include "ecsModule/cameraModule/module.h"
#include "ecsModule/debug_module/module.h"
#include "ecsModule/default_modules.h"
#include "ecsModule/editor_module/module.h"
#include "ecsModule/inputModule/module.h"
#include "ecsModule/textModule/module.h"
#include "ecsModule/ui_render_module_new/components.h"
#include "ecsModule/ui_render_module_new/module.h"
#include "ecsModule/windowModule/module.h"
#include "ecsModule/spriteModule/module.h"
#include "ecsModule/assetModule/module.h"
#include "ecsModule/common.h"
#include "ecsModule/utils.h"
#include "ecsModule/ui_module/module.h"
#include "ecsModule/windowModule/components.h"
#include "ext/matrix_clip_space.hpp"
#include "spdlog/spdlog.h"
#include "texture_atlas.h"
#include <algorithm>
#include "ecsModule/render_module/module.h"
#include "ecsModule/sprite_render_module/module.h"
#include "ecsModule/text_render_module/module.h"
#include "utils/sdl.h"
#include "game_module.h"
#include "tiny_obj_loader.h"
#include "ecsModule/mesh3d_module/module.h"
#include "arena.h"
#include "public_api/functions.h"

namespace se {
	struct CameraController {
		float speed = 0;
	};
}

void default_init(flecs::iter& it, size_t) {
	using namespace se;

	auto world = it.stage();

	auto device = world.get_ref<RenderDevice>();
	const auto window = world.get<WindowModule>().main_window;

	glm::ivec2 window_size;

	SDL_GetWindowSize(window, &window_size.x, &window_size.y);

	auto depth_texture_create_info = SDL_GPUTextureCreateInfo{
		.format = SDL_GPU_TEXTUREFORMAT_D16_UNORM,
		.usage = SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET,
		.width = static_cast<Uint32>(window_size.x),
		.height = static_cast<Uint32>(window_size.y),
		.layer_count_or_depth = 1,
		.num_levels = 1,
	};

	auto shadow_texture_create_info = SDL_GPUTextureCreateInfo{
		.format = SDL_GPU_TEXTUREFORMAT_D16_UNORM,
		.usage = SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER,
		.width = static_cast<Uint32>(window_size.x),
		.height = static_cast<Uint32>(window_size.y),
		.layer_count_or_depth = 1,
		.num_levels = 1,
	};

	auto depth_texture = SDL_CreateGPUTexture(device->gpu, &depth_texture_create_info);
	auto shadow_texture = SDL_CreateGPUTexture(device->gpu, &shadow_texture_create_info);

	//auto shadow_camera = world.entity("shadow_camera")
	//	.set<se::Transform>({ .translation = { -4.f, 3.f, 4.f } })
	//	.set<se::RenderLayers>({ RenderLayers::layer(2) | RenderLayers::layer(1) })
	//	.set<se::Camera>({
	//		.look_at = glm::vec3(0.f, 0.f, -2.f),
	//		.viewport = window_size,
	//		.projection = glm::ortho(-10.0f, 10.0f, -10.0f, 10.0f, 0.f, 100.f),
	//		.render_target = se::Camera::Empty{},
	//		.depth_texture = shadow_texture,
	//		.depth_store_op = SDL_GPU_STOREOP_STORE,
	//	});

	auto window_entity = world.entity("main_window");

	auto camera = world.entity("camera")
		.add<Camera>()
		.add<RenderTexture>()
		.set<CameraController>({ 10 })
		.set<se::Transform>({ .translation = { 0.f, 0.f, 4.f } })
		.set<se::RenderLayers>({ RenderLayers::layer(2) | RenderLayers::layer(1) })
		.set<RenderTarget, RenderTarget::WindowEntity>(RenderTarget::WindowEntity{ .entity = window_entity})
		.set<se::Camera3d>({
			.depth_texture = depth_texture,
		});
}

void rotate(flecs::world& world, se::Transform& transform, se::Mesh3d& mesh, se::Mesh3dInstance& uniform) {
	transform.rotation.y += 30.0 * world.delta_time();
	uniform.model = transform.matrix;
}

void camera_controll(flecs::iter& it, size_t, se::Input& input, se::Transform& transform, se::CameraController& controll) {
	const auto delta_time = it.world().delta_time();

	if (input.keys[se::Key::A].remain) {
		transform.translation.x -= controll.speed * delta_time;
	}
	else if (input.keys[se::Key::D].remain) {
		transform.translation.x += controll.speed * delta_time;
	}
	else if (input.keys[se::Key::W].remain) {
		transform.translation.z -= controll.speed * delta_time;
	}
	else if (input.keys[se::Key::S].remain) {
		transform.translation.z += controll.speed * delta_time;
	}
	else if (input.keys[se::Key::Q].remain) {
		transform.rotation.y += controll.speed * delta_time;
	}
	else if (input.keys[se::Key::E].remain) {
		transform.rotation.y -= controll.speed * delta_time;
	}
}

int main() {
	se::Application::create()
		.add_module<se::DefaultModules>()
		//.add_module<se::EditorModule>()
		//.add_module<se::DebugModule>()
		.add_system(se::Phases::OnStart, &default_init)
		//.add_system(se::Phases::Update, &rotate)
		.add_system(se::Phases::Update, &camera_controll)
		//.add_module<se::GameModule>()
		.add_script("assets/scripts/app.flecs")
		.add_script("assets/scripts/sandbox.flecs")
		.run();

}

