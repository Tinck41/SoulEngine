#include "module.h"

#include "ecsModule/cameraModule/module.h"
#include "ecsModule/common.h"
#include "ecsModule/inputModule/module.h"
#include "ecsModule/transformModule/module.h"
#include "ecsModule/windowModule/components.h"
#include "ecsModule/windowModule/module.h"

#include "SDL3/SDL.h"
#include "glm.hpp"

#include <algorithm>
#include <cmath>

using namespace se;

namespace {
	constexpr float MAX_PITCH = 89.f; // looking straight up or down makes lookAt degenerate

	glm::vec3 direction_from(float yaw_degrees, float pitch_degrees) {
		const auto yaw   = glm::radians(yaw_degrees);
		const auto pitch = glm::radians(pitch_degrees);

		return {
			std::sin(yaw) * std::cos(pitch),
			std::sin(pitch),
			-std::cos(yaw) * std::cos(pitch),
		};
	}

	bool held(Input& input, Key key) {
		return input.keys[key].remain;
	}
}

CameraControllerModule::CameraControllerModule(flecs::world& world) {
	world.module<CameraControllerModule>();

	world.import<TransformModule>();
	world.import<WindowModule>();
	world.import<CameraModule>();
	world.import<InputModule>();

	// ---- Components ----

	world.component<CameraController>()
		.member(&CameraController::speed, "speed")
		.member(&CameraController::boost, "boost")
		.member(&CameraController::sensitivity, "sensitivity")
		.member(&CameraController::pan_speed, "pan_speed")
		.member(&CameraController::dolly_speed, "dolly_speed")
		.member(&CameraController::yaw, "yaw")
		.member(&CameraController::pitch, "pitch")
		.add(flecs::With, world.component<Camera>());

	// ---- Observers ----

	// The controller goes away while looking: give the cursor back.
	world.observer<const CameraController, const Window>()
		.with<RenderTarget>("$target")
		.term_at(1).src("$target")
		.event(flecs::OnRemove)
		.each([](const CameraController& controller, const Window& window) {
			if (controller.looking && window.handle) {
				SDL_SetWindowRelativeMouseMode(window.handle, false);
			}
		});

	// ---- Phases::Update ----

	// Runs before CalcTransform: the camera moves and turns in the same frame.
	world.system<CameraController, Transform, Camera, const Window, Input>()
		.with<RenderTarget>("$target")
		.term_at(3).src("$target")
		.term_at(4).src<Input>()
		.kind(Phases::Update)
		.each([](flecs::iter& it, size_t, CameraController& controller, Transform& transform, Camera& camera, const Window& window, Input& input) {
			auto& mouse = input.mouse;

			if (!controller.initialized) {
				const auto direction = camera.look_at - transform.translation;

				// keep the defaults when look_at gives no direction
				if (glm::length(direction) > 1e-5f) {
					const auto d = glm::normalize(direction);

					controller.yaw   = glm::degrees(std::atan2(d.x, -d.z));
					controller.pitch = glm::degrees(std::asin(std::clamp(d.y, -1.f, 1.f)));
				}

				controller.initialized = true;
			}

			// input from other windows is not ours
			const bool active = window.has_focus;

			// RMB: look + fly; relative mode hides the cursor and keeps the deltas coming at the window edge
			const bool look = active && mouse.right.remain;

			if (look != controller.looking && window.handle) {
				SDL_SetWindowRelativeMouseMode(window.handle, look);
				controller.looking = look;
			}

			const auto delta_time = it.delta_time();
			const auto scale      = controller.speed / 5.f; // pan and dolly follow the fly speed

			if (look) {
				controller.yaw  += mouse.delta.x * controller.sensitivity;
				controller.pitch = std::clamp(controller.pitch - mouse.delta.y * controller.sensitivity, -MAX_PITCH, MAX_PITCH);

				// wheel while flying changes the speed, as in Unity
				if (mouse.wheel.y != 0.f) {
					controller.speed = std::clamp(controller.speed * (1.f + 0.1f * mouse.wheel.y), 0.01f, 1000.f);
				}
			}

			const auto forward = direction_from(controller.yaw, controller.pitch);
			const auto right   = glm::normalize(glm::cross(forward, glm::vec3(0.f, 1.f, 0.f)));
			const auto up      = glm::cross(right, forward);

			if (look) {
				glm::vec3 move{ 0.f };

				if (held(input, Key::W)) move += forward;
				if (held(input, Key::S)) move -= forward;
				if (held(input, Key::D)) move += right;
				if (held(input, Key::A)) move -= right;
				if (held(input, Key::E)) move += glm::vec3(0.f, 1.f, 0.f);
				if (held(input, Key::Q)) move -= glm::vec3(0.f, 1.f, 0.f);

				if (glm::length(move) > 0.f) {
					const auto boost = held(input, Key::LShift) || held(input, Key::RShift) ? controller.boost : 1.f;

					transform.translation += glm::normalize(move) * controller.speed * boost * delta_time;
				}
			}
			else if (active && mouse.middle.remain) {
				// pan: the scene follows the cursor
				transform.translation += (-right * mouse.delta.x + up * mouse.delta.y) * controller.pan_speed * scale;
			}
			else if (active && mouse.wheel.y != 0.f) {
				transform.translation += forward * mouse.wheel.y * controller.dolly_speed * scale;
			}

			camera.look_at = transform.translation + forward;
		});
}
