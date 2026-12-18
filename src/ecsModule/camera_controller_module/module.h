#pragma once

#include "flecs.h"

namespace se {
	// Scene camera controller like the Unity editor's:
	//   hold RMB    look around (mouse), fly with WASD, Q/E down/up, Shift faster,
	//               wheel changes the fly speed
	//   hold MMB    pan
	//   wheel       dolly forward/back (when RMB is not held)
	// Drives the camera's Transform::translation and Camera::look_at.
	struct CameraController {
		float speed       = 5.f;   // fly speed, units per second
		float boost       = 3.f;   // speed multiplier while Shift is held
		float sensitivity = 0.15f; // look, degrees per pixel
		float pan_speed   = 0.01f; // pan, units per pixel (scaled by speed / 5)
		float dolly_speed = 1.f;   // dolly, units per wheel step (scaled by speed / 5)

		// orientation, degrees: yaw 0 looks along -Z, positive yaw turns right; pitch up is positive.
		// Taken from the camera's current look direction the first time the controller runs.
		float yaw   = 0.f;
		float pitch = 0.f;

		bool initialized = false; // yaw/pitch taken from the camera
		bool looking     = false; // RMB held: relative mouse mode is on
	};

	struct CameraControllerModule {
		CameraControllerModule(flecs::world& world);
	};
}
