// ╒═══════════════ BuildPreparation.hpp ═╕
// │ Syngine Studio                       │
// │ Created 2026-12-22                   │
// ├──────────────────────────────────────┤
// │ Copyright (c) SentyTek 2025-2026     │
// │ Licensed under the MIT License       │
// ╰──────────────────────────────────────╯

#pragma once

#include "MaterialInstanceAsset.hpp"

#include <miniscl.hpp>

#include <SDL3/SDL_filesystem.h>

#include <exception>
#include <filesystem>
#include <limits>
#include <map>
#include <stdexcept>
#include <string>
#include <vector>

namespace SynEditor {

class BuildPreparation {
    struct SceneFile {
        scl::path   path;
        scl::path   backup;
        std::string contents;
        bool        backupCreated  = false;
        bool        replaced       = false;
        bool        writeCompleted = false;
    };
    struct GeneratedFile {
        scl::path   source;
        scl::path   destination;
        std::string contents;
        bool        serialized     = false;
        bool        created        = false;
        bool        writeCompleted = false;
    };

    scl::path                            m_backupRoot;
    std::vector<SceneFile>               m_scenes;
    std::map<std::string, GeneratedFile> m_generated;
    bool                                 m_createdSystemDirectory = false;
    scl::path                            m_systemDirectory;

    static std::string Text(const scl::path& path) {
        return path.cstr() ? path.cstr() : "";
    }

    static scl::path RelativeInside(const scl::path& path,
                                    const scl::path& root) {
        const std::string full   = Text(path);
        std::string       prefix = Text(root);
        if (!prefix.empty() && prefix.back() != '/') prefix += '/';
        if (prefix.empty() || full.size() <= prefix.size() ||
            full.compare(0, prefix.size(), prefix) != 0)
            return {};
        return full.substr(prefix.size()).c_str();
    }

    static bool IsInside(const scl::path& path, const scl::path& root) {
        return static_cast<bool>(RelativeInside(path, root));
    }

    static bool HasExtension(const scl::path& path, const char* extension) {
        const std::string name = Text(path.filename());
        const auto        dot  = name.find_last_of('.');
        return dot != std::string::npos && dot != 0 &&
               name.substr(dot) == extension;
    }

    static void MakeDirectories(const scl::path& path) {
        if (path.isdirectory()) return;
#ifdef _WIN32
        // SCL's recursive mkdir does not preserve Unix or UNC roots.
        if (path.len() > 2 && path.cstr()[1] == ':' && path.cstr()[2] == '/') {
            if (!scl::path::mkdir(path) && !path.isdirectory())
                throw std::runtime_error("Cannot create build directory: " +
                                         Text(path));
        } else
#endif
            if (!SDL_CreateDirectory(path.cstr())) {
            throw std::runtime_error("Cannot create build directory: " +
                                     Text(path) + ": " + SDL_GetError());
        }
        if (!path.isdirectory()) {
            throw std::runtime_error("Cannot create build directory: " +
                                     Text(path));
        }
    }

    struct DirectoryEntries {
        std::vector<std::string> names;
        std::exception_ptr       error;
    };

    static SDL_EnumerationResult SDLCALL
    CollectEntry(void* userdata, const char*, const char* name) noexcept {
        auto& entries = *static_cast<DirectoryEntries*>(userdata);
        try {
            entries.names.emplace_back(name);
        } catch (...) {
            entries.error = std::current_exception();
            return SDL_ENUM_FAILURE;
        }
        return SDL_ENUM_CONTINUE;
    }

    static SDL_EnumerationResult SDLCALL FindEntry(void* userdata,
                                                   const char*,
                                                   const char*) {
        *static_cast<bool*>(userdata) = true;
        return SDL_ENUM_SUCCESS;
    }

    static void RemovePath(const scl::path& path) {
        if (!SDL_RemovePath(path.cstr()))
            throw std::runtime_error("Cannot remove build path: " + Text(path) +
                                     ": " + SDL_GetError());
    }

    static void RemoveIfEmpty(const scl::path& directory) {
        if (!directory.exists()) return;
        bool hasEntries = false;
        if (!SDL_EnumerateDirectory(directory.cstr(), FindEntry, &hasEntries))
            throw std::runtime_error("Cannot enumerate build directory: " +
                                     Text(directory) + ": " + SDL_GetError());
        if (!hasEntries) RemovePath(directory);
    }

    static void CollectScenes(const scl::path&        directory,
                              std::vector<scl::path>& scenes) {
        DirectoryEntries entries;
        if (!SDL_EnumerateDirectory(directory.cstr(), CollectEntry, &entries)) {
            if (entries.error) std::rethrow_exception(entries.error);
            throw std::runtime_error("Cannot enumerate asset directory: " +
                                     Text(directory) + ": " + SDL_GetError());
        }
        for (const auto& name : entries.names) {
            const scl::path entry = directory / name.c_str();
            SDL_PathInfo    info;
            if (!SDL_GetPathInfo(entry.cstr(), &info))
                throw std::runtime_error("Cannot inspect asset path: " +
                                         Text(entry) + ": " + SDL_GetError());
            if (info.type == SDL_PATHTYPE_DIRECTORY)
                CollectScenes(entry, scenes);
            else if (info.type == SDL_PATHTYPE_FILE &&
                     HasExtension(entry, ".scene"))
                scenes.push_back(entry);
        }
    }

    static std::string Serialize(scl::xml::XmlDocument& document) {
        scl::stream output;
        if (document.print(output).code != scl::xml::OK)
            throw std::runtime_error("Cannot serialize build XML.");
        return std::string(static_cast<const char*>(output.data()),
                           static_cast<size_t>(output.tell()));
    }

    static std::string Read(const scl::path& path) {
        SDL_PathInfo info;
        if (!SDL_GetPathInfo(path.cstr(), &info) ||
            info.type != SDL_PATHTYPE_FILE ||
            info.size > std::numeric_limits<size_t>::max() ||
            info.size > std::numeric_limits<long long>::max())
            throw std::runtime_error("Cannot read build file: " + Text(path));
        scl::stream input;
        if (!input.open(path, scl::OpenMode::READ, true))
            throw std::runtime_error("Cannot read build file: " + Text(path));
        std::string data(static_cast<size_t>(info.size), '\0');
        if (input.read(data.data(), data.size()) !=
            static_cast<long long>(data.size()))
            throw std::runtime_error("Cannot read build file: " + Text(path));
        return data;
    }

    static void Write(const scl::path&   path,
                      const std::string& data,
                      bool*              created = nullptr) {
        scl::stream output;
        const bool  opened =
            created ? output.openMode(path, "wbx")
                    : output.open(path, scl::OpenMode::RWTRUNC, true);
        if (!opened)
            throw std::runtime_error("Cannot write build file: " + Text(path));
        if (created) *created = true;
        if (!output.write(data.data(), data.size()))
            throw std::runtime_error("Cannot write build file: " + Text(path));
        output.flush();
        output.close();
        if (Read(path) != data)
            throw std::runtime_error("Cannot write build file: " + Text(path));
    }

    void AddGenerated(const scl::path& source,
                      const scl::path& system,
                      std::string      contents   = {},
                      bool             serialized = false) {
        const std::string name = Text(source.filename());
        std::string       key  = name;
#ifdef _WIN32
        std::transform(
            key.begin(), key.end(), key.begin(), [](unsigned char c) {
                return static_cast<char>(std::tolower(c));
            });
#endif
        auto [it, inserted] =
            m_generated.emplace(key,
                                GeneratedFile{ source,
                                               system / source.filename(),
                                               std::move(contents),
                                               serialized });
        if (!inserted && it->second.source != source)
            throw std::runtime_error("Conflicting material filenames: " + name);
    }

    static void SetAttribute(scl::xml::XmlDocument& doc,
                             scl::xml::XmlElem&     element,
                             const char*            name,
                             const std::string&     value) {
        if (auto* attribute = element.find_attribute(name))
            attribute->set_data(value);
        else
            element.add_attr(doc.new_attr(name, value));
    }

    static void TransformComponent(scl::xml::XmlDocument& doc,
                                   scl::xml::XmlElem&     component,
                                   const scl::path&       project,
                                   const scl::path&       assets) {
        for (const auto& names : { std::pair{ "path", "bundle" },
                                   std::pair{ "texturePath", "bundlePath" } }) {
            auto* path = component.find_attribute(names.first);
            if (!path || !path->data()) continue;
            auto*           bundle = component.find_attribute(names.second);
            auto*           source = component.find_attribute("source");
            const scl::path input(path->data().cstr());
            const bool      fileSource = source && source->data() == "file";
            if (bundle && bundle->data() && !fileSource) continue;
            const scl::path disk = project / input;
            if (!IsInside(disk, assets))
                throw std::runtime_error(
                    "Asset is outside the project assets directory: " +
                    Text(disk));
            const std::string relative   = Text(RelativeInside(disk, assets));
            const auto        firstSlash = relative.find('/');
            if (firstSlash == std::string::npos)
                throw std::runtime_error(
                    "Asset is not in a packaged directory: " + Text(disk));
            const std::string category    = relative.substr(0, firstSlash);
            const auto        secondSlash = relative.find('/', firstSlash + 1);
            const std::string bundleName =
                secondSlash == std::string::npos
                    ? category
                    : relative.substr(firstSlash + 1,
                                      secondSlash - firstSlash - 1);
            const std::string member = relative.substr(
                secondSlash == std::string::npos ? firstSlash + 1
                                                 : secondSlash + 1);
            path->set_data(member);
            SetAttribute(doc,
                         component,
                         names.second,
                         category + "/" + bundleName + ".spk");
            if (fileSource) source->set_data("bundle");
        }
    }

    static void TransformObjects(scl::xml::XmlDocument& doc,
                                 scl::xml::XmlElem&     element,
                                 const scl::path&       project,
                                 const scl::path&       assets) {
        if (element.tag() == "Component")
            TransformComponent(doc, element, project, assets);
        for (auto* child : element.children())
            TransformObjects(doc, *child, project, assets);
    }

  public:
    void Prepare(const std::string& projectPath) {
        if (m_backupRoot)
            throw std::runtime_error("A project build is already prepared.");
        m_scenes.clear();
        m_generated.clear();
        const scl::path project = projectPath.c_str();
        const scl::path assets  = project / "assets";
        if (!IsInside(assets, project))
            throw std::runtime_error(
                "Asset directory is outside the project: " + Text(assets));
        const scl::path system     = assets / "system";
        const scl::path backupRoot = project / "editor" / "tmp";
        if (system.exists() &&
            (!system.isdirectory() || !IsInside(system, assets)))
            throw std::runtime_error("Invalid system asset directory: " +
                                     Text(system));
        if (backupRoot.exists())
            throw std::runtime_error("Previous build backups need recovery: " +
                                     Text(backupRoot));

        std::vector<scl::path> scenes;
        CollectScenes(assets, scenes);
        for (const auto& entry : scenes) {
            scl::xml::XmlDocument doc;
            if (!doc.load_file(entry.cstr()) || doc.tag() != "Scene")
                throw std::runtime_error("Cannot read scene: " + Text(entry));
            TransformObjects(doc, doc, project, assets);
            for (auto* section : doc.find_children("objectOverrides")) {
                for (auto* overrideElem : section->find_children("override")) {
                    auto* file = overrideElem->find_attribute("file");
                    if (!file || !file->data())
                        throw std::runtime_error(
                            "Material override has no file: " + Text(entry));
                    const scl::path reference(file->data().cstr());
                    if (!ValidEditorMaterialLinkPath(reference.cstr()))
                        throw std::runtime_error(
                            "Invalid material instance path: " +
                            Text(reference));
                    const scl::path instancePath =
                        EditorMaterialInstancePath(project, Text(reference));
                    if (!IsInside(instancePath, project))
                        throw std::runtime_error(
                            "Material instance is outside the project: " +
                            Text(instancePath));
                    scl::xml::XmlDocument instanceDoc;
                    MaterialInstanceAsset instance;
                    if (!instanceDoc.load_file(instancePath.cstr()) ||
                        !instance.Read(instanceDoc))
                        throw std::runtime_error(
                            "Cannot read material instance: " +
                            Text(instancePath));
                    const scl::path masterPath =
                        instancePath.parentpath() / instance.master.c_str();
                    if (!IsInside(masterPath, project) ||
                        !HasExtension(masterPath, ".mat"))
                        throw std::runtime_error("Invalid master material: " +
                                                 Text(masterPath));
                    scl::xml::XmlDocument masterDoc;
                    if (!masterDoc.load_file(masterPath.cstr()) ||
                        masterDoc.tag() != "Material")
                        throw std::runtime_error(
                            "Cannot read master material: " + Text(masterPath));
                    instanceDoc.find_attr("material")
                        ->set_data(masterPath.filename());
                    AddGenerated(masterPath, system, Read(masterPath), true);
                    AddGenerated(
                        instancePath, system, Serialize(instanceDoc), true);
                    file->set_data(instancePath.filename());
                    SetAttribute(
                        doc, *overrideElem, "bundle", "system/system.spk");
                }
            }
            m_scenes.push_back({ entry,
                                 backupRoot / RelativeInside(entry, assets),
                                 Serialize(doc) });
        }

        for (const auto& [name, file] : m_generated) {
            if (file.destination.exists())
                throw std::runtime_error(
                    "Build material would overwrite an existing asset: " +
                    Text(file.destination));
        }
        MakeDirectories(backupRoot.parentpath());
        std::error_code ec;
        if (!std::filesystem::create_directory(backupRoot.cstr(), ec)) {
            if (ec)
                throw std::runtime_error(
                    "Cannot create build backup directory: " +
                    Text(backupRoot) + ": " + ec.message());
            throw std::runtime_error("Previous build backups need recovery: " +
                                     Text(backupRoot));
        }
        m_backupRoot      = backupRoot;
        m_systemDirectory = system;
        try {
            for (auto& scene : m_scenes) {
                MakeDirectories(scene.backup.parentpath());
                Write(scene.backup, Read(scene.path), &scene.backupCreated);
            }
            if (!m_generated.empty() && !system.exists()) {
                m_createdSystemDirectory =
                    std::filesystem::create_directory(system.cstr(), ec);
                if (ec)
                    throw std::runtime_error(
                        "Cannot create system asset directory: " +
                        Text(system) + ": " + ec.message());
                if (!m_createdSystemDirectory &&
                    (!system.isdirectory() || !IsInside(system, assets)))
                    throw std::runtime_error(
                        "Invalid system asset directory: " + Text(system));
            }
            for (auto& [name, file] : m_generated) {
                Write(file.destination,
                      file.serialized ? file.contents : Read(file.source),
                      &file.created);
                file.writeCompleted = true;
            }
            for (auto& scene : m_scenes) {
                scene.replaced = true;
                Write(scene.path, scene.contents);
                scene.writeCompleted = true;
            }
        } catch (...) {
            Restore();
            throw;
        }
    }

    void Restore() {
        if (!m_backupRoot) return;
        for (auto& scene : m_scenes) {
            if (scene.replaced && scene.writeCompleted) {
                if (!scene.path.exists() || Read(scene.path) != scene.contents)
                    throw std::runtime_error("Scene changed during the build; "
                                             "original is preserved at " +
                                             Text(scene.backup));
            }
        }
        for (const auto& [name, file] : m_generated) {
            if (file.created && file.writeCompleted &&
                (!file.destination.exists() ||
                 Read(file.destination) != file.contents))
                throw std::runtime_error(
                    "Generated build asset changed during the build: " +
                    Text(file.destination));
        }
        for (auto& scene : m_scenes) {
            if (scene.replaced) {
                Write(scene.path, Read(scene.backup));
                scene.replaced = false;
            }
        }
        for (auto& [name, file] : m_generated) {
            if (file.created) {
                RemovePath(file.destination);
                file.created = false;
            }
        }
        if (m_createdSystemDirectory) {
            RemovePath(m_systemDirectory);
            m_createdSystemDirectory = false;
        }
        for (auto& scene : m_scenes) {
            if (scene.backupCreated) {
                RemovePath(scene.backup);
                scene.backupCreated = false;
            }
        }
        for (const auto& scene : m_scenes) {
            auto dir = scene.backup.parentpath();
            while (dir != m_backupRoot && IsInside(dir, m_backupRoot)) {
                RemoveIfEmpty(dir);
                dir = dir.parentpath();
            }
        }
        RemovePath(m_backupRoot);
        m_backupRoot.clear();
        m_scenes.clear();
        m_generated.clear();
        m_createdSystemDirectory = false;
    }
};

} // namespace SynEditor
