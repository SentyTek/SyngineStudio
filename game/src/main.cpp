// ╒═══════════════════════════ main.cpp ═╕
// │ Syngine Studio                       │
// │ Created 2026-08-21                   │
// ├──────────────────────────────────────┤
// │ Copyright (c) SentyTek 2025-2026     │
// │ Licensed under the MIT License       │
// ╰──────────────────────────────────────╯

#include <Syngine/Syngine.h>

#include "Editor.h"
#include "ProjectSelector.hpp"

#include <SDL3/SDL.h>
#include "imgui/imgui_internal.h"

#include <string>

using namespace Syngine;

namespace {
void FinishHistoryEdit() {
    if (!ImGui::GetCurrentContext()) return;
    auto& context = *ImGui::GetCurrentContext();
    if (context.ActiveId != 0 &&
        (context.ActiveId != context.InputTextState.ID ||
         (context.InputTextState.Flags & ImGuiInputTextFlags_NoUndoRedo)))
        ImGui::ClearActiveID();
}
} // namespace

int AppMain(int argc, char* argv[]) {
    bool skipCmake = false;
    for (int i = 1; i < argc; ++i) {
        if (std::string(argv[i]) == "--skip-build-at-start") {
            skipCmake = true;
            break;
        }
    }

    std::string           gameName = "Syngine Studio";
    Syngine::EngineConfig config   = { .gameName       = gameName,
                                       .windowWidth    = 1600,
                                       .windowHeight   = 900,
                                       .showWindowAuto = false,
                                       .usePhysics     = true };

    Syngine::RendererConfig rConfig = { .useShadows      = true,
                                        .shadowDist      = 500,
                                        .vsync           = true,
                                        .usePseudoCamera = false };

    Syngine::Logger::Info("Starting " + gameName, true);

    // Create game
    Syngine::Core engine(config);
    engine.Initialize(rConfig);

    Syngine::Debug::GizmoOverlay::SetMeshBundle("meshes/gizmos.spk");
    Syngine::ShaderManager::LoadShader(
        "shaders/assets_root.spk", "editor_gizmo", Syngine::VIEW_GIZMO);

    Syngine::DebugModes debugModes{ .Enabled           = true,
                                    .PhysWireframes    = true,
                                    .Gizmos            = true,
                                    .CSMBounds         = false,
                                    .DrawBoundingBoxes = false };
    engine.SetDebugMode(debugModes);

    EditorScene::MakeCamera();
    Renderer::SetActiveCamera(EditorScene::editorCamera);
    SynEditor::UI editorUi;
    bool          editorReady = false;
    const auto    cleanup     = [&]() {
        if (editorReady) editorUi.Shutdown();
        Syngine::Window::_SetRememberWindowSize(true);
        Syngine::GameObjectRegistry::Clear();
        ShaderManager::UnloadAllShaders();
    };
    SDL_Window* window      = Syngine::Window::_GetSDLWindow();
    const auto  windowError = [&](const char* action) {
        const std::string message = std::string(action) + ": " + SDL_GetError();
        Syngine::Logger::Fatal(message);
        return 1;
    };

    int editorWidth = 0, editorHeight = 0;
    Syngine::Window::_GetConfiguredWindowSize(editorWidth, editorHeight);
    Syngine::Window::_SetRememberWindowSize(false);

    const bool editorFullscreen =
        (SDL_GetWindowFlags(window) & SDL_WINDOW_FULLSCREEN) != 0;
    if (editorFullscreen &&
        (!SDL_SetWindowFullscreen(window, false) || !SDL_SyncWindow(window)))
        return windowError("Could not switch to the project selection window");

    const bool editorMaximized =
        (SDL_GetWindowFlags(window) & SDL_WINDOW_MAXIMIZED) != 0;
    if (editorMaximized &&
        (!SDL_RestoreWindow(window) || !SDL_SyncWindow(window)))
        return windowError("Could not restore the project selection window");

    if (!SDL_SetWindowSize(window, 800, 600)) {
        return windowError("Could not resize the project selection window");
    }

    // Wayland does not support window positioning how kind of them
    if (!SDL_SetWindowPosition(
            window, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED)) {
        if (SDL_strcmp(SDL_GetCurrentVideoDriver(), "wayland") != 0) {
            return windowError(
                "Could not position the project selection window");
        }
    }

    if (!SDL_SyncWindow(window)) {
        return windowError("Could not sync the project selection window");
    }

    SynEditor::ProjectSelector projects;
    if (!projects.Load()) {
        Syngine::Logger::Fatal("Could not load project configuration.");
        return 1;
    }

    engine.AddFrameCallback([&](int frameNum) {
        if (editorReady)
            editorUi.Draw(frameNum);
        else
            projects.Draw();
    });

    // Show project selection/creation window
    Syngine::Window::SetWindowVisible(true);
    while (engine.IsRunning()) {
        while (engine.IsRunning() && !projects.Ready()) {
            engine.HandleEvents();
            engine.Update();
            engine.Render();
        }

        // After creating/selecting a project
        if (!engine.IsRunning()) {
            cleanup();
            return 0;
        }

        Syngine::Window::SetWindowVisible(false);
        SynEditor::BackgroundActivities::g_loadingText =
            projects.CreatingProject() ? "Creating project" : "Starting";
        if (!SynEditor::BackgroundActivities::ShowStartupScreen()) {
            SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR,
                                     "Startup screen",
                                     "Could not show the startup screen. "
                                     "See the log for details.",
                                     Syngine::Window::_GetSDLWindow());
            cleanup();
            return 1;
        }

        if (projects.CreatingProject()) {
            SynEditor::BackgroundActivities::RenderStartupScreen();
            projects.FinishProjectCreation();
        }
        break;
    }

    if (!engine.IsRunning()) {
        cleanup();
        return 0;
    }

    const auto selectedProject = *projects.Selected();
    scl::path  ProjectDirectory(selectedProject.path.c_str());

    // Build and import assets if CMake is not skipped
    if (!skipCmake) {
        SynEditor::BackgroundActivities::g_loadingText =
            "Updating asset library";
        SynEditor::BackgroundActivities::RenderStartupScreen();
        SynEditor::BackgroundActivities::BuildAssets(ProjectDirectory.cstr());
        SynEditor::BackgroundActivities::g_assetProcess.Wait();
        if (SynEditor::BackgroundActivities::g_assetProcess.GetExitCode() !=
            0) {
            Syngine::Logger::Error(
                "Project asset import failed: " +
                SynEditor::BackgroundActivities::g_assetProcess.Output());
            SynEditor::BackgroundActivities::HideStartupScreen();
            SDL_ShowSimpleMessageBox(
                SDL_MESSAGEBOX_ERROR,
                "Asset import",
                "Project asset import failed. See the log for details.",
                Syngine::Window::_GetSDLWindow());
            cleanup();
            return 1;
        }
    }

    // Start editor
    SynEditor::BackgroundActivities::g_loadingText = "Importing assets";
    SynEditor::BackgroundActivities::RenderStartupScreen();
    Syngine::Debug::GizmoOverlay::Preload(
        SynEditor::TransformGizmo::GetAllGizmoMeshNames());
    editorUi.Setup(selectedProject.name,
                   ProjectDirectory,
                   projects,
                   selectedProject.lastScene);

    SynEditor::BackgroundActivities::g_loadingText = "Configuring editor UI";
    SynEditor::BackgroundActivities::RenderStartupScreen();
    scl::path imguiini("imgui.ini");
    editorUi.ConfigFileExists = imguiini.exists();

    EditorScene::MovementBindings movementBindings = {
        .forwards = InputAction("editor.movement.forwards",
                                "Move Forward",
                                "editor",
                                KeyBinding(Syngine::Scancode::W)),

        .backwards = InputAction("editor.movement.backwards",
                                 "Move Back",
                                 "editor",
                                 KeyBinding(Syngine::Scancode::S)),

        .left = InputAction("editor.movement.leftwards",
                            "Move Left",
                            "editor",
                            KeyBinding(Syngine::Scancode::A)),

        .right = InputAction("editor.movement.rightwards",
                             "Move Right",
                             "editor",
                             KeyBinding(Syngine::Scancode::D)),

        .up = InputAction("editor.movement.upwards",
                          "Move Up",
                          "editor",
                          KeyBinding(Syngine::Scancode::E)),

        .down = InputAction("editor.movement.downwards",
                            "Move Down",
                            "editor",
                            KeyBinding(Syngine::Scancode::Q)),

        .slow = InputAction("editor.movement.slow",
                            "Slow Movement",
                            "editor",
                            KeyBinding(Syngine::Scancode::LEFT_CONTROL)),

        // i want my control sprinting back
        .fast = InputAction("editor.movement.fast",
                            "Fast Movement",
                            "editor",
                            KeyBinding(Syngine::Scancode::LEFT_SHIFT))
    };

    InputAction::RegisterAction(
        "editor.rightMouseButtonHandling",
        "Editor Mouse",
        "editor",
        KeyBinding(MouseButton::RIGHT),
        { .onPressed  = EditorScene::HandleRMouseButtonDown,
          .onReleased = EditorScene::HandleRMouseButtonUp });

    InputAction::RegisterAction(
        "editor.undo",
        "Undo",
        "editor",
        KeyBinding(
            KeyShortcut(Syngine::Scancode::Z, Syngine::Keymod::LEFT_CONTROL)),
        { .onPressed = [&editorUi]() {
            FinishHistoryEdit();
            editorUi.CancelGizmoEdit();
            SynEditor::History::Undo();
        } });
    InputAction::RegisterAction(
        "editor.redo",
        "Redo",
        "editor",
        KeyBinding(KeyShortcut(Syngine::Scancode::Z,
                               Syngine::Keymod::LEFT_SHIFT +
                                   Syngine::Keymod::LEFT_CONTROL)),
        { .onPressed = [&editorUi]() {
            FinishHistoryEdit();
            editorUi.CancelGizmoEdit();
            SynEditor::History::Redo();
        } });
    InputAction::RegisterAction(
        "a",
        "a",
        "",
        Syngine::KeyBinding(Syngine::Scancode::K),
        { .onPressed = [&ProjectDirectory]() {
            // save material test
            MaterialManager::SaveMaterialToFile(
                MaterialManager::GetDefaultMaterialPBR(),
                std::string(ProjectDirectory.cstr()) +
                    "/default_pbr_material.mat");
            const auto gos = GameObjectRegistry::GetGameObjectsWithComponent(
                SYN_COMPONENT_MESH);
            const auto go               = gos.front();
            const auto meshComponent    = go->GetComponent<MeshComponent>();
            const auto materialInstance = meshComponent->GetMaterialInstance(0);
            const auto material         = materialInstance->GetMaterial();
            MaterialManager::SaveMaterialToFile(
                *GameObjectRegistry::GetGameObjectsWithComponent(
                     SYN_COMPONENT_MESH)
                     .front()
                     ->GetComponent<MeshComponent>()
                     ->GetMaterialInstance(0)
                     ->GetMaterial(),
                std::string(ProjectDirectory.cstr()) +
                    "/default_mesh_material.mat");
        } });

    InputAction::RegisterMouseMoveEvent(EditorScene::HandleMouseMovement);
    InputAction::RegisterScrollEvent(EditorScene::HandleMouseScroll);

    editorReady = true;

    // Set window
    SynEditor::BackgroundActivities::HideStartupScreen();
    const bool isWayland =
        SDL_strcmp(SDL_GetCurrentVideoDriver(), "wayland") == 0;

    if ((SDL_GetWindowFlags(window) & SDL_WINDOW_MAXIMIZED) != 0 &&
        !SDL_RestoreWindow(window)) {
        return windowError("Could not restore the editor window");
    }

    if (!SDL_SetWindowSize(window, editorWidth, editorHeight)) {
        return windowError("Could not resize the editor window");
    }

    if (!isWayland && !SDL_SetWindowPosition(window, 0, 24)) {
        return windowError("Could not position the editor window");
    }

    if (editorMaximized && !SDL_MaximizeWindow(window)) {
        return windowError("Could not maximize the editor window");
    }

    if (editorFullscreen && !SDL_SetWindowFullscreen(window, true)) {
        return windowError("Could not enter fullscreen for the editor window");
    }

    if (!SDL_SyncWindow(window)) {
        return windowError("Could not sync the editor window");
    }

    Syngine::Window::_SetRememberWindowSize(true);
    Syngine::Window::SetWindowVisible(true);
    Logger::Info("Starting event loop", true);

    // Main editor loop
    while (engine.IsRunning()) {
        Profiler::Reset();
        {
            SYN_PROFILE_SCOPE("MainLoop")
            engine.HandleEvents();
            engine.Update();
            EditorScene::UpdateCamera(movementBindings);
            engine.Render();
        }
    }

    // Cleanup must happen before the engine shuts down, since
    // the editor holds bgfx handles that aren't tied to Syngine's own resource
    // tracking
    const bool savedCloseTime = projects.RecordProjectClose();
    if (!savedCloseTime) {
        SDL_ShowSimpleMessageBox(
            SDL_MESSAGEBOX_ERROR,
            "Project configuration",
            "Could not save the project close time. See the log for details.",
            window);
    }
    cleanup();
    return savedCloseTime ? 0 : 1;
}
