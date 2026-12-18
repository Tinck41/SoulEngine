#include "core/application.h"
#include "ecsModule/default_modules.h"
#include "ecsModule/assetModule/module.h"
#include "ecsModule/common.h"
#include "ecsModule/render_module/module.h"
#include "ecsModule/cubemap_module/components.h"

void default_init(flecs::iter& it, size_t) {
	using namespace se;

	auto world = it.stage();

	auto device = world.get_ref<RenderDevice>();
	auto assets_manager = world.get_ref<AssetStorage>();

	auto skybox = world.entity("skybox")
		.set<SkyboxCubemap>({
			.texture = assets_manager->load_cubemap(*device->gpu, "skybox", {
				"assets/skybox/right.jpg",
				"assets/skybox/left.jpg",
				"assets/skybox/top.jpg",
				"assets/skybox/bottom.jpg",
				"assets/skybox/front.jpg",
				"assets/skybox/back.jpg",
			}),
		});
}

int main() {
	se::Application::create()
		.add_module<se::DefaultModules>()
		//.add_module<se::EditorModule>()
		//.add_module<se::DebugModule>()
		.add_system(se::Phases::OnStart, &default_init)
		//.add_system(se::Phases::Update, &rotate)
		//.add_module<se::GameModule>()
		.add_script("assets/scripts/app.flecs")
		.add_script("assets/scripts/sandbox.flecs")
		.run();

}

