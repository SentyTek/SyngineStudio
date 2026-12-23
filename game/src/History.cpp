// ╒════════════════════════ History.cpp ═╕
// │ Syngine Studio                       │
// │ Created 2026-11-27                   │
// ├──────────────────────────────────────┤
// │ Copyright (c) SentyTek 2025-2026     │
// │ Licensed under the MIT License       │
// ╰──────────────────────────────────────╯

#include "History.h"
#include "AssetWindow.hpp"

#include <SDL3/SDL.h>
#include <Syngine/Syngine.h>
#include <Syngine/GameObjects/ComponentRegistry.h>

#include <algorithm>
#include <charconv>
#include <utility>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>

namespace SynEditor {
using namespace Syngine;

std::vector<HistoryAction> History::m_Actions;
std::vector<HistoryAction> History::m_RedoActions;
uint64_t                   History::m_Revision = 0;

void History::MarkSceneChanged() {
    ++m_Revision;
    m_RedoActions.clear();
}

namespace {
bool AffectsScene(const HistoryAction& action) {
    if (action.type == HistoryActionType::AddAsset) return false;
    if (action.type != HistoryActionType::Group) return true;
    return std::any_of(
        action.actions.begin(), action.actions.end(), AffectsScene);
}

bool ContainsAsset(const HistoryAction& action) {
    if (action.type == HistoryActionType::AddAsset) return true;
    return action.type == HistoryActionType::Group &&
           std::any_of(
               action.actions.begin(), action.actions.end(), ContainsAsset);
}

GameObject* FindObject(const Syngine::UUID& id) {
    return const_cast<GameObject*>(GameObjectRegistry::GetGameObjectByID(id));
}

bool CaptureObjectTree(GameObject&                      object,
                       const Serializer::DataNode&      data,
                       std::vector<HistoryObjectState>& states) {
    if (FindObject(object.GetID()) != &object) {
        Logger::Error("Cannot record history for an unregistered GameObject");
        return false;
    }
    HistoryObjectState state;
    state.id = object.GetID();
    if (auto* parent = object.GetParent()) state.parentId = parent->GetID();
    state.data         = data;
    const auto* camera = object.GetComponent<CameraComponent>();
    state.activeCamera = camera && Renderer::GetActiveCamera() == camera;
    if (const auto* player = object.GetComponent<PlayerComponent>()) {
        if (const auto* playerCamera = player->GetCamera()) {
            auto* owner = playerCamera->GetOwner();
            if (!owner || FindObject(owner->GetID()) != owner) {
                Logger::Error("Cannot record an unregistered player camera");
                return false;
            }
            state.playerCameraOwnerId = owner->GetID();
        }
    }
    state.data["children"] = Serializer::DataNode{};
    states.push_back(std::move(state));
    size_t index = 0;
    for (auto* child : object.GetChildren()) {
        if (child && (!data.Has("children") || !data["children"].IsArray() ||
                      index >= data["children"].Size() ||
                      !CaptureObjectTree(
                          *child, data["children"].At(index++), states))) {
            Logger::Error("Cannot record GameObject hierarchy");
            return false;
        }
    }
    return true;
}

bool CaptureObject(GameObject&                      object,
                   std::vector<HistoryObjectState>& states) {
    const auto data = object.Serialize();
    return CaptureObjectTree(object, data, states);
}

bool RestoreObjects(const std::vector<HistoryObjectState>& states) {
    if (states.empty()) {
        Logger::Error("Cannot restore GameObject without a history snapshot");
        return false;
    }
    for (const auto& state : states) {
        if (state.data.Has("components") &&
            state.data["components"].IsObject()) {
            for (const auto& [key, data] : state.data["components"]) {
                ComponentTypeID type = 0;
                const auto      parsed =
                    std::from_chars(key.data(), key.data() + key.size(), type);
                if (parsed.ec != std::errc{} ||
                    parsed.ptr != key.data() + key.size() ||
                    !ComponentRegistry::IsRegistered(type)) {
                    Logger::Error(
                        "Cannot restore GameObject: unknown component " + key);
                    return false;
                }
            }
        }
        if (FindObject(state.id) &&
            !GameObjectRegistry::IsRemovalPending(state.id)) {
            Logger::Error("Cannot restore GameObject: runtime ID is in use");
            return false;
        }
        if (state.parentId != Syngine::UUID{}) {
            const bool parentRestored = std::any_of(
                states.begin(), states.end(), [&](const auto& parent) {
                    return parent.id == state.parentId;
                });
            if (!parentRestored &&
                (!FindObject(state.parentId) ||
                 GameObjectRegistry::IsRemovalPending(state.parentId))) {
                Logger::Error(
                    "Cannot restore GameObject: parent is unavailable");
                return false;
            }
        }
        if (state.playerCameraOwnerId != Syngine::UUID{}) {
            const auto savedOwner = std::find_if(
                states.begin(), states.end(), [&](const auto& item) {
                    return item.id == state.playerCameraOwnerId;
                });
            if (savedOwner != states.end()) {
                if (!savedOwner->data.Has("components") ||
                    !savedOwner->data["components"].Has(
                        std::to_string(SYN_COMPONENT_CAMERA))) {
                    Logger::Error("Cannot restore player: camera is missing");
                    return false;
                }
            } else {
                auto* owner = FindObject(state.playerCameraOwnerId);
                if (!owner ||
                    GameObjectRegistry::IsRemovalPending(
                        state.playerCameraOwnerId) ||
                    !owner->GetComponent<CameraComponent>()) {
                    Logger::Error("Cannot restore player: camera is missing");
                    return false;
                }
            }
        }
    }
    for (const auto& state : states) {
        if (FindObject(state.id)) {
            GameObjectRegistry::CancelRemoval(state.id);
        } else if (!GameObjectRegistry::Restore(state.data, state.id)) {
            return false;
        }
    }
    for (const auto& state : states) {
        if (state.parentId != Syngine::UUID{})
            FindObject(state.id)->SetParent(FindObject(state.parentId));
        if (state.playerCameraOwnerId != Syngine::UUID{}) {
            auto* cameraOwner = FindObject(state.playerCameraOwnerId);
            auto* player =
                FindObject(state.id)->GetComponent<PlayerComponent>();
            if (!cameraOwner || !player ||
                !player->SetCamera(
                    cameraOwner->GetComponent<CameraComponent>())) {
                Logger::Error("Cannot restore player camera reference");
                return false;
            }
        }
        if (state.activeCamera)
            Renderer::SetActiveCamera(
                FindObject(state.id)->GetComponent<CameraComponent>());
    }
    return true;
}

bool ReadComponentType(const Serializer::DataNode& data,
                       ComponentTypeID&            type) {
    const char* key = data.Has("componentType") ? "componentType" : "type";
    if (!data.Has(key)) {
        Logger::Error("History component snapshot has no type");
        return false;
    }
    const auto& value = data[key];
    if (value.GetType() == Serializer::DataNode::Type::UnsignedInteger) {
        type = value.As<ComponentTypeID>();
        return true;
    }
    if (value.GetType() == Serializer::DataNode::Type::Integer &&
        value.As<int>() >= 0) {
        type = static_cast<ComponentTypeID>(value.As<int>());
        return true;
    }
    Logger::Error("History component snapshot has an invalid type");
    return false;
}

Serializer::DataNode CaptureComponent(IComponent&     component,
                                      ComponentTypeID type) {
    auto data             = component.Serialize();
    data["componentType"] = type;
    data["enabled"]       = component.IsEnabled();
    return data;
}

bool CaptureComponentRelations(HistoryAction&  action,
                               GameObject&     object,
                               ComponentTypeID type) {
    action.activeCamera =
        type == SYN_COMPONENT_CAMERA &&
        Renderer::GetActiveCamera() == object.GetComponent<CameraComponent>();
    if (type == SYN_COMPONENT_PLAYER) {
        auto* player = object.GetComponent<PlayerComponent>();
        if (player && player->GetCamera()) {
            auto* owner = player->GetCamera()->GetOwner();
            if (!owner || FindObject(owner->GetID()) != owner) {
                Logger::Error("Cannot record an unregistered player camera");
                return false;
            }
            action.playerCameraOwnerId = owner->GetID();
        } else {
            action.playerCameraOwnerId = Syngine::UUID{};
        }
    }
    if (type != SYN_COMPONENT_TRANSFORM) return true;
    action.componentParentId = Syngine::UUID{};
    action.componentChildIds.clear();
    if (auto* parent = object.GetParent())
        action.componentParentId = parent->GetID();
    for (auto* child : object.GetChildren())
        if (child) action.componentChildIds.push_back(child->GetID());
    return true;
}

bool RestoreComponentRelations(const HistoryAction& action,
                               GameObject&          object,
                               ComponentTypeID      type) {
    if (type == SYN_COMPONENT_TRANSFORM) {
        if (action.componentParentId != Syngine::UUID{} &&
            (!FindObject(action.componentParentId) ||
             GameObjectRegistry::IsRemovalPending(action.componentParentId))) {
            Logger::Error("Cannot restore transform: parent is unavailable");
            return false;
        }
        for (const auto& id : action.componentChildIds) {
            if (!FindObject(id) || GameObjectRegistry::IsRemovalPending(id)) {
                Logger::Error("Cannot restore transform: child is unavailable");
                return false;
            }
        }
    } else if (type == SYN_COMPONENT_PLAYER &&
               action.playerCameraOwnerId != Syngine::UUID{}) {
        auto* cameraOwner = FindObject(action.playerCameraOwnerId);
        if (!cameraOwner ||
            GameObjectRegistry::IsRemovalPending(action.playerCameraOwnerId) ||
            !cameraOwner->GetComponent<CameraComponent>()) {
            Logger::Error("Cannot restore player: camera is missing");
            return false;
        }
    }
    if (!object.RestoreComponent(type, action.data)) return false;
    if (type == SYN_COMPONENT_TRANSFORM) {
        if (action.componentParentId != Syngine::UUID{})
            object.SetParent(FindObject(action.componentParentId));
        for (const auto& id : action.componentChildIds)
            FindObject(id)->SetParent(&object);
    } else if (type == SYN_COMPONENT_CAMERA && action.activeCamera) {
        Renderer::SetActiveCamera(object.GetComponent<CameraComponent>());
    } else if (type == SYN_COMPONENT_PLAYER &&
               action.playerCameraOwnerId != Syngine::UUID{}) {
        auto* camera = FindObject(action.playerCameraOwnerId)
                           ->GetComponent<CameraComponent>();
        return object.GetComponent<PlayerComponent>()->SetCamera(camera);
    }
    return true;
}
} // namespace

bool History::_Apply(HistoryAction& action, bool undo) {
    switch (action.type) {
    case HistoryActionType::AddAsset: {
        namespace fs = std::filesystem;
        const fs::path  path(action.assetPath);
        std::error_code ec;
        if (undo) {
            const auto status = fs::symlink_status(path, ec);
            if (ec || (action.assetDirectory ? !fs::is_directory(status)
                                             : !fs::is_regular_file(status))) {
                Logger::Error("Cannot undo asset creation; item is missing or "
                              "has changed type: " +
                              action.assetPath);
                return false;
            }
            if (!action.assetDirectory) {
                std::ifstream input(path, std::ios::binary);
                if (!input) {
                    Logger::Error("Cannot read asset for undo: " +
                                  action.assetPath);
                    return false;
                }
                std::vector<char> contents(
                    (std::istreambuf_iterator<char>(input)),
                    std::istreambuf_iterator<char>());
                if (input.bad()) {
                    Logger::Error("Cannot read asset for undo: " +
                                  action.assetPath);
                    return false;
                }
                action.assetContents = std::move(contents);
            }
            if (!fs::remove(path, ec) || ec) {
                Logger::Error(
                    "Cannot undo asset creation: " + action.assetPath +
                    (ec ? ": " + ec.message() : ""));
                return false;
            }
            return true;
        }
        if (action.assetDirectory) {
            if (!fs::create_directory(path, ec) || ec) {
                Logger::Error(
                    "Cannot redo asset creation: " + action.assetPath +
                    (ec ? ": " + ec.message() : " already exists"));
                return false;
            }
            return true;
        }
        scl::stream file;
        if (!file.open(scl::path(action.assetPath), scl::OpenMode::RWTRUNC)) {
            Logger::Error("Cannot redo asset creation: " + action.assetPath);
            return false;
        }
        if (!file.write(action.assetContents.data(),
                        action.assetContents.size())) {
            Logger::Error("Cannot redo asset creation: " + action.assetPath);
            return false;
        }
        file.flush();
        file.close();
        return true;
    }
    case HistoryActionType::Group: {
        size_t     applied = 0;
        const auto index   = [&](size_t i) {
            return undo ? action.actions.size() - 1 - i : i;
        };
        for (; applied < action.actions.size(); ++applied) {
            if (!_Apply(action.actions[index(applied)], undo)) {
                while (applied > 0) {
                    --applied;
                    if (!_Apply(action.actions[index(applied)], !undo))
                        Logger::Error(
                            "Cannot roll back component history group");
                }
                return false;
            }
        }
        return true;
    }
    case HistoryActionType::AddObject:
    case HistoryActionType::RemoveObject: {
        const bool remove =
            (action.type == HistoryActionType::AddObject) == undo;
        if (!remove) return RestoreObjects(action.objects);
        auto* object = FindObject(action.objectId);
        if (!object) {
            Logger::Error(
                "Cannot remove history GameObject: object is missing");
            return false;
        }
        std::vector<HistoryObjectState> states;
        if (!CaptureObject(*object, states)) return false;
        action.objects = std::move(states);
        GameObjectRegistry::RemoveGameObject(object);
        return true;
    }
    case HistoryActionType::UpdateObject: {
        auto* object = FindObject(action.objectId);
        if (!object || GameObjectRegistry::IsRemovalPending(action.objectId) ||
            !action.data.Has("name") || !action.data.Has("tags") ||
            action.data["name"].GetType() !=
                Serializer::DataNode::Type::String ||
            !action.data["tags"].IsArray()) {
            Logger::Error(
                "Cannot update history GameObject: invalid target or data");
            return false;
        }
        for (size_t i = 0; i < action.data["tags"].Size(); ++i) {
            if (action.data["tags"].At(i).GetType() !=
                Serializer::DataNode::Type::String) {
                Logger::Error("Cannot update history GameObject: invalid tag");
                return false;
            }
        }
        Serializer::DataNode current;
        current["name"]  = object->name;
        current["tags"]  = object->tags;
        const auto& data = action.data;
        object->name     = data["name"].As<std::string>();
        object->tags     = data["tags"].As<std::vector<std::string>>();
        action.data      = current;
        return true;
    }
    case HistoryActionType::UpdateParent: {
        auto* object = FindObject(action.objectId);
        auto* parent = action.parentId == Syngine::UUID{}
                           ? nullptr
                           : FindObject(action.parentId);
        if (!object || GameObjectRegistry::IsRemovalPending(action.objectId) ||
            !object->GetComponent<TransformComponent>() ||
            GameObjectRegistry::IsComponentRemovalPending(
                object, SYN_COMPONENT_TRANSFORM) ||
            (action.parentId != Syngine::UUID{} &&
             (!parent ||
              GameObjectRegistry::IsRemovalPending(action.parentId) ||
              !parent->GetComponent<TransformComponent>() ||
              GameObjectRegistry::IsComponentRemovalPending(
                  parent, SYN_COMPONENT_TRANSFORM))) ||
            !object->CanBeParentedTo(parent)) {
            Logger::Error("Cannot restore GameObject parent: target is "
                          "unavailable or invalid");
            return false;
        }
        auto* previous = object->GetParent();
        if (previous &&
            (FindObject(previous->GetID()) != previous ||
             GameObjectRegistry::IsRemovalPending(previous->GetID()) ||
             GameObjectRegistry::IsComponentRemovalPending(
                 previous, SYN_COMPONENT_TRANSFORM))) {
            Logger::Error("Cannot record unavailable GameObject parent");
            return false;
        }
        const auto previousId = previous ? previous->GetID() : Syngine::UUID{};
        object->SetParent(parent);
        if (object->GetParent() != parent) {
            Logger::Error("Cannot restore GameObject parent");
            return false;
        }
        action.parentId = previousId;
        return true;
    }
    case HistoryActionType::AddComponent:
    case HistoryActionType::RemoveComponent:
    case HistoryActionType::UpdateComponent: {
        auto*           object = FindObject(action.objectId);
        ComponentTypeID type;
        if (!object || GameObjectRegistry::IsRemovalPending(action.objectId) ||
            !ReadComponentType(action.data, type)) {
            Logger::Error(
                "Cannot apply component history: invalid target or data");
            return false;
        }
        if (action.type == HistoryActionType::UpdateComponent) {
            auto* component = object->GetComponent(type);
            if (!component) {
                Logger::Error(
                    "Cannot update history component: component is missing");
                return false;
            }
            auto current = CaptureComponent(*component);
            if (!component->Deserialize(action.data)) {
                Logger::Error("Component does not support history updates");
                return false;
            }
            if (action.data.Has("enabled") &&
                component->IsEnabled() != action.data["enabled"].As<bool>())
                component->SetEnabled(action.data["enabled"].As<bool>());
            action.data = current;
            return true;
        }
        const bool remove =
            (action.type == HistoryActionType::AddComponent) == undo;
        if (!remove) return RestoreComponentRelations(action, *object, type);
        auto* component = object->GetComponent(type);
        if (!component) {
            Logger::Error(
                "Cannot remove history component: component is missing");
            return false;
        }
        action.data = CaptureComponent(*component);
        if (!CaptureComponentRelations(action, *object, type)) return false;
        return object->RemoveComponent(type);
    }
    }
    Logger::Error("Unknown history action");
    return false;
}

void History::Undo() {
    if (m_Actions.empty()) return;
    HistoryAction action = m_Actions.back();
    if (!_Apply(action, true)) return;
    const bool affectsScene  = AffectsScene(action);
    const bool containsAsset = ContainsAsset(action);
    m_RedoActions.push_back(std::move(action));
    m_Actions.pop_back();
    if (affectsScene) ++m_Revision;
    if (containsAsset) AssetWindow::RebuildTree();
}

void History::Redo() {
    if (m_RedoActions.empty()) return;
    HistoryAction action = m_RedoActions.back();
    if (!_Apply(action, false)) return;
    const bool affectsScene  = AffectsScene(action);
    const bool containsAsset = ContainsAsset(action);
    m_Actions.push_back(std::move(action));
    m_RedoActions.pop_back();
    if (affectsScene) ++m_Revision;
    if (containsAsset) AssetWindow::RebuildTree();
}

bool History::_Prepare(HistoryAction& action) {
    if (action.type == HistoryActionType::Group) {
        for (auto& item : action.actions)
            if (!_Prepare(item)) return false;
    }
    if (action.type == HistoryActionType::AddObject ||
        action.type == HistoryActionType::RemoveObject) {
        auto* object = FindObject(action.objectId);
        if (!object || !CaptureObject(*object, action.objects)) {
            Logger::Error("Cannot record object history");
            return false;
        }
    }
    if (action.type == HistoryActionType::UpdateParent) {
        auto* object = FindObject(action.objectId);
        if (!object || GameObjectRegistry::IsRemovalPending(action.objectId) ||
            !object->GetComponent<TransformComponent>() ||
            GameObjectRegistry::IsComponentRemovalPending(
                object, SYN_COMPONENT_TRANSFORM)) {
            Logger::Error("Cannot record GameObject parent history");
            return false;
        }
        auto* parent = object->GetParent();
        if (parent && (FindObject(parent->GetID()) != parent ||
                       GameObjectRegistry::IsRemovalPending(parent->GetID()) ||
                       GameObjectRegistry::IsComponentRemovalPending(
                           parent, SYN_COMPONENT_TRANSFORM))) {
            Logger::Error("Cannot record unavailable GameObject parent");
            return false;
        }
        action.parentId = parent ? parent->GetID() : Syngine::UUID{};
    }
    if (action.type == HistoryActionType::AddComponent ||
        action.type == HistoryActionType::RemoveComponent) {
        auto*           object = FindObject(action.objectId);
        ComponentTypeID type;
        if (!object || !ReadComponentType(action.data, type) ||
            !object->GetComponent(type)) {
            Logger::Error("Cannot record component history");
            return false;
        }
        if (!CaptureComponentRelations(action, *object, type)) return false;
    }
    return true;
}

bool History::AddAction(const HistoryAction& action) {
    HistoryAction saved = action;
    if (!_Prepare(saved)) return false;
    m_Actions.push_back(std::move(saved));
    m_RedoActions.clear();
    if (AffectsScene(action)) ++m_Revision;
    if (m_Actions.size() > SYNINT_MAX_HISTORY)
        m_Actions.erase(m_Actions.begin());
    return true;
}

bool History::RecordAssetCreation(
    const std::vector<std::pair<std::string, bool>>& paths) {
    if (paths.empty()) {
        Logger::Error("Cannot record asset creation without paths");
        return false;
    }
    HistoryAction group{};
    group.type = HistoryActionType::Group;
    for (const auto& [path, directory] : paths) {
        HistoryAction item{};
        item.type           = HistoryActionType::AddAsset;
        item.assetPath      = path;
        item.assetDirectory = directory;
        group.actions.push_back(std::move(item));
    }
    return AddAction(group);
}

void History::AddActions(std::vector<HistoryAction> actions) {
    if (actions.empty()) return;
    if (actions.size() == 1) {
        AddAction(actions.front());
        return;
    }
    HistoryAction group{};
    group.type    = HistoryActionType::Group;
    group.actions = std::move(actions);
    AddAction(group);
}

Serializer::DataNode History::CaptureComponent(IComponent& component) {
    return ::SynEditor::CaptureComponent(component,
                                         component.GetComponentType());
}

bool History::EqualState(const Serializer::DataNode& a,
                         const Serializer::DataNode& b) {
    using Type = Serializer::DataNode::Type;
    if (a.GetType() != b.GetType()) return false;
    switch (a.GetType()) {
    case Type::Null: return true;
    case Type::Integer: return a.As<int>() == b.As<int>();
    case Type::UnsignedInteger: return a.As<uint64_t>() == b.As<uint64_t>();
    case Type::Float: return a.As<float>() == b.As<float>();
    case Type::Boolean: return a.As<bool>() == b.As<bool>();
    case Type::String: return a.As<std::string>() == b.As<std::string>();
    case Type::Array:
        if (a.Size() != b.Size()) return false;
        for (size_t i = 0; i < a.Size(); ++i)
            if (!EqualState(a.At(i), b.At(i))) return false;
        return true;
    case Type::Object: {
        size_t count = 0;
        for (const auto& [key, value] : a) {
            if (!b.Has(key) || !EqualState(value, b[key])) return false;
            ++count;
        }
        for (const auto& entry : b) {
            if (count == 0) return false;
            --count;
        }
        return count == 0;
    }
    }
    return false;
}

void History::Clear() {
    m_Actions.clear();
    m_RedoActions.clear();
    ++m_Revision;
}

} // namespace SynEditor
