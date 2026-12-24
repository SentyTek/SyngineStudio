// ╒══════════════════ SceneControls.cpp ═╕
// │ Syngine Studio                       │
// │ Created 2026-08-21                   │
// ├──────────────────────────────────────┤
// │ Copyright (c) SentyTek 2025-2026     │
// │ Licensed under the MIT License       │
// ╰──────────────────────────────────────╯

#include "SceneControls.h"
#include <Syngine/Math/Math.hpp>
#include <SDL3/SDL_mouse.h>

Syngine::CameraComponent* EditorScene::editorCamera = nullptr;
EditorScene::EditorState  EditorScene::editorState;
float EditorScene::cameraSpeed = 3.0f; // Default camera speed

void EditorScene::_MoveCameraInDirection(
    const Syngine::Math::Vector3& direction, float speed) {
    Syngine::Math::Vector3 pos = editorCamera->GetPosition();
    Syngine::Math::Vector3 moveVec =
        Syngine::Math::Vector3(direction) * (speed * Syngine::Core::deltaTime);
    pos = pos + moveVec;

    editorCamera->SetPosition(pos);
}

void EditorScene::UpdateCamera(MovementBindings& movementBindings) {
    if (!Syngine::Core::viewportHovered) return;
    float realSpeed = cameraSpeed;
    float deltaTime = Syngine::Core::deltaTime;

    if (movementBindings.fast.isPressed()) realSpeed *= 2.0f;
    if (movementBindings.slow.isPressed()) realSpeed *= 0.5f;

    float                  yaw, pitch;
    Syngine::Math::Vector2 angles = editorCamera->GetAngles();
    yaw                           = angles.x();
    pitch                         = angles.y();

    if (movementBindings.forwards.isPressed()) {
        Syngine::Math::Vector3 forward(
            cosf(pitch) * sinf(yaw), sinf(pitch), cosf(pitch) * cosf(yaw));
        _MoveCameraInDirection(forward, realSpeed);
    }
    if (movementBindings.backwards.isPressed()) {
        Syngine::Math::Vector3 backward(
            -cosf(pitch) * sinf(yaw), -sinf(pitch), -cosf(pitch) * cosf(yaw));
        _MoveCameraInDirection(backward, realSpeed);
    }
    if (movementBindings.left.isPressed()) {
        Syngine::Math::Vector3 left(
            sinf(yaw - bx::kPiHalf), 0.0f, cosf(yaw - bx::kPiHalf));
        _MoveCameraInDirection(left, realSpeed);
    }
    if (movementBindings.right.isPressed()) {
        Syngine::Math::Vector3 right(
            -sinf(yaw - bx::kPiHalf), 0.0f, -cosf(yaw - bx::kPiHalf));
        _MoveCameraInDirection(right, realSpeed);
    }
    if (movementBindings.down.isPressed()) {
        Syngine::Math::Vector3 down(0.0f, -1.0f, 0.0f);
        _MoveCameraInDirection(down, realSpeed);
    }
    if (movementBindings.up.isPressed()) {
        Syngine::Math::Vector3 up(0.0f, 1.0f, 0.0f);
        _MoveCameraInDirection(up, realSpeed);
    }
}

void EditorScene::SetSimulate(bool simulate) {
    editorState.simulate = simulate;
}

void EditorScene::HandleMouseMovement(float x, float y) {
    if (!editorState.simulate && editorState.rmbHeld) {
        // Update camera angles based on mouse movement
        float deltaX = x * editorState.DEFAULT_SENSITIVITY;
        float deltaY = y * editorState.DEFAULT_SENSITIVITY;

        // Adjust camera angles
        Syngine::Math::Vector2 angles = editorCamera->GetAngles();
        float                  yaw    = angles.x();
        float                  pitch  = angles.y();
        yaw += deltaX;
        pitch -= deltaY;

        // Clamp pitch to avoid flipping
        if (pitch > editorState.DEFAULT_MAX_PITCH) {
            pitch = editorState.DEFAULT_MAX_PITCH;
        } else if (pitch < -editorState.DEFAULT_MAX_PITCH) {
            pitch = -editorState.DEFAULT_MAX_PITCH;
        }

        editorCamera->SetAngles(yaw, pitch);
        Syngine::Window::SetMousePosition(editorState.mousePos);
    }
}

void EditorScene::HandleMouseScroll(float x, float y) {
    const SDL_MouseButtonFlags buttons = SDL_GetMouseState(nullptr, nullptr);
    if (!editorState.simulate &&
        (Syngine::Core::viewportHovered ||
         (buttons & (SDL_BUTTON_LMASK | SDL_BUTTON_RMASK)))) {
        if (y > 0) {
            cameraSpeed += editorState.DEFAULT_EDITOR_SPEED_INCREMENT;
            if (cameraSpeed > editorState.DEFAULT_MAX_EDITOR_SPEED) {
                cameraSpeed = editorState.DEFAULT_MAX_EDITOR_SPEED;
            }
        } else if (y < 0) {
            cameraSpeed -= editorState.DEFAULT_EDITOR_SPEED_INCREMENT;
            if (cameraSpeed < 0.0f) {
                cameraSpeed = 0.0f;
            }
        }
    }
}

void EditorScene::HandleRMouseButtonDown() {
    if (!editorState.simulate) {
        editorState.rmbHeld  = true;
        editorState.mousePos = Syngine::Window::GetMousePosition();
        Syngine::Window::SetMouseCursorVisible(false);
        Syngine::Core::mouseCaptureOverride = true;
    }
};

void EditorScene::HandleRMouseButtonUp() {
    if (!editorState.simulate) {
        editorState.rmbHeld = false;
        if (Syngine::Core::viewportHovered) {
            Syngine::Window::SetMousePosition(editorState.mousePos);
        }

        Syngine::Window::SetMouseCursorVisible(true);
        Syngine::Core::mouseCaptureOverride = false;
    }
};

void EditorScene::MakeCamera() {
    auto* cam = new Syngine::CameraComponent(nullptr);
    cam->SetFarPlane(2000);
    editorCamera = cam;
}

void EditorScene::FocusSelectedObject(Syngine::GameObject& gameObject) {
    if (editorCamera &&
        gameObject.GetComponent<Syngine::TransformComponent>()) {
        editorCamera->SetPosition(
            gameObject.GetComponent<Syngine::TransformComponent>()
                ->GetPosition());
    }
}
