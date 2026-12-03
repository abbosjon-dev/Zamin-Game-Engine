#pragma once

/// @file
/// @brief RenderGraph: a frame's GPU passes declared with the render targets and buffers they read and write, compiled
/// (order, culling, lifetimes, aliasing) and executed with transient targets and buffers from shared pools and a GPU
/// timer per pass.

#include "Zamin/Core/Base.h"
#include "Zamin/Renderer/Framebuffer.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <new>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

namespace Zamin {

    /// A render target or buffer of one RenderGraph (an index into its resources; invalid by default).
    struct RenderGraphResource
    {
        uint32_t Index = UINT32_MAX;
        bool IsValid() const { return Index != UINT32_MAX; }
        bool operator==(const RenderGraphResource&) const = default;
    };

    /// A pass of one RenderGraph (an index in declaration order; invalid by default).
    struct RenderGraphPass
    {
        uint32_t Index = UINT32_MAX;
        bool IsValid() const { return Index != UINT32_MAX; }
        bool operator==(const RenderGraphPass&) const = default;
    };

    /// What a transient render target is: its size and its attachments (at most four colour attachments and one depth
    /// attachment, as one framebuffer). Two transient targets with equal descriptions share one framebuffer when their
    /// lifetimes do not overlap (aliasing).
    struct RenderGraphTargetDesc
    {
        static constexpr size_t MaxAttachments = 5;
        uint32_t Width = 0, Height = 0;
        std::array<FramebufferTextureFormat, MaxAttachments> Attachments{};
        uint32_t AttachmentCount = 0;

        /// One colour attachment.
        static RenderGraphTargetDesc Color(uint32_t width, uint32_t height, FramebufferTextureFormat format);
        /// One colour attachment and a depth attachment.
        static RenderGraphTargetDesc ColorDepth(uint32_t width, uint32_t height, FramebufferTextureFormat color,
                                                FramebufferTextureFormat depth = FramebufferTextureFormat::Depth);
        /// The description of an existing framebuffer's attachments.
        static RenderGraphTargetDesc FromSpecification(const FramebufferSpecification& spec);
        FramebufferSpecification ToSpecification() const;
        /// GPU bytes of its attachments (the same estimate as the framebuffer's memory statistics).
        uint64_t GetBytes() const;
        bool operator==(const RenderGraphTargetDesc&) const = default;
    };

    /// A short name of an attachment format ("RGBA16F", "Depth24S8" ...).
    const char* GetFramebufferFormatName(FramebufferTextureFormat format);

    /// How the shaders read a graph buffer: through a buffer texture (samplerBuffer / usamplerBuffer, `texelFetch`) of
    /// this texel format, or not at all (None: a plain buffer object).
    enum class RenderGraphBufferFormat : uint8_t
    {
        None = 0,
        RGBA32UI, ///< 16 bytes a texel (usamplerBuffer)
        RGBA32F,  ///< 16 bytes a texel (samplerBuffer)
        R32F,     ///< 4 bytes a texel (samplerBuffer)
    };
    /// A short name of a buffer format ("RGBA32UI" ...).
    const char* GetBufferFormatName(RenderGraphBufferFormat format);

    /// What a transient graph buffer is: its size and how shaders read it. Two transient buffers with equal descriptions
    /// share one GL buffer when their lifetimes do not overlap (aliasing), like targets.
    struct RenderGraphBufferDesc
    {
        uint64_t Bytes = 0;
        RenderGraphBufferFormat Format = RenderGraphBufferFormat::None;
        /// A size rounded up to a power of two (at least 4 KiB): data whose size changes every frame (a light list)
        /// keeps one description, so its buffer is reused instead of made again.
        static uint64_t RoundUp(uint64_t bytes);
        bool operator==(const RenderGraphBufferDesc&) const = default;
    };

    /// What a pass is: graphics (draws into targets, the default) or compute (dispatches compute shaders that read and
    /// write buffers and images; shown as such in the Render Graph window).
    enum class RenderGraphPassKind : uint8_t
    {
        Graphics = 0,
        Compute,
    };

    /// How a pass touches a resource: which of the GPU's paths read or write its data. The graph uses it for the memory
    /// barriers between passes: data a shader stored (Storage / Image: shader storage buffers, image stores - not
    /// ordered with the rest of the pipeline) is made visible to the later passes that use it, through the paths they
    /// declare (one glMemoryBarrier right after the storing pass with the bits of every such use). A combination of flags.
    enum class RenderGraphUsage : uint16_t
    {
        Default = 0,          ///< graphics: Attachment | Texture (a target), Texture | Vertex | Index | Indirect | Uniform | Transfer (a buffer); compute: Storage | Image | Texture | Uniform
        Attachment = 1 << 0,  ///< a framebuffer attachment (draws, clears, blits)
        Texture = 1 << 1,     ///< sampled or fetched by a shader (textures, buffer textures)
        Storage = 1 << 2,     ///< a shader storage buffer (read and written by shaders: incoherent)
        Image = 1 << 3,       ///< image load / store (incoherent)
        Uniform = 1 << 4,     ///< a uniform buffer
        Indirect = 1 << 5,    ///< draw / dispatch indirect commands
        Vertex = 1 << 6,      ///< vertex attributes (instance data)
        Index = 1 << 7,       ///< an index buffer
        Transfer = 1 << 8,    ///< uploads, copies and readbacks (glBufferSubData, glGetBufferSubData, pixel buffers)
    };
    constexpr RenderGraphUsage operator|(RenderGraphUsage a, RenderGraphUsage b) { return RenderGraphUsage(uint16_t(a) | uint16_t(b)); }
    constexpr RenderGraphUsage operator&(RenderGraphUsage a, RenderGraphUsage b) { return RenderGraphUsage(uint16_t(a) & uint16_t(b)); }
    constexpr bool Any(RenderGraphUsage usage) { return usage != RenderGraphUsage::Default; }

    /// The memory barriers a pass waits for (the graph's own bits; RenderGraph::ToGLBarrierBits makes glMemoryBarrier's).
    enum RenderGraphBarrier : uint32_t
    {
        RenderGraphBarrier_None = 0,
        RenderGraphBarrier_Storage = 1u << 0,       ///< GL_SHADER_STORAGE_BARRIER_BIT
        RenderGraphBarrier_Image = 1u << 1,         ///< GL_SHADER_IMAGE_ACCESS_BARRIER_BIT
        RenderGraphBarrier_TextureFetch = 1u << 2,  ///< GL_TEXTURE_FETCH_BARRIER_BIT
        RenderGraphBarrier_Uniform = 1u << 3,       ///< GL_UNIFORM_BARRIER_BIT
        RenderGraphBarrier_Command = 1u << 4,       ///< GL_COMMAND_BARRIER_BIT
        RenderGraphBarrier_VertexAttrib = 1u << 5,  ///< GL_VERTEX_ATTRIB_ARRAY_BARRIER_BIT
        RenderGraphBarrier_ElementArray = 1u << 6,  ///< GL_ELEMENT_ARRAY_BARRIER_BIT
        RenderGraphBarrier_BufferUpdate = 1u << 7,  ///< GL_BUFFER_UPDATE_BARRIER_BIT
        RenderGraphBarrier_PixelBuffer = 1u << 8,   ///< GL_PIXEL_BUFFER_BARRIER_BIT
        RenderGraphBarrier_TextureUpdate = 1u << 9, ///< GL_TEXTURE_UPDATE_BARRIER_BIT
        RenderGraphBarrier_Framebuffer = 1u << 10,  ///< GL_FRAMEBUFFER_BARRIER_BIT
    };
    /// The barrier bits a use of data stored by a shader needs (a usage's flags, Default resolved first).
    uint32_t GetRenderGraphBarrierBits(RenderGraphUsage usage);
    /// Short names of barrier bits ("storage, texture fetch"; "-" for none).
    std::string GetRenderGraphBarrierNames(uint32_t barriers);

    class RenderGraph;
    class RenderGraphContext;
    struct RenderGraphBufferObject;

    /// A pass's work (a callable taking RenderGraphContext&) stored without a heap allocation: the captures must fit
    /// Capacity bytes (a compile error otherwise).
    class RenderGraphExecuteFunction
    {
    public:
        static constexpr size_t Capacity = 192;
        RenderGraphExecuteFunction() = default;
        template<typename F, typename = std::enable_if_t<!std::is_same_v<std::decay_t<F>, RenderGraphExecuteFunction>>>
        RenderGraphExecuteFunction(F&& f) // NOLINT: implicit on purpose (AddPass takes lambdas)
        {
            Assign(std::forward<F>(f));
        }
        RenderGraphExecuteFunction(RenderGraphExecuteFunction&& other) noexcept { MoveFrom(other); }
        RenderGraphExecuteFunction& operator=(RenderGraphExecuteFunction&& other) noexcept
        {
            if (this != &other)
            {
                Reset();
                MoveFrom(other);
            }
            return *this;
        }
        RenderGraphExecuteFunction(const RenderGraphExecuteFunction&) = delete;
        RenderGraphExecuteFunction& operator=(const RenderGraphExecuteFunction&) = delete;
        ~RenderGraphExecuteFunction() { Reset(); }

        template<typename F>
        void Assign(F&& f)
        {
            using T = std::decay_t<F>;
            static_assert(sizeof(T) <= Capacity, "a render graph pass captures too much: capture a pointer to the data instead");
            static_assert(alignof(T) <= alignof(std::max_align_t), "a render graph pass capture is over-aligned");
            Reset();
            new (m_Storage) T(std::forward<F>(f));
            m_Invoke = [](void* p, RenderGraphContext& ctx) { (*static_cast<T*>(p))(ctx); };
            m_Manage = [](void* dst, void* src) {
                if (dst)
                    new (dst) T(std::move(*static_cast<T*>(src)));
                static_cast<T*>(src)->~T();
            };
        }
        void Reset()
        {
            if (m_Manage)
                m_Manage(nullptr, m_Storage);
            m_Invoke = nullptr;
            m_Manage = nullptr;
        }
        explicit operator bool() const { return m_Invoke != nullptr; }
        void operator()(RenderGraphContext& ctx) { m_Invoke(m_Storage, ctx); }

    private:
        void MoveFrom(RenderGraphExecuteFunction& other)
        {
            if (!other.m_Manage)
                return;
            other.m_Manage(m_Storage, other.m_Storage);
            m_Invoke = other.m_Invoke;
            m_Manage = other.m_Manage;
            other.m_Invoke = nullptr;
            other.m_Manage = nullptr;
        }
        alignas(std::max_align_t) unsigned char m_Storage[Capacity];
        void (*m_Invoke)(void*, RenderGraphContext&) = nullptr;
        void (*m_Manage)(void*, void*) = nullptr;
    };

    /// Declares what one pass touches (the setup callback of RenderGraph::AddPass).
    class RenderGraphBuilder
    {
    public:
        /// The pass reads the target's current contents (a texture it samples, a depth it tests against).
        RenderGraphResource Read(RenderGraphResource resource);
        /// The pass overwrites the target (what was there before is not needed).
        RenderGraphResource Write(RenderGraphResource resource);
        /// The pass adds to what is there (blending, depth testing against earlier passes): a read and a write.
        RenderGraphResource ReadWrite(RenderGraphResource resource);
        /// The same with how the pass touches it (the barriers: see RenderGraphUsage). Default: the pass kind's.
        RenderGraphResource Read(RenderGraphResource resource, RenderGraphUsage usage);
        RenderGraphResource Write(RenderGraphResource resource, RenderGraphUsage usage);
        RenderGraphResource ReadWrite(RenderGraphResource resource, RenderGraphUsage usage);
        /// Whether the pass being declared is a compute pass (AddComputePass).
        bool IsCompute() const;
        /// An explicit order: this pass runs after `pass` (whatever they touch).
        void After(RenderGraphPass pass);
        /// The pass is never culled, even when nothing reads what it writes (a readback, a debug capture).
        void SideEffect();
        /// A transient target created for (and owned by) the graph.
        RenderGraphResource CreateTarget(std::string_view name, const RenderGraphTargetDesc& desc);
        /// A transient buffer created for (and owned by) the graph.
        RenderGraphResource CreateBuffer(std::string_view name, const RenderGraphBufferDesc& desc);

    private:
        friend class RenderGraph;
        RenderGraphBuilder(RenderGraph& graph, uint32_t pass) : m_Graph(graph), m_Pass(pass) {}
        RenderGraph& m_Graph;
        uint32_t m_Pass;
    };

    /// What a pass's work gets while the graph executes: the physical targets of its resources.
    class RenderGraphContext
    {
    public:
        /// The framebuffer behind a target (null for an imported texture or the bound target).
        Framebuffer* GetFramebuffer(RenderGraphResource resource) const;
        /// A colour attachment's texture (an imported texture: its texture).
        uint32_t GetTexture(RenderGraphResource resource, uint32_t attachment = 0) const;
        /// The depth attachment's texture (0 when it has none).
        uint32_t GetDepthTexture(RenderGraphResource resource) const;
        uint32_t GetWidth(RenderGraphResource resource) const;
        uint32_t GetHeight(RenderGraphResource resource) const;
        /// Binds the target for drawing with a viewport of its whole size (the bound target: the framebuffer and the
        /// viewport bound when Execute started).
        void BindTarget(RenderGraphResource resource) const;
        /// The pass's name (for profiler scopes).
        const std::string& GetPassName() const;

        /// A buffer resource's GL buffer object (0 for a target).
        uint32_t GetBuffer(RenderGraphResource resource) const;
        /// Its buffer texture (a texture view of the whole buffer in the description's format; 0 for Format None).
        uint32_t GetBufferTexture(RenderGraphResource resource) const;
        /// Writes `bytes` (at most the description's size) at the start of a buffer the pass writes.
        void UploadBuffer(RenderGraphResource resource, const void* data, uint64_t bytes) const;

    private:
        friend class RenderGraph;
        explicit RenderGraphContext(RenderGraph& graph) : m_Graph(graph) {}
        void Check(RenderGraphResource resource, bool write) const;
        RenderGraph& m_Graph;
        uint32_t m_Pass = 0;
    };

    /// GPU / CPU time of one pass, averaged over the last results (the GPU's arrive a few frames late).
    struct RenderGraphPassTiming
    {
        double GPUMilliseconds = 0.0;    ///< average of the last results (0 until one arrived or without timer queries)
        double CPUMilliseconds = 0.0;    ///< average CPU time of the pass's work
        double LastGPUMilliseconds = 0.0;
        uint32_t GPUSamples = 0;
    };

    /// One graph as it was compiled and executed last (the editor's Render Graph window).
    struct RenderGraphSnapshot
    {
        struct Pass
        {
            std::string Name;
            bool Culled = false;
            bool SideEffect = false;
            bool Compute = false;                 ///< a compute pass (AddComputePass)
            uint32_t Barriers = 0;                ///< RenderGraphBarrier bits of the memory barrier right after it
            int Order = -1;                       ///< position in the execution order (-1 culled)
            std::vector<uint32_t> Reads, Writes;  ///< resource indices
            RenderGraphPassTiming Timing;
        };
        struct Resource
        {
            std::string Name;
            RenderGraphTargetDesc Desc;           ///< (a buffer: none)
            bool Buffer = false;                  ///< a buffer, not a render target
            RenderGraphBufferDesc BufferDesc;     ///< a buffer's size and texel format
            bool Imported = false;
            int Physical = -1;                    ///< transient: the pooled framebuffer (buffer) it got (-1 imported / unused)
            int FirstPass = -1, LastPass = -1;    ///< lifetime as execution order positions (-1 unused)
            uint64_t Bytes = 0;
        };
        std::string Name;
        uint64_t Frame = 0;                       ///< RenderGraph::GetFrameCounter when executed
        std::vector<Pass> Passes;                 ///< declaration order
        std::vector<Resource> Resources;
        uint32_t PhysicalTargets = 0;             ///< framebuffers the transient targets needed
        uint32_t PhysicalBuffers = 0;             ///< GL buffers the transient buffers needed
        uint64_t TransientBytes = 0;              ///< bytes of those framebuffers and buffers
        uint64_t UnaliasedBytes = 0;              ///< what the transient targets and buffers would take one each
        uint32_t ComputePasses = 0;               ///< running compute passes
        uint32_t BarrierPasses = 0;               ///< running passes followed by a memory barrier
        double GPUMilliseconds = 0.0, CPUMilliseconds = 0.0; ///< the passes' sum
    };

    /// The render graph: a frame (or a part of one) as passes that declare the targets they read and write.
    ///
    /// Compile decides:
    /// - **order**: a read waits for the last pass declared before it that writes the target (or, when none is, for
    ///   the first one declared after it); a write waits for the earlier writers and readers of the target; After()
    ///   adds an explicit edge. The passes run in a topological order of these edges (declaration order among equals);
    ///   a cycle is rejected (Compile fails, nothing runs);
    /// - **culling**: a pass runs when it has a side effect, writes an imported target (results that outlive the
    ///   graph) or writes what a running pass reads; the others are culled and their transient targets never made;
    /// - **lifetimes and aliasing**: a transient target lives from the first to the last running pass that touches
    ///   it; targets with equal descriptions whose lifetimes do not overlap share one pooled framebuffer.
    ///
    /// Execute runs the passes in order (GL, main thread), each between GPU timestamp queries (results averaged per
    /// pass name; never waited for). Transient framebuffers come from RenderTargetPool (shared by every graph: the
    /// next graph of the frame reuses them). A graph object is meant to be kept (one per view) and Reset every frame:
    /// its lists keep their memory, so a steady frame allocates nothing.
    class RenderGraph
    {
    public:
        explicit RenderGraph(std::string name = "Frame");
        ~RenderGraph();
        RenderGraph(const RenderGraph&) = delete;
        RenderGraph& operator=(const RenderGraph&) = delete;

        /// Starts a new frame: no passes, no resources (memory and timings are kept).
        void Reset();
        const std::string& GetName() const { return m_Name; }
        void SetName(std::string name) { m_Name = std::move(name); }

        /// A transient target (made from the pool when the graph runs; its contents are undefined before a pass
        /// writes it).
        RenderGraphResource CreateTarget(std::string_view name, const RenderGraphTargetDesc& desc);
        /// A transient buffer (made from RenderBufferPool when the graph runs; its contents are undefined before a pass
        /// writes it). Lights, clusters, readbacks: data a pass hands to the passes after it.
        RenderGraphResource CreateBuffer(std::string_view name, const RenderGraphBufferDesc& desc);
        /// An existing GL buffer (and its buffer texture, 0 for none): its contents are kept; writes to it count as results.
        RenderGraphResource ImportBuffer(std::string_view name, uint32_t buffer, uint32_t texture, const RenderGraphBufferDesc& desc);
        /// An existing framebuffer (its contents are kept; writes to it count as results).
        RenderGraphResource Import(std::string_view name, const Ref<Framebuffer>& framebuffer);
        /// An existing texture (read only; `depth`: a depth texture).
        RenderGraphResource ImportTexture(std::string_view name, uint32_t texture, uint32_t width, uint32_t height, bool depth = false);
        /// Whatever framebuffer (and viewport) is bound when Execute starts: the window or the caller's target.
        RenderGraphResource ImportBoundTarget(std::string_view name, uint32_t width, uint32_t height);

        /// Adds a pass: `setup(RenderGraphBuilder&)` declares its resources at once, `execute(RenderGraphContext&)`
        /// runs when the graph executes (unless culled). Its captures must fit RenderGraphExecuteFunction::Capacity.
        template<typename Setup, typename Execute>
        RenderGraphPass AddPass(std::string_view name, Setup&& setup, Execute&& execute)
        {
            return AddPassOfKind(RenderGraphPassKind::Graphics, name, std::forward<Setup>(setup), std::forward<Execute>(execute));
        }

        /// Adds a compute pass: like AddPass, but its work dispatches compute shaders over the buffers and images it
        /// declares (their default usage: Storage | Image | Texture | Uniform). The graph puts the memory barrier after
        /// it for the passes that use what it stored (glMemoryBarrier with the bits of their declared usages) - the
        /// pass's own dispatches only need barriers between each other.
        template<typename Setup, typename Execute>
        RenderGraphPass AddComputePass(std::string_view name, Setup&& setup, Execute&& execute)
        {
            return AddPassOfKind(RenderGraphPassKind::Compute, name, std::forward<Setup>(setup), std::forward<Execute>(execute));
        }

        template<typename Setup, typename Execute>
        RenderGraphPass AddPassOfKind(RenderGraphPassKind kind, std::string_view name, Setup&& setup, Execute&& execute)
        {
            const uint32_t index = NewPass(name);
            m_Passes[index].Kind = kind;
            RenderGraphBuilder builder(*this, index);
            setup(builder);
            m_Passes[index].Run.Assign(std::forward<Execute>(execute));
            m_Compiled = false;
            return { index };
        }

        /// Orders, culls and allocates (see the class description). False on an error (GetError): a cycle, a read
        /// of a transient target nothing writes, an invalid handle.
        bool Compile();
        bool IsCompiled() const { return m_Compiled; }
        const std::string& GetError() const { return m_Error; }
        /// Compiles when needed and runs the passes (GL, main thread). False when compiling failed (nothing ran).
        bool Execute();

        static constexpr size_t DataBlockSize = 16384;
        /// Memory for a pass's data that does not fit its captures, valid until the next Reset (the blocks are kept:
        /// a steady frame allocates nothing). Only for trivially destructible types (no destructor runs).
        template<typename T>
        T& AllocateData()
        {
            static_assert(std::is_trivially_destructible_v<T>, "render graph data is never destroyed: keep it trivially destructible");
            static_assert(sizeof(T) <= DataBlockSize && alignof(T) <= alignof(std::max_align_t), "render graph data too large");
            return *new (AllocateBytes(sizeof(T), alignof(T))) T();
        }

        // ---- what Compile decided (for tests and the debug window)
        uint32_t GetPassCount() const { return m_PassCount; }
        uint32_t GetResourceCount() const { return m_ResourceCount; }
        const std::string& GetPassName(RenderGraphPass pass) const;
        const std::string& GetResourceName(RenderGraphResource resource) const;
        RenderGraphPass FindPass(std::string_view name) const;
        RenderGraphResource FindResource(std::string_view name) const;
        /// The running passes in execution order.
        const std::vector<uint32_t>& GetOrder() const { return m_Order; }
        bool IsCulled(RenderGraphPass pass) const;
        RenderGraphPassKind GetPassKind(RenderGraphPass pass) const;
        /// The RenderGraphBarrier bits of the memory barrier Compile put right after a pass (it stored data through a
        /// shader that later passes use: the bits of their uses; 0: none).
        uint32_t GetBarriers(RenderGraphPass pass) const;
        /// glMemoryBarrier's bits for RenderGraphBarrier bits.
        static uint32_t ToGLBarrierBits(uint32_t barriers);
        /// Memory barriers issued by graphs since start (tests, statistics).
        static uint64_t GetBarrierCounter();
        /// A transient target's pooled framebuffer slot (equal numbers: aliased), a transient buffer's pooled buffer slot
        /// (numbered on their own), -1 for imported or unused resources.
        int GetPhysicalIndex(RenderGraphResource resource) const;
        /// How many framebuffers the transient targets need (after aliasing).
        uint32_t GetPhysicalCount() const { return uint32_t(m_Physical.size()); }
        /// How many GL buffers the transient buffers need (after aliasing).
        uint32_t GetPhysicalBufferCount() const { return uint32_t(m_PhysicalBuffers.size()); }
        /// Whether the resource is a buffer (CreateBuffer / ImportBuffer).
        bool IsBuffer(RenderGraphResource resource) const;
        const RenderGraphBufferDesc& GetBufferDesc(RenderGraphResource resource) const;
        /// First / last execution order position touching the target (-1, -1 when no running pass does).
        std::pair<int, int> GetLifetime(RenderGraphResource resource) const;
        const RenderGraphTargetDesc& GetDesc(RenderGraphResource resource) const;
        bool IsImported(RenderGraphResource resource) const;
        /// Whether the target is ImportBoundTarget's (the framebuffer bound when Execute starts).
        bool IsBoundTarget(RenderGraphResource resource) const;
        /// The timings of a pass by name (zeros when it never ran).
        RenderGraphPassTiming GetTiming(std::string_view passName) const;
        /// This graph as compiled (and with the timings of its passes).
        void FillSnapshot(RenderGraphSnapshot& out) const;

        /// A debug view of a target (the editor's viewer): after each running pass that writes the named target, its
        /// attachment is copied into a picture of its own (colour as is, depth, entity IDs or motion vectors made
        /// visible). The passes writing it run even when nothing else needs them.
        void SetDebugCapture(std::string_view resourceName, uint32_t attachment);

        /// Graphs executed since start (every Execute adds one).
        static uint64_t GetFrameCounter();

    private:
        friend class RenderGraphBuilder;
        friend class RenderGraphContext;

        enum class ResourceKind : uint8_t
        {
            Transient,
            Framebuffer,
            Texture,
            BoundTarget,
            TransientBuffer,
            ImportedBuffer
        };
        static bool IsTransientKind(ResourceKind kind) { return kind == ResourceKind::Transient || kind == ResourceKind::TransientBuffer; }
        static bool IsBufferKind(ResourceKind kind) { return kind == ResourceKind::TransientBuffer || kind == ResourceKind::ImportedBuffer; }
        struct Access
        {
            uint32_t Resource;
            bool Read, Write;
            uint16_t ReadUsage = 0, WriteUsage = 0; // RenderGraphUsage flags (0: the pass kind's default)
        };
        struct PassData
        {
            std::string Name;
            std::vector<Access> Accesses;
            std::vector<uint32_t> ExplicitAfter;
            RenderGraphExecuteFunction Run;
            RenderGraphPassKind Kind = RenderGraphPassKind::Graphics;
            bool SideEffect = false;
            // compile results
            bool Culled = false;
            int Order = -1;
            uint32_t Barriers = 0;
        };
        struct ResourceData
        {
            std::string Name;
            ResourceKind Kind = ResourceKind::Transient;
            RenderGraphTargetDesc Desc;
            Ref<Framebuffer> Imported;
            uint32_t Texture = 0;
            bool DepthTexture = false;
            RenderGraphBufferDesc BufferDesc;     // buffers
            uint32_t Buffer = 0;                  // an imported buffer (execution: the bound one)
            // compile results
            int First = -1, Last = -1;
            int Physical = -1;
            // execution
            Framebuffer* Bound = nullptr;
            uint32_t BoundBuffer = 0, BoundBufferTexture = 0;
        };
        struct TimingSlot;
        struct TimerState;

        uint32_t NewPass(std::string_view name);
        void* AllocateBytes(size_t size, size_t alignment);
        uint32_t NewResource(std::string_view name, ResourceKind kind);
        void AddAccess(uint32_t pass, uint32_t resource, bool read, bool write, RenderGraphUsage usage = RenderGraphUsage::Default);
        RenderGraphUsage ResolveUsage(const PassData& pass, uint32_t resource, uint16_t usage, bool write) const;
        void PlanBarriers();
        bool Fail(std::string error);
        void CaptureDebug(uint32_t resource, uint32_t pass);

        std::string m_Name;
        std::vector<PassData> m_Passes;           // [0, m_PassCount) in use (the rest kept for their memory)
        std::vector<ResourceData> m_Resources;    // [0, m_ResourceCount) in use
        uint32_t m_PassCount = 0, m_ResourceCount = 0;
        bool m_Compiled = false;
        std::string m_Error;

        // compile scratch (kept between frames)
        std::vector<std::vector<uint32_t>> m_Edges;   // pass -> passes that must run after it
        std::vector<std::vector<uint32_t>> m_Needs;   // pass -> passes whose writes it reads (culling)
        std::vector<uint32_t> m_InDegree, m_Order, m_Stack;
        std::vector<int> m_LastWriter, m_FirstWriter;
        std::vector<std::vector<uint32_t>> m_ReadersSince, m_ForwardReaders;
        struct PhysicalSlot
        {
            RenderGraphTargetDesc Desc;
            int Last = -1;
            Ref<Framebuffer> Target;
        };
        std::vector<PhysicalSlot> m_Physical;
        struct PhysicalBufferSlot
        {
            RenderGraphBufferDesc Desc;
            int Last = -1;
            Ref<RenderGraphBufferObject> Object;
        };
        std::vector<PhysicalBufferSlot> m_PhysicalBuffers;
        std::vector<uint32_t> m_SortScratch;
        std::vector<int> m_Writer;                // barrier planning: per resource the pass whose shader stored it last (-1: none)

        // execution
        uint32_t m_BoundFramebuffer = 0;
        int m_BoundViewport[4] = { 0, 0, 0, 0 };
        std::unique_ptr<TimerState> m_Timers;
        std::vector<std::unique_ptr<std::byte[]>> m_DataBlocks;
        size_t m_DataBlock = 0, m_DataOffset = 0;
        std::string m_DebugResource;
        uint32_t m_DebugAttachment = 0;
    };

    /// The framebuffers transient render graph targets are made from, shared by every graph. A framebuffer is handed
    /// out for one graph execution and comes back after it; one not used for a while is deleted.
    class RenderTargetPool
    {
    public:
        static Ref<Framebuffer> Acquire(const RenderGraphTargetDesc& desc);
        static void Release(const Ref<Framebuffer>& framebuffer);
        /// Deletes the free framebuffers not used for `maxAge` graph executions.
        static void Trim(uint64_t maxAge = 240);
        static void Clear();
        struct Stats
        {
            uint32_t Framebuffers = 0, InUse = 0;
            uint64_t Bytes = 0;
            uint64_t Created = 0, Reused = 0; ///< since start
        };
        static Stats GetStats();
    };

    /// A GL buffer (and its buffer texture) made by RenderBufferPool for transient graph buffers.
    struct RenderGraphBufferObject
    {
        RenderGraphBufferDesc Desc;
        uint32_t Buffer = 0, Texture = 0;
        RenderGraphBufferObject() = default;
        RenderGraphBufferObject(const RenderGraphBufferObject&) = delete;
        RenderGraphBufferObject& operator=(const RenderGraphBufferObject&) = delete;
        ~RenderGraphBufferObject();
        /// Writes `bytes` (at most Desc.Bytes) at the start of the buffer.
        void Upload(const void* data, uint64_t bytes);
    };

    /// The GL buffers transient render graph buffers are made from, shared by every graph (as RenderTargetPool).
    class RenderBufferPool
    {
    public:
        static Ref<RenderGraphBufferObject> Acquire(const RenderGraphBufferDesc& desc);
        static void Release(const Ref<RenderGraphBufferObject>& buffer);
        /// Deletes the free buffers not used for `maxAge` graph executions.
        static void Trim(uint64_t maxAge = 240);
        static void Clear();
        struct Stats
        {
            uint32_t Buffers = 0, InUse = 0;
            uint64_t Bytes = 0;
            uint64_t Created = 0, Reused = 0; ///< since start
        };
        static Stats GetStats();
    };

    /// The editor's view of the render graphs: the snapshot of every graph executed while capturing is on (one per
    /// graph name, the last one), and the picture of the target chosen for the intermediate target viewer.
    class RenderGraphDebug
    {
    public:
        /// Graphs fill their snapshots only while this is on (the Render Graph window is open).
        static void SetCapturing(bool capturing);
        static bool IsCapturing();
        static const std::vector<RenderGraphSnapshot>& GetSnapshots();
        static const RenderGraphSnapshot* FindSnapshot(std::string_view graphName);
        static void Store(const RenderGraphSnapshot& snapshot);

        /// How a viewed target is drawn.
        enum class ViewMode : uint8_t
        {
            Auto = 0,     ///< colour targets as colour (HDR clamped), depth as depth, IDs as colours
            Color,
            Alpha,
            Motion,       ///< RG as motion vectors (x 50, around grey)
        };
        /// The target to view: graph name, target name, attachment (0.. colour, RenderGraphDebug::DepthAttachment).
        static void SetView(std::string graph, std::string resource, uint32_t attachment, ViewMode mode = ViewMode::Auto, float exposure = 1.0f);
        static void ClearView();
        static bool HasView();
        static const std::string& GetViewGraph();
        static const std::string& GetViewResource();
        static uint32_t GetViewAttachment();
        static ViewMode GetViewMode();
        static float GetViewExposure();
        /// The viewed picture (RGBA8; 0 before a pass wrote the target) and its size.
        static uint32_t GetViewTexture();
        static uint32_t GetViewWidth();
        static uint32_t GetViewHeight();
        /// The pass that last wrote it, and the graph frame it was captured in.
        static const std::string& GetViewPass();
        static uint64_t GetViewFrame();
        static constexpr uint32_t DepthAttachment = 100;

        /// Copies (and visualizes) `texture` into the viewer's picture (RenderGraph calls it). Main thread, GL.
        static void Capture(uint32_t texture, FramebufferTextureFormat format, uint32_t width, uint32_t height, const std::string& pass);
        static void Shutdown();
    };

}
