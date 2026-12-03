#include "Zamin/Scene/WorldPartition.h"
#include "Zamin/Core/JsonParse.h"
#include "Zamin/Scene/Entity.h"
#include "Zamin/Scene/Scene.h"
#include "Zamin/Scene/SceneSerializer.h"
#include "Zamin/Utils/FileSystem.h"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <cmath>
#include <format>
#include <functional>
#include <set>

namespace Zamin {
    namespace {
        using json = nlohmann::json;
        bool Root(Scene& scene, Entity e) { return e && !scene.GetParent(e); }
        void Subtree(Scene& scene, Entity e, std::vector<Entity>& out)
        {
            out.push_back(e);
            for (auto child : scene.GetChildren(e)) Subtree(scene, child, out);
        }
    }

    glm::ivec3 WorldPartition::CoordinateOf(const WorldManifest& manifest, uint32_t axisMask, const glm::dvec3& position)
    {
        glm::ivec3 c(0);
        for (int axis = 0; axis < 3; ++axis)
            if (axisMask & (1u << axis))
            {
                const double v = std::floor((position[axis] - manifest.Origin[axis]) / manifest.CellSize[axis]);
                c[axis] = int(std::clamp(v, -1000000.0, 1000000.0));
            }
        return c;
    }

    bool WorldPartition::StaysInAnchor(Entity root)
    {
        return root.HasComponent<CameraComponent>() || root.HasComponent<DirectionalLightComponent>() || root.HasComponent<StreamingSourceComponent>() ||
               root.HasComponent<UICanvasComponent>() || root.HasComponent<AudioListenerComponent>() || root.HasComponent<SubSceneComponent>() ||
               root.HasComponent<TiledTerrainComponent>();
    }

    bool WorldPartition::Create(const std::filesystem::path& worldFile, const std::string& name, const glm::dvec3& origin, const glm::dvec3& cellSize,
                                uint32_t axisMask, std::string& error)
    {
        std::error_code ec;
        if (std::filesystem::exists(worldFile, ec))
        {
            error = "The world definition exists already";
            return false;
        }
        WorldManifest manifest;
        manifest.Name = name.empty() ? "World" : name;
        manifest.Origin = origin;
        manifest.CellSize = cellSize;
        WorldStreaming::Policy policy;
        policy.AxisMask = axisMask;
        double size = 0; // the largest cell side on the streamed axes
        for (int axis = 0; axis < 3; ++axis)
            if (axisMask & (1u << axis)) size = std::max(size, cellSize[axis]);
        policy.LoadRadius = size;
        policy.UnloadRadius = size * 1.5;
        policy.PersistCellState = true;
        policy.MeasuredBudgets = true;
        policy.ViewDirectionWeight = 1;
        std::filesystem::create_directories(worldFile.parent_path(), ec);
        return WorldStreaming::SaveDefinition(worldFile, manifest, policy, error);
    }

    bool WorldPartition::SetPolicy(const WorldStreaming::Policy& policy, std::string& error)
    {
        if (!m_Open)
        {
            error = "No world is open";
            return false;
        }
        if (!WorldStreaming::SaveDefinition(m_File, m_Manifest, policy, error)) return false;
        m_Policy = policy;
        return true;
    }
    bool WorldPartition::Open(const std::filesystem::path& assets, const std::filesystem::path& worldFile, std::string& error)
    {
        WorldManifest manifest;
        WorldStreaming::Policy policy;
        if (!WorldStreaming::LoadDefinition(worldFile, manifest, policy, error)) return false;
        Close();
        m_Assets = assets;
        m_File = worldFile;
        m_Manifest = std::move(manifest);
        m_Policy = std::move(policy);
        m_Cells.assign(m_Manifest.Cells.size(), {});
        m_Open = true;
        return true;
    }

    void WorldPartition::Close()
    {
        m_Open = false;
        m_Cells.clear();
        m_Members.clear();
        m_Manifest = {};
        m_ManifestDirty = false;
    }

    std::filesystem::path WorldPartition::FileOf(size_t index) const { return WorldManifest::ResolveScene(m_Assets, m_Manifest.Cells[index]); }
    glm::dvec3 WorldPartition::Offset(size_t index) const { return m_Manifest.Bounds(m_Manifest.Cells[index]).first; }

    std::vector<WorldPartition::CellState> WorldPartition::GetCells() const
    {
        std::vector<CellState> out;
        for (size_t i = 0; i < m_Manifest.Cells.size(); ++i)
        {
            const auto& source = m_Manifest.Cells[i];
            CellState state{ source.ID, source.Coordinate, source.Layer, source.ScenePath, m_Cells[i].Loaded, m_Cells[i].Dirty, m_Cells[i].Roots.size(), 0, m_Cells[i].Error };
            std::error_code ec;
            if (auto file = FileOf(i); !file.empty())
                if (auto size = std::filesystem::file_size(file, ec); !ec) state.FileBytes = size;
            out.push_back(std::move(state));
        }
        return out;
    }

    // Members that are gone, or no longer roots, leave the cell (their subtree goes with them / they are anchor now).
    void WorldPartition::Prune(Scene& scene, size_t index)
    {
        auto& cell = m_Cells[index];
        std::erase_if(cell.Roots, [&](UUID id) {
            const Entity e = scene.GetEntityByUUID(id);
            if (Root(scene, e)) return false;
            m_Members.erase(uint64_t(id));
            return true;
        });
    }

    bool WorldPartition::Serialize(Scene& scene, size_t index, std::string& out, std::string& error) const
    {
        std::vector<Entity> entities;
        for (auto id : m_Cells[index].Roots)
            if (Entity e = scene.GetEntityByUUID(id); Root(scene, e)) Subtree(scene, e, entities);
        try
        {
            auto doc = ParseJson<json>(SceneSerializer::SerializeEntities(scene, entities, true));
            doc.erase("ZaminEntities");
            doc.erase("Kind");
            const auto& source = m_Manifest.Cells[index];
            doc["Scene"] = std::format("Cell {},{},{}", source.Coordinate.x, source.Coordinate.y, source.Coordinate.z);
            if (!doc.contains("Entities")) doc["Entities"] = json::array();
            const auto offset = Offset(index);
            for (auto& entity : doc["Entities"])
                if ((!entity.contains("Parent") || entity["Parent"] == 0) && entity.contains("Transform") && entity["Transform"].contains("Translation"))
                {
                    auto& value = entity["Transform"]["Translation"];
                    for (int axis = 0; axis < 3; ++axis) value[axis] = value.at(axis).get<double>() - offset[axis];
                }
            out = doc.dump(1);
            return true;
        }
        catch (const std::exception& e)
        {
            error = e.what();
            return false;
        }
    }

    bool WorldPartition::Write(Scene& scene, size_t index, std::string& error)
    {
        std::string text;
        if (!Serialize(scene, index, text, error)) return false;
        const auto file = FileOf(index);
        std::error_code ec;
        if (file.empty() || !FileSystem::IsSubPathOnDisk(file.parent_path(), m_Assets, true))
        {
            if (!file.empty()) std::filesystem::create_directories(file.parent_path(), ec);
            if (file.empty() || !FileSystem::IsSubPathOnDisk(file.parent_path(), m_Assets, true))
            {
                error = "Unsafe cell scene path: " + m_Manifest.Cells[index].ScenePath;
                return false;
            }
        }
        if (!FileSystem::WriteTextFileAtomic(file, text))
        {
            error = "Cannot write " + m_Manifest.Cells[index].ScenePath;
            return false;
        }
        m_Cells[index].Baseline = std::move(text);
        m_Cells[index].Dirty = false;
        return true;
    }

    bool WorldPartition::LoadCell(Scene& scene, UUID id, std::string& error)
    {
        error.clear();
        size_t index = SIZE_MAX;
        for (size_t i = 0; i < m_Manifest.Cells.size(); ++i)
            if (m_Manifest.Cells[i].ID == id) index = i;
        if (index == SIZE_MAX)
        {
            error = "Unknown world cell";
            return false;
        }
        auto& cell = m_Cells[index];
        if (cell.Loaded) return true;
        const auto file = FileOf(index);
        std::error_code ec;
        auto staged = CreateRef<Scene>();
        if (!file.empty() && std::filesystem::exists(file, ec))
        {
            if (!FileSystem::IsSubPathOnDisk(file, m_Assets, false))
            {
                error = "Unsafe cell scene path: " + m_Manifest.Cells[index].ScenePath;
                return false;
            }
            SceneSerializer serializer(staged);
            if (!serializer.DeserializeFromString(FileSystem::ReadTextFile(file)))
            {
                error = m_Manifest.Cells[index].ScenePath + ": " + serializer.GetLastError();
                cell.Error = error;
                return false;
            }
        }
        else if (file.empty())
        {
            error = "Unsafe cell scene path: " + m_Manifest.Cells[index].ScenePath;
            return false;
        }
        const auto offset = glm::vec3(Offset(index));
        std::vector<UUID> roots;
        for (auto e : staged->GetEntitiesInOrder())
            if (!staged->GetParent(e))
            {
                e.GetTransform().Translation += offset;
                roots.push_back(e.GetUUID());
            }
        scene.ImportStagedCell(*staged, error);
        if (!error.empty())
        {
            cell.Error = error;
            return false;
        }
        cell.Loaded = true;
        cell.Error.clear();
        cell.Roots = std::move(roots);
        for (auto r : cell.Roots) m_Members[uint64_t(r)] = index;
        std::string baseline;
        if (Serialize(scene, index, baseline, error)) cell.Baseline = std::move(baseline);
        cell.Dirty = false;
        error.clear();
        return true;
    }

    bool WorldPartition::UnloadCell(Scene& scene, UUID id, std::string& error, bool save)
    {
        error.clear();
        for (size_t i = 0; i < m_Manifest.Cells.size(); ++i)
        {
            if (m_Manifest.Cells[i].ID != id) continue;
            auto& cell = m_Cells[i];
            if (!cell.Loaded) return true;
            Prune(scene, i);
            if (save)
            {
                std::string text;
                if (!Serialize(scene, i, text, error)) return false;
                if (text != cell.Baseline && !Write(scene, i, error)) return false;
            }
            for (auto it = cell.Roots.rbegin(); it != cell.Roots.rend(); ++it)
            {
                m_Members.erase(uint64_t(*it));
                if (Entity e = scene.GetEntityByUUID(*it)) scene.DestroyEntity(e);
            }
            cell = {};
            return true;
        }
        error = "Unknown world cell";
        return false;
    }

    size_t WorldPartition::LoadAll(Scene& scene, std::string& error)
    {
        size_t count = 0;
        for (const auto& source : std::vector<WorldCell>(m_Manifest.Cells))
        {
            std::string e;
            if (LoadCell(scene, source.ID, e)) ++count;
            else if (error.empty()) error = e;
        }
        return count;
    }

    size_t WorldPartition::UnloadAll(Scene& scene, std::string& error)
    {
        size_t count = 0;
        for (size_t i = 0; i < m_Manifest.Cells.size(); ++i)
            if (m_Cells[i].Loaded)
            {
                std::string e;
                if (UnloadCell(scene, m_Manifest.Cells[i].ID, e)) ++count;
                else if (error.empty()) error = e;
            }
        return count;
    }

    size_t WorldPartition::LoadAround(Scene& scene, const glm::dvec3& point, double radius, std::string& error)
    {
        size_t loaded = 0;
        const auto cells = m_Manifest.Cells;
        for (size_t i = 0; i < cells.size(); ++i)
        {
            const auto [min, max] = m_Manifest.Bounds(cells[i]);
            double distance = 0;
            for (int axis = 0; axis < 3; ++axis)
                if (m_Policy.AxisMask & (1u << axis))
                {
                    const double delta = std::max({ min[axis] - point[axis], 0.0, point[axis] - max[axis] });
                    distance += delta * delta;
                }
            std::string e;
            const bool ok = std::sqrt(distance) <= radius ? LoadCell(scene, cells[i].ID, e) : UnloadCell(scene, cells[i].ID, e);
            if (!ok && error.empty()) error = e;
            loaded += m_Cells[i].Loaded;
        }
        return loaded;
    }

    size_t WorldPartition::FindOrCreate(const glm::ivec3& coordinate, const std::string& layer, std::string& error)
    {
        for (size_t i = 0; i < m_Manifest.Cells.size(); ++i)
            if (m_Manifest.Cells[i].Coordinate == coordinate && m_Manifest.Cells[i].Layer == layer) return i;
        if (m_Manifest.Cells.size() >= WorldManifest::MaxCells)
        {
            error = "World cell limit reached";
            return SIZE_MAX;
        }
        // Next to the other cells' files (Scenes/Cells by default), named by the coordinate.
        std::filesystem::path folder = "Scenes/Cells";
        if (!m_Manifest.Cells.empty()) folder = std::filesystem::path(m_Manifest.Cells.front().ScenePath).parent_path();
        std::set<std::string> taken;
        uint64_t next = 1;
        for (const auto& c : m_Manifest.Cells)
        {
            taken.insert(std::filesystem::path(c.ScenePath).lexically_normal().generic_string());
            next = std::max(next, uint64_t(c.ID) + 1);
        }
        std::string name = (m_Policy.AxisMask == 3) ? std::format("Cell_{}_{}", coordinate.x, coordinate.y)
                           : (m_Policy.AxisMask == 5) ? std::format("Cell_{}_{}", coordinate.x, coordinate.z)
                                                      : std::format("Cell_{}_{}_{}", coordinate.x, coordinate.y, coordinate.z);
        if (layer != "main") name += "_" + layer;
        std::string path = (folder / (name + ".zscene")).generic_string();
        for (int n = 2; taken.contains(path); ++n) path = (folder / std::format("{}_{}.zscene", name, n)).generic_string();
        WorldCell cell;
        cell.ID = UUID(next);
        cell.Coordinate = coordinate;
        cell.Layer = layer;
        cell.ScenePath = path;
        m_Manifest.Cells.push_back(cell);
        std::string invalid;
        if (!m_Manifest.Validate(invalid))
        {
            m_Manifest.Cells.pop_back();
            error = invalid;
            return SIZE_MAX;
        }
        m_Cells.push_back({});
        m_Cells.back().Loaded = true; // a new cell is born loaded (and empty); Save writes it
        m_Cells.back().Dirty = true;
        m_ManifestDirty = true;
        return m_Manifest.Cells.size() - 1;
    }

    size_t WorldPartition::Assign(Scene& scene, const std::vector<UUID>& roots, std::string& error)
    {
        size_t moved = 0;
        const std::string layer = m_Policy.Layers.empty() ? std::string("main") : m_Policy.Layers.front();
        for (auto id : roots)
        {
            Entity e = scene.GetEntityByUUID(id);
            if (!Root(scene, e) || m_Members.contains(uint64_t(id))) continue;
            const auto coordinate = CoordinateOf(m_Manifest, m_Policy.AxisMask, glm::dvec3(e.GetTransform().Translation));
            const size_t index = FindOrCreate(coordinate, layer, error);
            if (index == SIZE_MAX) break;
            if (!m_Cells[index].Loaded && !LoadCell(scene, m_Manifest.Cells[index].ID, error)) break;
            m_Cells[index].Roots.push_back(id);
            m_Cells[index].Dirty = true;
            m_Members[uint64_t(id)] = index;
            ++moved;
        }
        return moved;
    }

    size_t WorldPartition::AssignAll(Scene& scene, std::string& error)
    {
        std::vector<UUID> roots;
        for (auto e : scene.GetRootEntities())
            if (!StaysInAnchor(e) && !m_Members.contains(uint64_t(e.GetUUID()))) roots.push_back(e.GetUUID());
        return Assign(scene, roots, error);
    }

    void WorldPartition::Refresh(Scene& scene)
    {
        for (size_t i = 0; i < m_Cells.size(); ++i)
        {
            if (!m_Cells[i].Loaded) continue;
            Prune(scene, i);
            std::string text, error;
            if (Serialize(scene, i, text, error)) m_Cells[i].Dirty = text != m_Cells[i].Baseline;
        }
    }

    bool WorldPartition::HasChanges(Scene& scene)
    {
        Refresh(scene);
        if (m_ManifestDirty) return true;
        for (const auto& c : m_Cells)
            if (c.Dirty) return true;
        return false;
    }

    bool WorldPartition::Save(Scene& scene, std::string& error, size_t* written)
    {
        error.clear();
        size_t count = 0;
        // Members standing in another cell now move there (that cell is loaded first: nothing vanishes).
        for (size_t i = 0; i < m_Cells.size(); ++i)
        {
            if (!m_Cells[i].Loaded) continue;
            Prune(scene, i);
            for (auto id : std::vector<UUID>(m_Cells[i].Roots))
            {
                Entity e = scene.GetEntityByUUID(id);
                const auto coordinate = CoordinateOf(m_Manifest, m_Policy.AxisMask, glm::dvec3(e.GetTransform().Translation));
                if (coordinate == m_Manifest.Cells[i].Coordinate) continue;
                const size_t target = FindOrCreate(coordinate, m_Manifest.Cells[i].Layer, error);
                if (target == SIZE_MAX) return false;
                if (!m_Cells[target].Loaded && !LoadCell(scene, m_Manifest.Cells[target].ID, error)) return false;
                std::erase(m_Cells[i].Roots, id);
                m_Cells[target].Roots.push_back(id);
                m_Members[uint64_t(id)] = target;
            }
        }
        for (size_t i = 0; i < m_Cells.size(); ++i)
        {
            if (!m_Cells[i].Loaded) continue;
            std::string text;
            if (!Serialize(scene, i, text, error)) return false;
            if (text == m_Cells[i].Baseline && !m_Cells[i].Dirty) continue;
            if (!Write(scene, i, error)) return false;
            ++count;
        }
        if (m_ManifestDirty)
        {
            if (!WorldStreaming::SaveDefinition(m_File, m_Manifest, m_Policy, error)) return false;
            m_ManifestDirty = false;
        }
        if (written) *written = count;
        return true;
    }

    bool WorldPartition::IsMember(UUID entity) const
    {
        return m_Members.contains(uint64_t(entity));
    }

    UUID WorldPartition::CellOf(UUID root) const
    {
        const auto it = m_Members.find(uint64_t(root));
        return it == m_Members.end() ? UUID(0) : m_Manifest.Cells[it->second].ID;
    }

    std::vector<UUID> WorldPartition::Members(UUID cell) const
    {
        for (size_t i = 0; i < m_Manifest.Cells.size(); ++i)
            if (m_Manifest.Cells[i].ID == cell) return m_Cells[i].Roots;
        return {};
    }

    void WorldPartition::StripCells(Scene& scene) const
    {
        for (const auto& cell : m_Cells)
            for (auto it = cell.Roots.rbegin(); it != cell.Roots.rend(); ++it)
                if (Entity e = scene.GetEntityByUUID(*it); e && !scene.GetParent(e)) scene.DestroyEntity(e);
    }
}
