// ╒═══════════════════════════ main.cpp ═╕
// │ Syngine Studio                       │
// │ Created 2026-08-21                   │
// ├──────────────────────────────────────┤
// │ Copyright (c) SentyTek 2025-2026     │
// │ Licensed under the MIT License       │
// ╰──────────────────────────────────────╯

#include <Syngine/Syngine.h>

#include "Editor.h"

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

    SynEditor::BackgroundActivities::ShowStartupScreen();

    SynEditor::BackgroundActivities::g_loadingText = "Loading default scene";
    SynEditor::BackgroundActivities::RenderStartupScreen();
    EditorScene::MakeCamera();
    DefaultScene defaultScene;
    defaultScene.Load();

    SynEditor::UI editorUi;

    scl::path ProjectDirectory;
#if BX_PLATFORM_OSX
    ProjectDirectory = scl::path::execdir()
                           .parentpath()
                           .parentpath()
                           .parentpath()
                           .parentpath()
                           .parentpath()
                           .parentpath();
#else
    ProjectDirectory =
        scl::path::execdir().parentpath().parentpath().parentpath();
#endif

    if (!skipCmake) {
        SynEditor::BackgroundActivities::g_loadingText =
            "Updating asset library";
        SynEditor::BackgroundActivities::RenderStartupScreen();
        SynEditor::BackgroundActivities::RunCmake(ProjectDirectory.cstr());
        SynEditor::BackgroundActivities::g_cmakeProcess.Wait();
    }

    SynEditor::BackgroundActivities::g_loadingText = "Importing assets";
    SynEditor::BackgroundActivities::RenderStartupScreen();
    Syngine::Debug::GizmoOverlay::Preload(
        SynEditor::TransformGizmo::GetAllGizmoMeshNames());
    editorUi.Setup("SyngineStudio", ProjectDirectory);
    // space illegal in project name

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

    InputAction::RegisterMouseMoveEvent(EditorScene::HandleMouseMovement);
    InputAction::RegisterScrollEvent(EditorScene::HandleMouseScroll);

    Renderer::SetActiveCamera(EditorScene::editorCamera);

    engine.AddFrameCallback(
        [&editorUi](int frameNum) { editorUi.Draw(frameNum); });

    SynEditor::BackgroundActivities::HideStartupScreen();
    Syngine::Window::SetWindowVisible(true);
    Logger::Info("Starting event loop", true);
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

    // Cleanup - must happen before the engine (and bgfx) shut down, since
    // these hold bgfx handles that aren't tied to syngine's own resource
    // tracking.
    editorUi.Shutdown();
    Syngine::GameObjectRegistry::Clear();
    ShaderManager::UnloadAllShaders();
    return 0;
}
