// ╒══════════════════════════ History.h ═╕
// │ Syngine Studio                       │
// │ Created 2026-11-24                   │
// ├──────────────────────────────────────┤
// │ Copyright (c) SentyTek 2025-2026     │
// │ Licensed under the MIT License       │
// ╰──────────────────────────────────────╯

#pragma once

#include <Syngine/Utils/Serializer.h>
#include <Syngine/Utils/UUID.h>

#include <vector>
#include <string>
#include <utility>

namespace Syngine {
class IComponent;
}

#define SYNINT_MAX_HISTORY 20

namespace SynEditor {

enum class HistoryActionType {
    AddObject,
    RemoveObject,
    UpdateObject, // updating like the name or tags of an object
    UpdateParent,
    AddComponent,
    RemoveComponent,
    UpdateComponent, // updating the various properties of an object. uses an
                     // update-in-place approach replacing all the values each
                     // time an update occurs
    Group,
    AddAsset
};

struct HistoryObjectState {
    Syngine::UUID                 id;
    Syngine::UUID                 parentId;
    Syngine::Serializer::DataNode data;
    bool                          activeCamera = false;
    Syngine::UUID                 playerCameraOwnerId;
};

struct HistoryAction {
    HistoryActionType type;
    Syngine::UUID     objectId;
    // Component actions use the component's Serialize() node, including
    // "type" and "enabled". Update actions contain the previous state.
    Syngine::Serializer::DataNode   data;
    std::vector<HistoryObjectState> objects;
    Syngine::UUID                   componentParentId;
    std::vector<Syngine::UUID>      componentChildIds;
    bool                            activeCamera = false;
    Syngine::UUID                   playerCameraOwnerId;
    std::vector<HistoryAction>      actions;
    Syngine::UUID     parentId; // Previous parent for UpdateParent.
    std::string       assetPath;
    std::vector<char> assetContents;
    bool              assetDirectory = false;
};

class History {
    static std::vector<HistoryAction> m_Actions;
    static std::vector<HistoryAction> m_RedoActions;

    static bool     _Apply(HistoryAction& action, bool undo);
    static bool     _Prepare(HistoryAction& action);
    static uint64_t m_Revision;

  public:
    // Changes whenever the scene is edited, undone or redone. The history is
    // capped, so its size can't be used to detect unsaved changes.
    static uint64_t GetRevision() { return m_Revision; }
    static void     MarkSceneChanged();
    static void     Undo();
    static void     Redo();
    static bool     AddAction(const HistoryAction& action);
    static void     AddActions(std::vector<HistoryAction> actions);
    static bool
    RecordAssetCreation(const std::vector<std::pair<std::string, bool>>& paths);
    static Syngine::Serializer::DataNode
                CaptureComponent(Syngine::IComponent& component);
    static bool EqualState(const Syngine::Serializer::DataNode& a,
                           const Syngine::Serializer::DataNode& b);
    static void Clear();
};

} // namespace SynEditor
