#include "module.h"

#include "components.h"
#include "ecsModule/common.h"
#include "spdlog/spdlog.h"

#include <cstddef>
#include <cstdint>

using namespace se;

namespace {
	SDL_WindowFlags to_sdl_flags(std::uint32_t flags) {
		SDL_WindowFlags result = 0;

		if (flags & Window::WindowFlags::Fullscreen) {
			result |= SDL_WINDOW_FULLSCREEN;
		}
		if (flags & Window::WindowFlags::Resizable) {
			result |= SDL_WINDOW_RESIZABLE;
		}

		return result;
	}
}

WindowModule::WindowModule(flecs::world& world) {
	world.module<WindowModule>();

	world.component<MainWindow>();
	world.component<FreshWindow>();

	// registered before Window: its flags member refers to this bitmask type
	world.component<Window::WindowFlags>()
		.bit("Fullscreen", Window::WindowFlags::Fullscreen)
		.bit("Resizable", Window::WindowFlags::Resizable);

	world.component<Window>()
		.member(&Window::width, "width")
		.member(&Window::height, "height")
		.member(world.id<Window::WindowFlags>(), "flags", 0, offsetof(Window, flags))
		.member(&Window::has_focus, "has_focus")
		.member(&Window::title, "title")
		.add(flecs::With, world.component<FreshWindow>());

	world.observer<Window>()
		.event(flecs::OnSet)
		.each([&](flecs::entity entity, Window& window) {
			if (!window.handle) {
				window.handle = SDL_CreateWindow(window.title.c_str(), window.width, window.height, to_sdl_flags(window.flags));
				window.window_id = SDL_GetWindowID(window.handle);

				return;
			}

			SDL_SetWindowTitle(window.handle, window.title.c_str());
			SDL_SetWindowSize(window.handle, window.width, window.height);
			SDL_SetWindowResizable(window.handle, window.flags & Window::WindowFlags::Resizable);
			SDL_SetWindowFullscreen(window.handle, window.flags & Window::WindowFlags::Fullscreen);
		});

	world.observer<MainWindow, Window>()
		.term_at(1).filter()
		.event(flecs::OnAdd)
		.each([&](flecs::entity entity, MainWindow, Window& window) {
			if (main_window) {
				spdlog::error("[WindowModule]: main window already exist, remove MainWindow from {}", entity.name().c_str());
				return;
			}

			main_window = window.handle;
		});

	world.system<MainWindow, Window>()
		.kind(Phases::OnStart)
		.each([&](MainWindow, Window& window) {
			main_window = window.handle;
		});
}
