#pragma once

#include <miniscl.hpp>
#include <Syngine/Utils/UUID.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <initializer_list>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace SynEditor {

using MaterialValue = std::array<std::byte, 64>;

inline bool DecodeMaterialValue(const std::string& hex, MaterialValue& bytes) {
    if (hex.size() != bytes.size() * 2) return false;
    for (size_t i = 0; i < bytes.size(); ++i) {
        unsigned int byte   = 0;
        const char*  begin  = hex.data() + i * 2;
        const auto   result = std::from_chars(begin, begin + 2, byte, 16);
        if (result.ec != std::errc{} || result.ptr != begin + 2) return false;
        bytes[i] = static_cast<std::byte>(byte);
    }
    return true;
}

inline std::string EncodeMaterialValue(const MaterialValue& bytes) {
    constexpr char digits[] = "0123456789abcdef";
    std::string    encoded(bytes.size() * 2, '0');
    for (size_t i = 0; i < bytes.size(); ++i) {
        const auto byte    = std::to_integer<unsigned int>(bytes[i]);
        encoded[i * 2]     = digits[byte >> 4];
        encoded[i * 2 + 1] = digits[byte & 15];
    }
    return encoded;
}

struct MaterialInstanceAsset {
    struct Override {
        std::string   name;
        MaterialValue value;
    };

    std::string           master;
    std::vector<Override> overrides;

    const MaterialValue* Find(const std::string& name) const {
        const auto it = std::find_if(
            overrides.begin(), overrides.end(), [&](const Override& value) {
                return value.name == name;
            });
        return it == overrides.end() ? nullptr : &it->value;
    }

    void Reset(const std::string& name) {
        std::erase_if(overrides, [&](const Override& value) {
            return value.name == name;
        });
    }

    void Set(const std::string&   name,
             const MaterialValue& value,
             const MaterialValue& masterValue) {
        if (value == masterValue) {
            Reset(name);
            return;
        }
        auto it = std::find_if(
            overrides.begin(), overrides.end(), [&](const Override& entry) {
                return entry.name == name;
            });
        if (it == overrides.end())
            overrides.push_back({ name, value });
        else
            it->value = value;
    }

    bool Read(scl::xml::XmlDocument& doc) {
        const auto* version   = doc.find_attr("Version");
        const auto* reference = doc.find_attr("material");
        const auto  sections  = doc.find_children("Parameters");
        if (doc.tag() != "MaterialInstance" || !version ||
            version->data() != "1.0" || !reference || !reference->data() ||
            sections.size() != 1)
            return false;

        MaterialInstanceAsset result;
        result.master = reference->data().cstr();
        for (const auto* parameter :
             sections.front()->find_children("Parameter")) {
            const auto*   name  = parameter->find_attribute("name");
            const auto*   value = parameter->find_attribute("value");
            MaterialValue bytes{};
            if (!name || !name->data() || !value || !value->data() ||
                !DecodeMaterialValue(value->data().cstr(), bytes) ||
                result.Find(name->data().cstr()))
                return false;
            result.overrides.push_back({ name->data().cstr(), bytes });
        }
        *this = std::move(result);
        return true;
    }

    bool Write(scl::stream& output) const {
        scl::xml::XmlDocument doc;
        doc.set_tag("MaterialInstance");
        doc.add_attr(doc.new_attr("Version", "1.0"));
        doc.add_attr(doc.new_attr("material", master));
        auto* parameters = doc.new_elem("Parameters");
        for (const auto& entry : overrides) {
            auto* parameter = doc.new_elem("Parameter");
            parameter->add_attr(doc.new_attr("name", entry.name));
            parameter->add_attr(
                doc.new_attr("value", EncodeMaterialValue(entry.value)));
            parameters->add_child(parameter);
        }
        doc.add_child(parameters);
        return doc.print(output).code == scl::xml::OK;
    }
};

struct EditorMaterialLink {
    Syngine::UUID                   object;
    uint8_t                         submesh = 0;
    std::string                     instanceFile;
    std::filesystem::file_time_type instanceTime{};
    std::filesystem::file_time_type masterTime{};
    bool                            applied       = false;
    bool                            errorReported = false;
    std::string                     masterFile;
    bool                            objectResolved = false;
    Syngine::UUID                   runtimeObject;
};

inline bool ValidEditorMaterialLinkPath(const std::filesystem::path& path) {
    if (path.empty() || path.has_root_path() || path.extension() != ".matinst")
        return false;
    for (const auto& part : path) {
        if (part == "..") return false;
    }
    return true;
}

inline std::filesystem::path
EditorMaterialInstancePath(const std::filesystem::path& project,
                           const std::string&           filename) {
    const std::filesystem::path path(filename);
    return path.has_parent_path() ? project / path : project / "editor" / path;
}

inline scl::path EditorMaterialInstancePath(const scl::path&   project,
                                            const std::string& filename) {
    return EditorMaterialInstancePath(std::filesystem::path(project.cstr()),
                                      filename)
        .generic_string()
        .c_str();
}

inline void CollectProjectAssets(const std::filesystem::path&       project,
                                 std::initializer_list<const char*> extensions,
                                 std::vector<std::string>&          files,
                                 std::string&                       error,
                                 bool caseInsensitive = true) {
    namespace fs = std::filesystem;
    files.clear();
    error.clear();
    std::error_code ec;
    const auto      root = fs::absolute(project, ec).lexically_normal();
    if (ec) {
        error = "Cannot resolve project directory: " + ec.message();
        return;
    }
    fs::recursive_directory_iterator it(root, ec), end;
    while (!ec && it != end) {
        const auto relative = it->path().lexically_relative(root);
        if (it.depth() == 0 &&
            (relative == "engine" || relative == "build" ||
             relative == ".git") &&
            it->is_directory(ec)) {
            it.disable_recursion_pending();
        } else {
            std::string extension = it->path().extension().string();
            if (caseInsensitive)
                std::transform(extension.begin(),
                               extension.end(),
                               extension.begin(),
                               [](unsigned char ch) {
                                   return static_cast<char>(std::tolower(ch));
                               });
            if (std::any_of(
                    extensions.begin(),
                    extensions.end(),
                    [&](const char* item) { return extension == item; }) &&
                it->is_regular_file(ec)) {
                std::string name = relative.generic_string();
                if (!relative.has_parent_path()) name = "./" + name;
                files.push_back(std::move(name));
            }
        }
        if (!ec) it.increment(ec);
    }
    if (ec) error = "Cannot list all project assets: " + ec.message();
    std::sort(files.begin(), files.end());
}

inline void
WriteEditorMaterialLinks(scl::xml::XmlDocument&                 doc,
                         const std::vector<EditorMaterialLink>& links) {
    auto* overrides = doc.new_elem("objectOverrides");
    for (const auto& link : links) {
        auto* entry = doc.new_elem("override");
        entry->add_attr(doc.new_attr("object", link.object.ToString()));
        entry->add_attr(doc.new_attr("submesh", std::to_string(link.submesh)));
        entry->add_attr(doc.new_attr("file", link.instanceFile));
        overrides->add_child(entry);
    }
    doc.add_child(overrides);
}

inline bool ReadEditorMaterialLinks(scl::xml::XmlDocument&           doc,
                                    std::vector<EditorMaterialLink>& links) {
    const auto parseNumber = [](const std::string& text, unsigned int& number) {
        const auto result =
            std::from_chars(text.data(), text.data() + text.size(), number);
        return result.ec == std::errc{} &&
               result.ptr == text.data() + text.size();
    };
    std::vector<EditorMaterialLink> result;
    const auto                      readEntry = [&](const auto* object,
                                                    const auto* submesh,
                                                    const auto* file) {
        unsigned int index = 0;
        if (!object || !object->data() || !submesh || !submesh->data() ||
            !file || !file->data() ||
            !parseNumber(submesh->data().cstr(), index) || index >= UINT8_MAX)
            return false;
        const std::filesystem::path instanceFile(file->data().cstr());
        if (!ValidEditorMaterialLinkPath(instanceFile)) return false;
        Syngine::UUID id;
        try {
            id = Syngine::UUIDFromString(object->data().cstr());
        } catch (const std::invalid_argument&) {
            return false;
        }
        if (std::any_of(result.begin(), result.end(), [&](const auto& link) {
                return link.object == id && link.submesh == index;
            }))
            return false;
        result.push_back(
            { id, static_cast<uint8_t>(index), instanceFile.string() });
        return true;
    };
    const auto sections = doc.find_children("objectOverrides");
    if (sections.size() > 1) return false;
    if (!sections.empty()) {
        for (const auto* entry : sections.front()->children()) {
            if (entry->tag() != "override" ||
                !readEntry(entry->find_attribute("object"),
                           entry->find_attribute("submesh"),
                           entry->find_attribute("file")))
                return false;
        }
    }
    links = std::move(result);
    return true;
}

} // namespace SynEditor
