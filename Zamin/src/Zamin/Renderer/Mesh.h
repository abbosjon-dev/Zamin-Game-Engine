#pragma once
#include "Zamin/Asset/CacheResidency.h"

#include "Zamin/Math/Geometry.h"
#include "Zamin/Renderer/VertexArray.h"

#include <glm/glm.hpp>
#include <filesystem>
#include <string>
#include <vector>

namespace Zamin {

    struct MeshVertex
    {
        glm::vec3 Position;
        glm::vec3 Normal;
        glm::vec2 TexCoord;
    };

    struct SkinnedVertex
    {
        glm::vec3 Position;
        glm::vec3 Normal;
        glm::vec2 TexCoord;
        glm::ivec4 Joints{ 0 };
        glm::vec4 Weights{ 0.0f };
    };

    // A mesh's vertices on the CPU: their positions and normals, for a skinned mesh also the
    // joints and weights they follow (debug views, tools).
    struct MeshGeometry
    {
        std::vector<glm::vec3> Positions;
        std::vector<glm::vec3> Normals;
        std::vector<glm::ivec4> Joints;  // skinned meshes only
        std::vector<glm::vec4> Weights;

        size_t GetVertexCount() const { return Positions.size(); }
        bool IsSkinned() const { return !Joints.empty() && Joints.size() == Positions.size() && Weights.size() == Positions.size(); }
        static MeshGeometry FromVertices(const std::vector<MeshVertex>& vertices);
        static MeshGeometry FromVertices(const std::vector<SkinnedVertex>& vertices);
    };

    class Mesh
    {
    public:
        /// Made on a thread that defers GPU work (AsyncLoader::DeferGPU: a model loaded in the
        /// background) the mesh keeps its vertices and is uploaded by the main thread later -
        /// AsyncLoader::Update, or the first GetVertexArray, whichever comes first.
        Mesh(const std::vector<MeshVertex>& vertices, const std::vector<uint32_t>& indices);
        Mesh(const std::vector<SkinnedVertex>& vertices, const std::vector<uint32_t>& indices);
        ~Mesh();
        bool IsSkinned() const { return m_Skinned; }

        /// Its GPU buffers exist (false while a deferred mesh waits for its upload).
        bool IsUploaded() const { return m_VertexArray != nullptr; }
        /// Vertex and index bytes a deferred mesh still has to send to the GPU (0 once uploaded).
        uint64_t GetPendingUploadBytes() const;
        /// Uploads a deferred mesh now (main thread; nothing to do for the others).
        void EnsureUploaded() const;
        const Ref<VertexArray>& GetVertexArray() const
        {
            if (m_Pending)
                EnsureUploaded();
            return m_VertexArray;
        }
        // The mesh's vertices and indices plus `instanceBuffer` (per-instance attributes from
        // location 3 on) for instanced draws; made on first use (the last two buffers' arrays are kept).
        // Not for skinned meshes (their joints take locations 3 and 4).
        const Ref<VertexArray>& GetInstancedVertexArray(const Ref<VertexBuffer>& instanceBuffer) const;
        uint32_t GetIndexCount() const { return m_IndexCount; }
        uint32_t GetVertexCount() const { return m_VertexCount; }
        uint32_t GetTriangleCount() const { return m_IndexCount / 3; }
        const AABB& GetBounds() const { return m_Bounds; }
        /// Texture coordinate units per local unit of the surface (area-weighted; 0: no area / no UVs). Texture residency
        /// turns it into texels per screen pixel.
        float GetUVDensity() const { return m_UVDensity; }
        static float ComputeUVDensity(const std::vector<MeshVertex>& vertices, const std::vector<uint32_t>& indices);
        // The vertices on the CPU: read back from the GPU on the first call (slow), then kept.
        const MeshGeometry& GetGeometry() const;
        // New vertex data of the same layout and count (morph targets): uploaded, bounds updated.
        // False (nothing changed) when the kind or the count differs.
        bool UpdateVertices(const std::vector<MeshVertex>& vertices);
        bool UpdateVertices(const std::vector<SkinnedVertex>& vertices);

    private:
        Ref<VertexArray> m_VertexArray;
        Ref<VertexBuffer> m_VertexBuffer;
        Ref<IndexBuffer> m_IndexBuffer;
        // Two instance buffers are kept (the renderer's streamed one and occlusion culling's packed one).
        mutable Ref<VertexArray> m_InstancedVertexArrays[2];
        mutable Ref<VertexBuffer> m_InstanceBuffers[2];
        mutable uint32_t m_InstancedLast = 0;
        uint32_t m_IndexCount = 0;
        uint32_t m_VertexCount = 0;
        AABB m_Bounds;
        float m_UVDensity = 0.0f;
        bool m_Skinned = false;
        mutable Scope<MeshGeometry> m_Geometry;
        /// A deferred mesh's data until it is uploaded.
        struct PendingData
        {
            std::vector<MeshVertex> Vertices;
            std::vector<SkinnedVertex> SkinnedVertices;
            std::vector<uint32_t> Indices;
        };
        mutable Scope<PendingData> m_Pending;
        void Upload(const std::vector<MeshVertex>* vertices, const std::vector<SkinnedVertex>* skinned, const std::vector<uint32_t>& indices);
    };

    enum class PrimitiveMesh { Cube = 0, Sphere, Plane, Cylinder, Cone, Model };
    const char* PrimitiveMeshToString(PrimitiveMesh type);
    PrimitiveMesh PrimitiveMeshFromString(const std::string& str);

    class MeshLibrary
    {
    public:
        static Ref<Mesh> GetPrimitive(PrimitiveMesh type);
        // A coarser copy of a curved primitive (sphere, cylinder, cone) for one that is small in the view:
        // lod 1 - half its segments, 2 - a quarter. The primitive itself for lod 0 and for the flat ones.
        static Ref<Mesh> GetPrimitive(PrimitiveMesh type, int lod);
        // Which copy a curved primitive whose radius is `screenFraction` of half the view's height draws:
        // 0 from 6 % on, 1 from 1.5 %, else 2 - the outline stays within ~0.3 px of the full mesh's at 1080p
        // (a sphere far away: 576 or 144 triangles instead of 2 304). 0 for the other primitives.
        static int GetPrimitiveLOD(PrimitiveMesh type, float screenFraction);
        // The geometry of a primitive (no GPU): unit size, centered, counter-clockwise front faces
        // seen from outside (single-sided materials cull the others).
        static void GeneratePrimitive(PrimitiveMesh type, std::vector<MeshVertex>& vertices, std::vector<uint32_t>& indices);
        static Ref<Mesh> LoadOBJ(const std::filesystem::path& path);
        // The triangles of an .obj file (flat normals where it has none). False, with the reason in
        // `error`, when it cannot be read or holds no faces.
        static bool ReadOBJ(const std::filesystem::path& path, std::vector<MeshVertex>& vertices, std::vector<uint32_t>& indices,
                            std::string* error = nullptr);
        static CacheResidencyStats GetResidencyStats();
        // Main thread, current GL context: never evicts a live or loading resource.
        static size_t TrimUnused(size_t targetEntries, size_t maxEvictions);
        static void Clear();
    };

}
