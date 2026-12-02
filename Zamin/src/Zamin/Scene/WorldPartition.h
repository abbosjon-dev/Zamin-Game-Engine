#pragma once

#include "Zamin/Scene/WorldStreaming.h"
#include <filesystem>
#include <string>
#include <unordered_map>
#include <vector>

namespace Zamin {
    class Scene;
    class Entity;

    // World partition v2, the edit-time side: the cells of a .zworld loaded into the editor's scene as parts of it.
    // The edit scene is the world's anchor (the always-loaded part: cameras, lights, the player); a cell's root
    // entities (and their subtrees) live in the cell's own .zscene with root transforms local to the cell, as the
    // runtime streams them. LoadCell imports a cell's file into the scene (its roots moved to world space),
    // UnloadCell writes it back first when it changed and removes it, Save writes every changed loaded cell - each
    // file atomically (FileSystem::WriteTextFileAtomic) - and moves members that left their cell's bounds to the
    // cell they stand in now (that cell is loaded first; a missing one is created in the manifest). Assign moves
    // anchor entities into cells by their position: the automatic split of a scene into a world grid.
    //
    // Membership: the roots that came from a cell file or were assigned. A member reparented under a non-member
    // becomes anchor content; an entity created in the scene stays in the anchor until it is assigned.
    // Owner thread only (the editor's); no runtime, physics or GPU work is done.
    class WorldPartition
    {
    public:
        struct CellState
        {
            UUID ID{ 0 };
            glm::ivec3 Coordinate{ 0 };
            std::string Layer, ScenePath;
            bool Loaded = false, Dirty = false;
            size_t Entities = 0;      // root members when loaded
            uint64_t FileBytes = 0;   // the cell's file on disk
            std::string Error;
        };
        // The grid coordinate of a world position (the axes outside the mask are 0).
        static glm::ivec3 CoordinateOf(const WorldManifest& manifest, uint32_t axisMask, const glm::dvec3& position);
        // Roots that stay in the anchor when a scene is split: cameras, directional lights, streaming sources,
        // UI canvases, audio listeners, sub-scenes and tiled terrains (they stream themselves).
        static bool StaysInAnchor(Entity root);
        // A new world definition with no cells (an existing file is refused). axisMask: 3 XY (2D), 5 XZ, 7 XYZ.
        static bool Create(const std::filesystem::path& worldFile, const std::string& name, const glm::dvec3& origin, const glm::dvec3& cellSize,
                           uint32_t axisMask, std::string& error);

        // The world definition (absolute .zworld path inside the asset directory `assets`).
        bool Open(const std::filesystem::path& assets, const std::filesystem::path& worldFile, std::string& error);
        void Close();
        bool IsOpen() const { return m_Open; }
        const std::filesystem::path& GetFile() const { return m_File; }
        const WorldManifest& GetManifest() const { return m_Manifest; }
        const WorldStreaming::Policy& GetPolicy() const { return m_Policy; }
        // A new streaming policy (the HLOD / floating origin settings of the World panel), written to the definition now.
        bool SetPolicy(const WorldStreaming::Policy& policy, std::string& error);
        // Per cell: loaded, changed since loaded / saved (Refresh), members, file size.
        std::vector<CellState> GetCells() const;
        // Recomputes which loaded cells changed (serializes them: not every frame for a large world).
        void Refresh(Scene& scene);

        bool LoadCell(Scene& scene, UUID cell, std::string& error);
        // Writes the cell first when it changed (save = false: its changes are dropped).
        bool UnloadCell(Scene& scene, UUID cell, std::string& error, bool save = true);
        size_t LoadAll(Scene& scene, std::string& error);
        size_t UnloadAll(Scene& scene, std::string& error);
        // The cells within `radius` of the point (the policy's axes) loaded, the others unloaded (saved first).
        size_t LoadAround(Scene& scene, const glm::dvec3& point, double radius, std::string& error);
        // Moves anchor roots into the cells their positions fall in (created when missing, layer "main" or the
        // first selected layer): members of loaded cells from now on, written by Save. Returns how many moved.
        size_t Assign(Scene& scene, const std::vector<UUID>& roots, std::string& error);
        // Every anchor root that is not StaysInAnchor.
        size_t AssignAll(Scene& scene, std::string& error);
        // Writes the changed loaded cells, migrates members across cells, saves the manifest when cells were
        // added. `written`: the cell files written.
        bool Save(Scene& scene, std::string& error, size_t* written = nullptr);
        bool HasChanges(Scene& scene);

        bool IsMember(UUID entity) const;          // a member root or inside a member's subtree (by the scene)
        UUID CellOf(UUID root) const;              // 0: not a member root
        std::vector<UUID> Members(UUID cell) const; // its member roots
        // Destroys the loaded cells' entities in `scene` (a copy of the edit scene): what the anchor file holds and
        // what Play starts from (the runtime streams the cells from their files).
        void StripCells(Scene& scene) const;

    private:
        struct Cell
        {
            bool Loaded = false, Dirty = false;
            std::vector<UUID> Roots;
            std::string Baseline; // the serialized cell as loaded / last written
            std::string Error;
        };
        std::filesystem::path FileOf(size_t index) const;
        bool Serialize(Scene& scene, size_t index, std::string& out, std::string& error) const;
        bool Write(Scene& scene, size_t index, std::string& error);
        size_t FindOrCreate(const glm::ivec3& coordinate, const std::string& layer, std::string& error);
        glm::dvec3 Offset(size_t index) const;
        void Prune(Scene& scene, size_t index);

        bool m_Open = false;
        std::filesystem::path m_Assets, m_File;
        WorldManifest m_Manifest;
        WorldStreaming::Policy m_Policy;
        std::vector<Cell> m_Cells;
        std::unordered_map<uint64_t, size_t> m_Members; // member root -> cell index
        bool m_ManifestDirty = false;
    };
}
