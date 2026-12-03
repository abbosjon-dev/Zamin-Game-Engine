#include "Zamin/Renderer/RenderGraph.h"

#include "Zamin/Core/Log.h"
#include "Zamin/Core/Profiler.h"
#include "Zamin/Platform/OpenGL/GLObjects.h"
#include "Zamin/Renderer/GPUProfiler.h"
#include "Zamin/Renderer/RenderCommand.h"
#include "Zamin/Renderer/Shader.h"

#include <glad/glad.h>

#include <algorithm>
#include <chrono>
#include <format>

namespace Zamin {

    namespace {
        uint64_t s_FrameCounter = 0;
        uint64_t s_BarrierCounter = 0;
        bool s_RendererShutDown = false; // graphs kept past the renderer (and its GL context) delete no GL objects
        const std::string s_Empty;

        bool IsDepth(FramebufferTextureFormat format)
        {
            return format == FramebufferTextureFormat::DEPTH24STENCIL8 || format == FramebufferTextureFormat::DEPTH32F;
        }

        uint32_t BytesPerPixel(FramebufferTextureFormat format)
        {
            switch (format)
            {
                case FramebufferTextureFormat::RGBA16F: return 8;
                case FramebufferTextureFormat::None:    return 0;
                default:                                return 4;
            }
        }
    }

    // ------------------------------------------------------------------ descriptions

    RenderGraphTargetDesc RenderGraphTargetDesc::Color(uint32_t width, uint32_t height, FramebufferTextureFormat format)
    {
        RenderGraphTargetDesc desc;
        desc.Width = width;
        desc.Height = height;
        desc.Attachments[0] = format;
        desc.AttachmentCount = 1;
        return desc;
    }

    RenderGraphTargetDesc RenderGraphTargetDesc::ColorDepth(uint32_t width, uint32_t height, FramebufferTextureFormat color, FramebufferTextureFormat depth)
    {
        RenderGraphTargetDesc desc = Color(width, height, color);
        desc.Attachments[1] = depth;
        desc.AttachmentCount = 2;
        return desc;
    }

    RenderGraphTargetDesc RenderGraphTargetDesc::FromSpecification(const FramebufferSpecification& spec)
    {
        RenderGraphTargetDesc desc;
        desc.Width = spec.Width;
        desc.Height = spec.Height;
        for (const auto& a : spec.Attachments.Attachments)
            if (desc.AttachmentCount < MaxAttachments)
                desc.Attachments[desc.AttachmentCount++] = a.TextureFormat;
        return desc;
    }

    FramebufferSpecification RenderGraphTargetDesc::ToSpecification() const
    {
        FramebufferSpecification spec;
        spec.Width = Width;
        spec.Height = Height;
        for (uint32_t i = 0; i < AttachmentCount; i++)
            spec.Attachments.Attachments.emplace_back(Attachments[i]);
        return spec;
    }

    uint64_t RenderGraphTargetDesc::GetBytes() const
    {
        uint64_t perPixel = 0;
        for (uint32_t i = 0; i < AttachmentCount; i++)
            perPixel += BytesPerPixel(Attachments[i]);
        return perPixel * Width * Height;
    }

    const char* GetFramebufferFormatName(FramebufferTextureFormat format)
    {
        switch (format)
        {
            case FramebufferTextureFormat::RGBA8:           return "RGBA8";
            case FramebufferTextureFormat::RGBA16F:         return "RGBA16F";
            case FramebufferTextureFormat::RED_INTEGER:     return "R32I";
            case FramebufferTextureFormat::DEPTH24STENCIL8: return "Depth24S8";
            case FramebufferTextureFormat::DEPTH32F:        return "Depth32F";
            case FramebufferTextureFormat::R32F:            return "R32F";
            default:                                        return "None";
        }
    }

    const char* GetBufferFormatName(RenderGraphBufferFormat format)
    {
        switch (format)
        {
            case RenderGraphBufferFormat::RGBA32UI: return "RGBA32UI";
            case RenderGraphBufferFormat::RGBA32F:  return "RGBA32F";
            case RenderGraphBufferFormat::R32F:     return "R32F";
            default:                                return "Buffer";
        }
    }

    uint64_t RenderGraphBufferDesc::RoundUp(uint64_t bytes)
    {
        uint64_t size = 4096;
        while (size < bytes)
            size *= 2;
        return size;
    }

    // ------------------------------------------------------------------ barriers

    uint32_t GetRenderGraphBarrierBits(RenderGraphUsage usage)
    {
        const uint16_t u = uint16_t(usage);
        uint32_t bits = 0;
        if (u & uint16_t(RenderGraphUsage::Attachment)) bits |= RenderGraphBarrier_Framebuffer;
        if (u & uint16_t(RenderGraphUsage::Texture)) bits |= RenderGraphBarrier_TextureFetch;
        if (u & uint16_t(RenderGraphUsage::Storage)) bits |= RenderGraphBarrier_Storage;
        if (u & uint16_t(RenderGraphUsage::Image)) bits |= RenderGraphBarrier_Image;
        if (u & uint16_t(RenderGraphUsage::Uniform)) bits |= RenderGraphBarrier_Uniform;
        if (u & uint16_t(RenderGraphUsage::Indirect)) bits |= RenderGraphBarrier_Command;
        if (u & uint16_t(RenderGraphUsage::Vertex)) bits |= RenderGraphBarrier_VertexAttrib;
        if (u & uint16_t(RenderGraphUsage::Index)) bits |= RenderGraphBarrier_ElementArray;
        if (u & uint16_t(RenderGraphUsage::Transfer)) bits |= RenderGraphBarrier_BufferUpdate | RenderGraphBarrier_PixelBuffer | RenderGraphBarrier_TextureUpdate;
        return bits;
    }

    std::string GetRenderGraphBarrierNames(uint32_t barriers)
    {
        static constexpr std::pair<uint32_t, const char*> names[] = {
            { RenderGraphBarrier_Storage, "storage" },           { RenderGraphBarrier_Image, "image" },
            { RenderGraphBarrier_TextureFetch, "texture fetch" }, { RenderGraphBarrier_Uniform, "uniform" },
            { RenderGraphBarrier_Command, "command" },           { RenderGraphBarrier_VertexAttrib, "vertex attrib" },
            { RenderGraphBarrier_ElementArray, "element array" }, { RenderGraphBarrier_BufferUpdate, "buffer update" },
            { RenderGraphBarrier_PixelBuffer, "pixel buffer" },  { RenderGraphBarrier_TextureUpdate, "texture update" },
            { RenderGraphBarrier_Framebuffer, "framebuffer" },
        };
        std::string text;
        for (const auto& [bit, name] : names)
            if (barriers & bit)
                text += (text.empty() ? "" : ", ") + std::string(name);
        return text.empty() ? std::string("-") : text;
    }

    uint32_t RenderGraph::ToGLBarrierBits(uint32_t barriers)
    {
        uint32_t gl = 0;
        if (barriers & RenderGraphBarrier_Storage) gl |= GL_SHADER_STORAGE_BARRIER_BIT;
        if (barriers & RenderGraphBarrier_Image) gl |= GL_SHADER_IMAGE_ACCESS_BARRIER_BIT;
        if (barriers & RenderGraphBarrier_TextureFetch) gl |= GL_TEXTURE_FETCH_BARRIER_BIT;
        if (barriers & RenderGraphBarrier_Uniform) gl |= GL_UNIFORM_BARRIER_BIT;
        if (barriers & RenderGraphBarrier_Command) gl |= GL_COMMAND_BARRIER_BIT;
        if (barriers & RenderGraphBarrier_VertexAttrib) gl |= GL_VERTEX_ATTRIB_ARRAY_BARRIER_BIT;
        if (barriers & RenderGraphBarrier_ElementArray) gl |= GL_ELEMENT_ARRAY_BARRIER_BIT;
        if (barriers & RenderGraphBarrier_BufferUpdate) gl |= GL_BUFFER_UPDATE_BARRIER_BIT;
        if (barriers & RenderGraphBarrier_PixelBuffer) gl |= GL_PIXEL_BUFFER_BARRIER_BIT;
        if (barriers & RenderGraphBarrier_TextureUpdate) gl |= GL_TEXTURE_UPDATE_BARRIER_BIT;
        if (barriers & RenderGraphBarrier_Framebuffer) gl |= GL_FRAMEBUFFER_BARRIER_BIT;
        return gl;
    }

    uint64_t RenderGraph::GetBarrierCounter() { return s_BarrierCounter; }

    // ------------------------------------------------------------------ builder

    RenderGraphResource RenderGraphBuilder::Read(RenderGraphResource resource)
    {
        m_Graph.AddAccess(m_Pass, resource.Index, true, false);
        return resource;
    }

    RenderGraphResource RenderGraphBuilder::Write(RenderGraphResource resource)
    {
        m_Graph.AddAccess(m_Pass, resource.Index, false, true);
        return resource;
    }

    RenderGraphResource RenderGraphBuilder::ReadWrite(RenderGraphResource resource)
    {
        m_Graph.AddAccess(m_Pass, resource.Index, true, true);
        return resource;
    }

    RenderGraphResource RenderGraphBuilder::Read(RenderGraphResource resource, RenderGraphUsage usage)
    {
        m_Graph.AddAccess(m_Pass, resource.Index, true, false, usage);
        return resource;
    }

    RenderGraphResource RenderGraphBuilder::Write(RenderGraphResource resource, RenderGraphUsage usage)
    {
        m_Graph.AddAccess(m_Pass, resource.Index, false, true, usage);
        return resource;
    }

    RenderGraphResource RenderGraphBuilder::ReadWrite(RenderGraphResource resource, RenderGraphUsage usage)
    {
        m_Graph.AddAccess(m_Pass, resource.Index, true, true, usage);
        return resource;
    }

    bool RenderGraphBuilder::IsCompute() const { return m_Graph.m_Passes[m_Pass].Kind == RenderGraphPassKind::Compute; }

    void RenderGraphBuilder::After(RenderGraphPass pass) { m_Graph.m_Passes[m_Pass].ExplicitAfter.push_back(pass.Index); }

    void RenderGraphBuilder::SideEffect() { m_Graph.m_Passes[m_Pass].SideEffect = true; }

    RenderGraphResource RenderGraphBuilder::CreateTarget(std::string_view name, const RenderGraphTargetDesc& desc) { return m_Graph.CreateTarget(name, desc); }

    RenderGraphResource RenderGraphBuilder::CreateBuffer(std::string_view name, const RenderGraphBufferDesc& desc) { return m_Graph.CreateBuffer(name, desc); }

    // ------------------------------------------------------------------ timers

    // Timestamp pairs around every pass, a few frames in flight; a frame whose results are not ready is never waited
    // for (the next execution skips timing when every frame is still pending).
    struct RenderGraph::TimingSlot
    {
        std::string Name;
        RenderGraphPassTiming Timing;
    };

    struct RenderGraph::TimerState
    {
        static constexpr size_t Frames = 4;
        struct Frame
        {
            std::vector<GLuint> Queries;    // 2 per pass
            std::vector<uint32_t> Slots;    // the timing slot of each pass
            uint32_t Count = 0;
            bool Pending = false;
        };
        std::array<Frame, Frames> InFlight;
        std::vector<TimingSlot> Timings;
        int Active = -1;
        bool Checked = false, Supported = false;

        ~TimerState()
        {
            if (s_RendererShutDown)
                return;
            for (Frame& f : InFlight)
                if (!f.Queries.empty())
                    GL::DeleteQueries((GLsizei)f.Queries.size(), f.Queries.data());
        }

        uint32_t Slot(const std::string& name)
        {
            for (uint32_t i = 0; i < Timings.size(); i++)
                if (Timings[i].Name == name)
                    return i;
            Timings.push_back({ name, {} });
            return uint32_t(Timings.size() - 1);
        }

        void Poll()
        {
            for (Frame& f : InFlight)
            {
                if (!f.Pending || f.Count == 0)
                {
                    f.Pending = false;
                    continue;
                }
                GLint ready = 0;
                glGetQueryObjectiv(f.Queries[size_t(f.Count) * 2 - 1], GL_QUERY_RESULT_AVAILABLE, &ready);
                if (!ready)
                    continue;
                for (uint32_t i = 0; i < f.Count; i++)
                {
                    GLuint64 begin = 0, end = 0;
                    glGetQueryObjectui64v(f.Queries[size_t(i) * 2], GL_QUERY_RESULT, &begin);
                    glGetQueryObjectui64v(f.Queries[size_t(i) * 2 + 1], GL_QUERY_RESULT, &end);
                    if (end < begin)
                        continue;
                    RenderGraphPassTiming& t = Timings[f.Slots[i]].Timing;
                    const double ms = double(end - begin) / 1e6;
                    t.LastGPUMilliseconds = ms;
                    t.GPUMilliseconds = t.GPUSamples == 0 ? ms : t.GPUMilliseconds + (ms - t.GPUMilliseconds) * 0.1;
                    t.GPUSamples++;
                }
                f.Pending = false;
            }
        }

        void Begin(uint32_t passes)
        {
            Active = -1;
            if (!Checked)
            {
                Checked = true;
                GLint bits = 0;
                if (glQueryCounter && glGetQueryiv)
                    glGetQueryiv(GL_TIMESTAMP, GL_QUERY_COUNTER_BITS, &bits);
                Supported = bits > 0;
            }
            if (!Supported)
                return;
            Poll();
            if (!GPUProfiler::GetStats().Enabled)
                return;
            for (size_t i = 0; i < InFlight.size(); i++)
                if (!InFlight[i].Pending)
                {
                    Frame& f = InFlight[i];
                    const size_t need = size_t(passes) * 2;
                    if (f.Queries.size() < need)
                    {
                        const size_t old = f.Queries.size();
                        f.Queries.resize(need);
                        GL::GenQueries(GLsizei(need - old), f.Queries.data() + old);
                    }
                    f.Slots.resize(std::max<size_t>(f.Slots.size(), passes));
                    f.Count = 0;
                    Active = int(i);
                    return;
                }
        }

        void PassBegin(uint32_t slot)
        {
            if (Active < 0) return;
            Frame& f = InFlight[size_t(Active)];
            f.Slots[f.Count] = slot;
            glQueryCounter(f.Queries[size_t(f.Count) * 2], GL_TIMESTAMP);
        }

        void PassEnd()
        {
            if (Active < 0) return;
            Frame& f = InFlight[size_t(Active)];
            glQueryCounter(f.Queries[size_t(f.Count) * 2 + 1], GL_TIMESTAMP);
            f.Count++;
        }

        void End()
        {
            if (Active < 0) return;
            InFlight[size_t(Active)].Pending = InFlight[size_t(Active)].Count > 0;
            Active = -1;
        }
    };

    // ------------------------------------------------------------------ graph

    RenderGraph::RenderGraph(std::string name) : m_Name(std::move(name)) {}

    RenderGraph::~RenderGraph()
    {
        for (PhysicalSlot& slot : m_Physical)
            if (slot.Target)
                RenderTargetPool::Release(slot.Target);
        for (PhysicalBufferSlot& slot : m_PhysicalBuffers)
            if (slot.Object)
                RenderBufferPool::Release(slot.Object);
    }

    void RenderGraph::Reset()
    {
        for (uint32_t i = 0; i < m_PassCount; i++)
        {
            PassData& p = m_Passes[i];
            p.Accesses.clear();
            p.ExplicitAfter.clear();
            p.Run.Reset();
            p.SideEffect = false;
            p.Culled = false;
            p.Order = -1;
            p.Kind = RenderGraphPassKind::Graphics;
            p.Barriers = 0;
        }
        for (uint32_t i = 0; i < m_ResourceCount; i++)
        {
            ResourceData& r = m_Resources[i];
            r.Imported.reset();
            r.Bound = nullptr;
            r.Texture = 0;
            r.Buffer = r.BoundBuffer = r.BoundBufferTexture = 0;
        }
        m_PassCount = m_ResourceCount = 0;
        m_Order.clear();
        m_Compiled = false;
        m_Error.clear();
        m_DebugResource.clear();
        m_DataBlock = m_DataOffset = 0;
    }

    void* RenderGraph::AllocateBytes(size_t size, size_t alignment)
    {
        constexpr size_t BlockSize = DataBlockSize;
        for (;;)
        {
            if (m_DataBlock == m_DataBlocks.size())
                m_DataBlocks.push_back(std::make_unique<std::byte[]>(BlockSize));
            const size_t offset = (m_DataOffset + alignment - 1) / alignment * alignment;
            if (offset + size <= BlockSize)
            {
                m_DataOffset = offset + size;
                return m_DataBlocks[m_DataBlock].get() + offset;
            }
            m_DataBlock++;
            m_DataOffset = 0;
        }
    }

    uint32_t RenderGraph::NewPass(std::string_view name)
    {
        if (m_PassCount == m_Passes.size())
            m_Passes.emplace_back();
        PassData& p = m_Passes[m_PassCount];
        p.Name.assign(name);
        p.Accesses.clear();
        p.ExplicitAfter.clear();
        p.SideEffect = false;
        p.Culled = false;
        p.Order = -1;
        p.Kind = RenderGraphPassKind::Graphics;
        p.Barriers = 0;
        return m_PassCount++;
    }

    uint32_t RenderGraph::NewResource(std::string_view name, ResourceKind kind)
    {
        if (m_ResourceCount == m_Resources.size())
            m_Resources.emplace_back();
        ResourceData& r = m_Resources[m_ResourceCount];
        r.Name.assign(name);
        r.Kind = kind;
        r.Desc = {};
        r.Imported.reset();
        r.Texture = 0;
        r.DepthTexture = false;
        r.BufferDesc = {};
        r.Buffer = r.BoundBuffer = r.BoundBufferTexture = 0;
        r.First = r.Last = r.Physical = -1;
        r.Bound = nullptr;
        m_Compiled = false;
        return m_ResourceCount++;
    }

    RenderGraphResource RenderGraph::CreateBuffer(std::string_view name, const RenderGraphBufferDesc& desc)
    {
        const uint32_t index = NewResource(name, ResourceKind::TransientBuffer);
        m_Resources[index].BufferDesc = desc;
        return { index };
    }

    RenderGraphResource RenderGraph::ImportBuffer(std::string_view name, uint32_t buffer, uint32_t texture, const RenderGraphBufferDesc& desc)
    {
        const uint32_t index = NewResource(name, ResourceKind::ImportedBuffer);
        ResourceData& r = m_Resources[index];
        r.BufferDesc = desc;
        r.Buffer = buffer;
        r.Texture = texture;
        return { index };
    }

    RenderGraphResource RenderGraph::CreateTarget(std::string_view name, const RenderGraphTargetDesc& desc)
    {
        const uint32_t index = NewResource(name, ResourceKind::Transient);
        m_Resources[index].Desc = desc;
        return { index };
    }

    RenderGraphResource RenderGraph::Import(std::string_view name, const Ref<Framebuffer>& framebuffer)
    {
        const uint32_t index = NewResource(name, ResourceKind::Framebuffer);
        ResourceData& r = m_Resources[index];
        r.Imported = framebuffer;
        if (framebuffer)
            r.Desc = RenderGraphTargetDesc::FromSpecification(framebuffer->GetSpecification());
        return { index };
    }

    RenderGraphResource RenderGraph::ImportTexture(std::string_view name, uint32_t texture, uint32_t width, uint32_t height, bool depth)
    {
        const uint32_t index = NewResource(name, ResourceKind::Texture);
        ResourceData& r = m_Resources[index];
        r.Texture = texture;
        r.DepthTexture = depth;
        r.Desc = RenderGraphTargetDesc::Color(width, height, depth ? FramebufferTextureFormat::Depth : FramebufferTextureFormat::RGBA16F);
        return { index };
    }

    RenderGraphResource RenderGraph::ImportBoundTarget(std::string_view name, uint32_t width, uint32_t height)
    {
        const uint32_t index = NewResource(name, ResourceKind::BoundTarget);
        m_Resources[index].Desc = RenderGraphTargetDesc::Color(width, height, FramebufferTextureFormat::RGBA8);
        return { index };
    }

    void RenderGraph::AddAccess(uint32_t pass, uint32_t resource, bool read, bool write, RenderGraphUsage usage)
    {
        auto& accesses = m_Passes[pass].Accesses;
        const uint16_t u = uint16_t(usage);
        for (Access& a : accesses)
            if (a.Resource == resource)
            {
                a.Read |= read;
                a.Write |= write;
                if (read) a.ReadUsage |= u;
                if (write) a.WriteUsage |= u;
                return;
            }
        accesses.push_back({ resource, read, write, read ? u : uint16_t(0), write ? u : uint16_t(0) });
    }

    RenderGraphUsage RenderGraph::ResolveUsage(const PassData& pass, uint32_t resource, uint16_t usage, bool write) const
    {
        if (usage)
            return RenderGraphUsage(usage);
        if (pass.Kind == RenderGraphPassKind::Compute)
            return write ? RenderGraphUsage::Storage | RenderGraphUsage::Image
                         : RenderGraphUsage::Storage | RenderGraphUsage::Image | RenderGraphUsage::Texture | RenderGraphUsage::Uniform;
        if (IsBufferKind(m_Resources[resource].Kind))
            return write ? RenderGraphUsage::Transfer
                         : RenderGraphUsage::Texture | RenderGraphUsage::Vertex | RenderGraphUsage::Index | RenderGraphUsage::Indirect |
                               RenderGraphUsage::Uniform | RenderGraphUsage::Transfer;
        return RenderGraphUsage::Attachment | RenderGraphUsage::Texture;
    }

    // The memory barriers: a pass that stores into a resource through a shader (Storage / Image) is followed by one
    // glMemoryBarrier with the bits of every later use of what it stored (the passes after it, until something writes
    // the resource again; a use within the pass itself is its own business). Data still in a buffer at the end of the
    // graph gets the bits of an upload as well (the pool hands the buffer to the next frame's upload) and, imported,
    // of a shader's next read. Right after the writer rather than before each reader: one flush however many passes
    // read the data, before the next passes are queued (a software rasterizer finishes its queued work there).
    void RenderGraph::PlanBarriers()
    {
        const uint32_t r = m_ResourceCount;
        m_Writer.assign(r, -1);
        constexpr uint16_t incoherent = uint16_t(RenderGraphUsage::Storage) | uint16_t(RenderGraphUsage::Image);
        for (uint32_t p : m_Order)
            m_Passes[p].Barriers = 0;
        for (uint32_t p : m_Order)
        {
            PassData& pass = m_Passes[p];
            for (const Access& a : pass.Accesses)
            {
                const int writer = m_Writer[a.Resource];
                if (writer < 0 || writer == int(p))
                    continue;
                uint32_t bits = 0;
                if (a.Read)
                    bits |= GetRenderGraphBarrierBits(ResolveUsage(pass, a.Resource, a.ReadUsage, false));
                if (a.Write)
                    bits |= GetRenderGraphBarrierBits(ResolveUsage(pass, a.Resource, a.WriteUsage, true));
                m_Passes[size_t(writer)].Barriers |= bits;
            }
            for (const Access& a : pass.Accesses)
                if (a.Write)
                    m_Writer[a.Resource] = (uint16_t(ResolveUsage(pass, a.Resource, a.WriteUsage, true)) & incoherent) ? int(p) : -1;
        }
        for (uint32_t i = 0; i < r; i++)
            if (m_Writer[i] >= 0)
                m_Passes[size_t(m_Writer[i])].Barriers |= IsTransientKind(m_Resources[i].Kind)
                                                              ? uint32_t(RenderGraphBarrier_BufferUpdate)
                                                              : uint32_t(RenderGraphBarrier_BufferUpdate | RenderGraphBarrier_Storage);
    }

    bool RenderGraph::Fail(std::string error)
    {
        m_Error = std::move(error);
        m_Order.clear();
        m_Compiled = false;
        return false;
    }

    bool RenderGraph::Compile()
    {
        ZM_PROFILE_SCOPE("Render graph: compile");
        // The editor's intermediate target viewer asks for a target of this graph by name.
        if (m_DebugResource.empty() && RenderGraphDebug::HasView() && RenderGraphDebug::GetViewGraph() == m_Name)
        {
            m_DebugResource = RenderGraphDebug::GetViewResource();
            m_DebugAttachment = RenderGraphDebug::GetViewAttachment();
        }
        m_Error.clear();
        m_Order.clear();
        const uint32_t n = m_PassCount, r = m_ResourceCount;
        if (m_Edges.size() < n) m_Edges.resize(n);
        if (m_Needs.size() < n) m_Needs.resize(n);
        if (m_ReadersSince.size() < r) m_ReadersSince.resize(r);
        if (m_ForwardReaders.size() < r) m_ForwardReaders.resize(r);
        m_InDegree.assign(n, 0);
        m_LastWriter.assign(r, -1);
        m_FirstWriter.assign(r, -1);
        for (uint32_t p = 0; p < n; p++)
        {
            m_Edges[p].clear();
            m_Needs[p].clear();
            m_Passes[p].Culled = true;
            m_Passes[p].Order = -1;
        }
        for (uint32_t i = 0; i < r; i++)
        {
            m_ReadersSince[i].clear();
            m_ForwardReaders[i].clear();
            m_Resources[i].First = m_Resources[i].Last = m_Resources[i].Physical = -1;
        }
        // Validate and find each target's first writer (forward reads bind to it).
        for (uint32_t p = 0; p < n; p++)
        {
            for (const Access& a : m_Passes[p].Accesses)
            {
                if (a.Resource >= r)
                    return Fail(std::format("pass '{}' uses an invalid target handle", m_Passes[p].Name));
                if (a.Write && m_Resources[a.Resource].Kind == ResourceKind::Texture)
                    return Fail(std::format("pass '{}' writes '{}', an imported texture (read only)", m_Passes[p].Name, m_Resources[a.Resource].Name));
                if (a.Write && m_FirstWriter[a.Resource] < 0)
                    m_FirstWriter[a.Resource] = int(p);
            }
            for (uint32_t q : m_Passes[p].ExplicitAfter)
                if (q >= n || q == p)
                    return Fail(std::format("pass '{}' is ordered after an invalid pass", m_Passes[p].Name));
        }
        auto edge = [&](uint32_t from, uint32_t to) {
            m_Edges[from].push_back(to);
            m_InDegree[to]++;
        };
        for (uint32_t p = 0; p < n; p++)
        {
            PassData& pass = m_Passes[p];
            for (const Access& a : pass.Accesses)
            {
                if (!a.Read) continue;
                const int writer = m_LastWriter[a.Resource];
                if (writer >= 0)
                {
                    edge(uint32_t(writer), p);
                    m_Needs[p].push_back(uint32_t(writer));
                }
                else if (IsTransientKind(m_Resources[a.Resource].Kind))
                {
                    // Nothing before it wrote the target: the first writer declared after it must run first.
                    const int first = m_FirstWriter[a.Resource];
                    if (first < 0 || first == int(p))
                        return Fail(std::format("pass '{}' reads '{}', which no pass writes before it", pass.Name, m_Resources[a.Resource].Name));
                    edge(uint32_t(first), p);
                    m_Needs[p].push_back(uint32_t(first));
                    // It reads what that writer leaves: later writers wait for it (added when the writer is reached).
                    m_ForwardReaders[a.Resource].push_back(p);
                    continue;
                }
                m_ReadersSince[a.Resource].push_back(p);
            }
            for (const Access& a : pass.Accesses)
            {
                if (!a.Write) continue;
                const int writer = m_LastWriter[a.Resource];
                if (writer >= 0 && writer != int(p))
                    edge(uint32_t(writer), p);
                for (uint32_t reader : m_ReadersSince[a.Resource])
                    if (reader != p)
                        edge(reader, p);
                m_ReadersSince[a.Resource].clear();
                m_LastWriter[a.Resource] = int(p);
                if (m_FirstWriter[a.Resource] == int(p))
                    for (uint32_t reader : m_ForwardReaders[a.Resource])
                        m_ReadersSince[a.Resource].push_back(reader);
            }
            for (uint32_t q : pass.ExplicitAfter)
                edge(q, p);
        }

        // Topological order (Kahn), the lowest declaration index first among the ready passes.
        m_Stack.clear();
        for (uint32_t p = 0; p < n; p++)
            if (m_InDegree[p] == 0)
                m_Stack.push_back(p);
        std::make_heap(m_Stack.begin(), m_Stack.end(), std::greater<uint32_t>());
        m_SortScratch.clear();
        while (!m_Stack.empty())
        {
            std::pop_heap(m_Stack.begin(), m_Stack.end(), std::greater<uint32_t>());
            const uint32_t p = m_Stack.back();
            m_Stack.pop_back();
            m_SortScratch.push_back(p);
            for (uint32_t next : m_Edges[p])
                if (--m_InDegree[next] == 0)
                {
                    m_Stack.push_back(next);
                    std::push_heap(m_Stack.begin(), m_Stack.end(), std::greater<uint32_t>());
                }
        }
        if (m_SortScratch.size() != n)
        {
            std::string names;
            for (uint32_t p = 0; p < n; p++)
                if (m_InDegree[p] > 0)
                    names += (names.empty() ? "'" : ", '") + m_Passes[p].Name + "'";
            return Fail("the passes depend on each other in a cycle: " + names);
        }

        // Culling: from the passes with results (side effects, imported targets, the debug view) back through what
        // they read.
        m_Stack.clear();
        for (uint32_t p = 0; p < n; p++)
        {
            bool root = m_Passes[p].SideEffect;
            for (const Access& a : m_Passes[p].Accesses)
                if (a.Write && (!IsTransientKind(m_Resources[a.Resource].Kind) ||
                                (!m_DebugResource.empty() && m_Resources[a.Resource].Name == m_DebugResource)))
                    root = true;
            if (root)
            {
                m_Passes[p].Culled = false;
                m_Stack.push_back(p);
            }
        }
        while (!m_Stack.empty())
        {
            const uint32_t p = m_Stack.back();
            m_Stack.pop_back();
            for (uint32_t q : m_Needs[p])
                if (m_Passes[q].Culled)
                {
                    m_Passes[q].Culled = false;
                    m_Stack.push_back(q);
                }
        }
        for (uint32_t p : m_SortScratch)
            if (!m_Passes[p].Culled)
            {
                m_Passes[p].Order = int(m_Order.size());
                m_Order.push_back(p);
            }

        // Lifetimes, then aliasing: transient targets by their first use, each into the first free framebuffer slot
        // of the same description (free: its last user ran before this target's first).
        for (uint32_t p : m_Order)
            for (const Access& a : m_Passes[p].Accesses)
            {
                ResourceData& res = m_Resources[a.Resource];
                const int at = m_Passes[p].Order;
                res.First = res.First < 0 ? at : std::min(res.First, at);
                res.Last = std::max(res.Last, at);
            }
        for (PhysicalSlot& slot : m_Physical)
            if (slot.Target)
                RenderTargetPool::Release(slot.Target);
        m_Physical.clear();
        for (PhysicalBufferSlot& slot : m_PhysicalBuffers)
            if (slot.Object)
                RenderBufferPool::Release(slot.Object);
        m_PhysicalBuffers.clear();
        m_SortScratch.clear();
        for (uint32_t i = 0; i < r; i++)
            if (m_Resources[i].Kind == ResourceKind::Transient && m_Resources[i].First >= 0)
                m_SortScratch.push_back(i);
        std::sort(m_SortScratch.begin(), m_SortScratch.end(), [&](uint32_t a, uint32_t b) {
            return m_Resources[a].First != m_Resources[b].First ? m_Resources[a].First < m_Resources[b].First : a < b;
        });
        for (uint32_t i : m_SortScratch)
        {
            ResourceData& res = m_Resources[i];
            if (res.Desc.Width == 0 || res.Desc.Height == 0 || res.Desc.AttachmentCount == 0)
                return Fail(std::format("the target '{}' has no size or no attachments", res.Name));
            int slot = -1;
            for (size_t s = 0; s < m_Physical.size(); s++)
                if (m_Physical[s].Last < res.First && m_Physical[s].Desc == res.Desc)
                {
                    slot = int(s);
                    break;
                }
            if (slot < 0)
            {
                slot = int(m_Physical.size());
                m_Physical.push_back({ res.Desc, -1, nullptr });
            }
            m_Physical[size_t(slot)].Last = res.Last;
            res.Physical = slot;
        }
        // Transient buffers the same way, into buffer slots of their own.
        m_SortScratch.clear();
        for (uint32_t i = 0; i < r; i++)
            if (m_Resources[i].Kind == ResourceKind::TransientBuffer && m_Resources[i].First >= 0)
                m_SortScratch.push_back(i);
        std::sort(m_SortScratch.begin(), m_SortScratch.end(), [&](uint32_t a, uint32_t b) {
            return m_Resources[a].First != m_Resources[b].First ? m_Resources[a].First < m_Resources[b].First : a < b;
        });
        for (uint32_t i : m_SortScratch)
        {
            ResourceData& res = m_Resources[i];
            if (res.BufferDesc.Bytes == 0)
                return Fail(std::format("the buffer '{}' has no size", res.Name));
            int slot = -1;
            for (size_t s = 0; s < m_PhysicalBuffers.size(); s++)
                if (m_PhysicalBuffers[s].Last < res.First && m_PhysicalBuffers[s].Desc == res.BufferDesc)
                {
                    slot = int(s);
                    break;
                }
            if (slot < 0)
            {
                slot = int(m_PhysicalBuffers.size());
                m_PhysicalBuffers.push_back({ res.BufferDesc, -1, nullptr });
            }
            m_PhysicalBuffers[size_t(slot)].Last = res.Last;
            res.Physical = slot;
        }
        PlanBarriers();
        m_Compiled = true;
        return true;
    }

    bool RenderGraph::Execute()
    {
        if (!m_Compiled && !Compile())
        {
            ZM_CORE_ERROR("Render graph '{}' was not run: {}", m_Name, m_Error);
            return false;
        }
        ZM_PROFILE_SCOPE("Render graph");
        s_RendererShutDown = false; // (running a graph: the renderer is up)
        GLint framebuffer = 0;
        glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &framebuffer);
        m_BoundFramebuffer = uint32_t(framebuffer);
        glGetIntegerv(GL_VIEWPORT, m_BoundViewport);
        if (!m_Timers)
            m_Timers = std::make_unique<TimerState>();
        m_Timers->Begin(uint32_t(m_Order.size()));

        // Every running pass's targets bound to their framebuffers (pooled ones on their first use).
        for (uint32_t i = 0; i < m_ResourceCount; i++)
        {
            ResourceData& res = m_Resources[i];
            res.Bound = res.Kind == ResourceKind::Framebuffer ? res.Imported.get() : nullptr;
            const bool imported = res.Kind == ResourceKind::ImportedBuffer;
            res.BoundBuffer = imported ? res.Buffer : 0;
            res.BoundBufferTexture = imported ? res.Texture : 0;
        }
        RenderGraphContext ctx(*this);
        const RenderGraphResource debug = m_DebugResource.empty() ? RenderGraphResource{} : FindResource(m_DebugResource);
        for (uint32_t p : m_Order)
        {
            PassData& pass = m_Passes[p];
            for (const Access& a : pass.Accesses)
            {
                ResourceData& res = m_Resources[a.Resource];
                if (res.Kind == ResourceKind::TransientBuffer && !res.BoundBuffer)
                {
                    PhysicalBufferSlot& slot = m_PhysicalBuffers[size_t(res.Physical)];
                    if (!slot.Object)
                        slot.Object = RenderBufferPool::Acquire(slot.Desc);
                    res.BoundBuffer = slot.Object->Buffer;
                    res.BoundBufferTexture = slot.Object->Texture;
                    continue;
                }
                if (res.Kind != ResourceKind::Transient || res.Bound)
                    continue;
                PhysicalSlot& slot = m_Physical[size_t(res.Physical)];
                if (!slot.Target)
                    slot.Target = RenderTargetPool::Acquire(slot.Desc);
                res.Bound = slot.Target.get();
            }
            ctx.m_Pass = p;
            const uint32_t timing = m_Timers->Slot(pass.Name);
            const auto start = std::chrono::steady_clock::now();
            m_Timers->PassBegin(timing);
            if (pass.Run)
                pass.Run(ctx);
            if (pass.Barriers && glMemoryBarrier)
            {
                glMemoryBarrier(ToGLBarrierBits(pass.Barriers));
                s_BarrierCounter++;
            }
            m_Timers->PassEnd();
            const double cpu = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
            RenderGraphPassTiming& t = m_Timers->Timings[timing].Timing;
            t.CPUMilliseconds = t.CPUMilliseconds == 0.0 ? cpu : t.CPUMilliseconds + (cpu - t.CPUMilliseconds) * 0.1;
            if (debug.IsValid())
                for (const Access& a : pass.Accesses)
                    if (a.Write && a.Resource == debug.Index)
                        CaptureDebug(a.Resource, p);
        }
        m_Timers->End();
        for (PhysicalSlot& slot : m_Physical)
            if (slot.Target)
            {
                RenderTargetPool::Release(slot.Target);
                slot.Target.reset();
            }
        for (PhysicalBufferSlot& slot : m_PhysicalBuffers)
            if (slot.Object)
            {
                RenderBufferPool::Release(slot.Object);
                slot.Object.reset();
            }
        for (uint32_t i = 0; i < m_ResourceCount; i++)
        {
            m_Resources[i].Bound = nullptr;
            m_Resources[i].BoundBuffer = m_Resources[i].BoundBufferTexture = 0;
        }
        glBindFramebuffer(GL_FRAMEBUFFER, m_BoundFramebuffer);
        glViewport(m_BoundViewport[0], m_BoundViewport[1], m_BoundViewport[2], m_BoundViewport[3]);
        s_FrameCounter++;
        RenderTargetPool::Trim();
        RenderBufferPool::Trim();
        if (RenderGraphDebug::IsCapturing())
        {
            static RenderGraphSnapshot snapshot;
            FillSnapshot(snapshot);
            RenderGraphDebug::Store(snapshot);
        }
        return true;
    }

    void RenderGraph::SetDebugCapture(std::string_view resourceName, uint32_t attachment)
    {
        m_DebugResource.assign(resourceName);
        m_DebugAttachment = attachment;
        m_Compiled = false;
    }

    void RenderGraph::CaptureDebug(uint32_t resource, uint32_t pass)
    {
        ResourceData& res = m_Resources[resource];
        uint32_t texture = 0;
        FramebufferTextureFormat format = FramebufferTextureFormat::None;
        if (res.Kind == ResourceKind::Texture)
        {
            texture = res.Texture;
            format = res.Desc.Attachments[0];
        }
        else if (res.Bound)
        {
            if (m_DebugAttachment == RenderGraphDebug::DepthAttachment)
            {
                texture = res.Bound->GetDepthAttachmentRendererID();
                for (uint32_t i = 0; i < res.Desc.AttachmentCount; i++)
                    if (IsDepth(res.Desc.Attachments[i]))
                        format = res.Desc.Attachments[i];
            }
            else
            {
                texture = res.Bound->GetColorAttachmentRendererID(m_DebugAttachment);
                uint32_t color = 0;
                for (uint32_t i = 0; i < res.Desc.AttachmentCount; i++)
                    if (!IsDepth(res.Desc.Attachments[i]) && color++ == m_DebugAttachment)
                        format = res.Desc.Attachments[i];
            }
        }
        if (texture)
            RenderGraphDebug::Capture(texture, format, res.Desc.Width, res.Desc.Height, m_Passes[pass].Name);
    }

    const std::string& RenderGraph::GetPassName(RenderGraphPass pass) const { return pass.Index < m_PassCount ? m_Passes[pass.Index].Name : s_Empty; }

    const std::string& RenderGraph::GetResourceName(RenderGraphResource resource) const
    {
        return resource.Index < m_ResourceCount ? m_Resources[resource.Index].Name : s_Empty;
    }

    RenderGraphPass RenderGraph::FindPass(std::string_view name) const
    {
        for (uint32_t i = 0; i < m_PassCount; i++)
            if (m_Passes[i].Name == name)
                return { i };
        return {};
    }

    RenderGraphResource RenderGraph::FindResource(std::string_view name) const
    {
        for (uint32_t i = 0; i < m_ResourceCount; i++)
            if (m_Resources[i].Name == name)
                return { i };
        return {};
    }

    bool RenderGraph::IsCulled(RenderGraphPass pass) const { return pass.Index >= m_PassCount || m_Passes[pass.Index].Culled; }

    RenderGraphPassKind RenderGraph::GetPassKind(RenderGraphPass pass) const
    {
        return pass.Index < m_PassCount ? m_Passes[pass.Index].Kind : RenderGraphPassKind::Graphics;
    }

    uint32_t RenderGraph::GetBarriers(RenderGraphPass pass) const
    {
        return pass.Index < m_PassCount && !m_Passes[pass.Index].Culled ? m_Passes[pass.Index].Barriers : 0u;
    }

    int RenderGraph::GetPhysicalIndex(RenderGraphResource resource) const
    {
        return resource.Index < m_ResourceCount ? m_Resources[resource.Index].Physical : -1;
    }

    std::pair<int, int> RenderGraph::GetLifetime(RenderGraphResource resource) const
    {
        if (resource.Index >= m_ResourceCount)
            return { -1, -1 };
        return { m_Resources[resource.Index].First, m_Resources[resource.Index].Last };
    }

    const RenderGraphTargetDesc& RenderGraph::GetDesc(RenderGraphResource resource) const
    {
        static const RenderGraphTargetDesc s_None;
        return resource.Index < m_ResourceCount ? m_Resources[resource.Index].Desc : s_None;
    }

    bool RenderGraph::IsBoundTarget(RenderGraphResource resource) const
    {
        return resource.Index < m_ResourceCount && m_Resources[resource.Index].Kind == ResourceKind::BoundTarget;
    }

    bool RenderGraph::IsImported(RenderGraphResource resource) const
    {
        return resource.Index < m_ResourceCount && !IsTransientKind(m_Resources[resource.Index].Kind);
    }

    bool RenderGraph::IsBuffer(RenderGraphResource resource) const
    {
        return resource.Index < m_ResourceCount && IsBufferKind(m_Resources[resource.Index].Kind);
    }

    const RenderGraphBufferDesc& RenderGraph::GetBufferDesc(RenderGraphResource resource) const
    {
        static const RenderGraphBufferDesc s_None;
        return resource.Index < m_ResourceCount ? m_Resources[resource.Index].BufferDesc : s_None;
    }

    RenderGraphPassTiming RenderGraph::GetTiming(std::string_view passName) const
    {
        if (m_Timers)
            for (const TimingSlot& s : m_Timers->Timings)
                if (s.Name == passName)
                    return s.Timing;
        return {};
    }

    void RenderGraph::FillSnapshot(RenderGraphSnapshot& out) const
    {
        out.Name = m_Name;
        out.Frame = s_FrameCounter;
        out.Passes.resize(m_PassCount);
        out.Resources.resize(m_ResourceCount);
        out.GPUMilliseconds = out.CPUMilliseconds = 0.0;
        out.ComputePasses = out.BarrierPasses = 0;
        for (uint32_t i = 0; i < m_PassCount; i++)
        {
            const PassData& p = m_Passes[i];
            RenderGraphSnapshot::Pass& s = out.Passes[i];
            s.Name = p.Name;
            s.Culled = p.Culled;
            s.SideEffect = p.SideEffect;
            s.Compute = p.Kind == RenderGraphPassKind::Compute;
            s.Barriers = p.Culled ? 0u : p.Barriers;
            s.Order = p.Order;
            s.Reads.clear();
            s.Writes.clear();
            for (const Access& a : p.Accesses)
            {
                if (a.Read) s.Reads.push_back(a.Resource);
                if (a.Write) s.Writes.push_back(a.Resource);
            }
            s.Timing = p.Culled ? RenderGraphPassTiming{} : GetTiming(p.Name);
            out.ComputePasses += !p.Culled && s.Compute ? 1u : 0u;
            out.BarrierPasses += s.Barriers ? 1u : 0u;
            out.GPUMilliseconds += s.Timing.GPUMilliseconds;
            out.CPUMilliseconds += s.Timing.CPUMilliseconds;
        }
        out.TransientBytes = out.UnaliasedBytes = 0;
        for (uint32_t i = 0; i < m_ResourceCount; i++)
        {
            const ResourceData& r = m_Resources[i];
            RenderGraphSnapshot::Resource& s = out.Resources[i];
            s.Name = r.Name;
            s.Desc = r.Desc;
            s.Buffer = IsBufferKind(r.Kind);
            s.BufferDesc = r.BufferDesc;
            s.Imported = !IsTransientKind(r.Kind);
            s.Physical = r.Physical;
            s.FirstPass = r.First;
            s.LastPass = r.Last;
            s.Bytes = s.Buffer ? r.BufferDesc.Bytes : r.Desc.GetBytes();
            if (!s.Imported && r.First >= 0)
                out.UnaliasedBytes += s.Bytes;
        }
        out.PhysicalTargets = uint32_t(m_Physical.size());
        for (const PhysicalSlot& slot : m_Physical)
            out.TransientBytes += slot.Desc.GetBytes();
        out.PhysicalBuffers = uint32_t(m_PhysicalBuffers.size());
        for (const PhysicalBufferSlot& slot : m_PhysicalBuffers)
            out.TransientBytes += slot.Desc.Bytes;
    }

    uint64_t RenderGraph::GetFrameCounter() { return s_FrameCounter; }

    // ------------------------------------------------------------------ context

    void RenderGraphContext::Check(RenderGraphResource resource, bool write) const
    {
        if (resource.Index >= m_Graph.m_ResourceCount)
        {
            ZM_CORE_ERROR("Render graph '{}', pass '{}': an invalid target handle", m_Graph.m_Name, m_Graph.m_Passes[m_Pass].Name);
            return;
        }
        for (const RenderGraph::Access& a : m_Graph.m_Passes[m_Pass].Accesses)
            if (a.Resource == resource.Index && (write ? a.Write : (a.Read || a.Write)))
                return;
        static uint64_t s_Reported = UINT64_MAX;
        if (s_Reported != RenderGraph::GetFrameCounter())
        {
            s_Reported = RenderGraph::GetFrameCounter();
            ZM_CORE_ERROR("Render graph '{}': pass '{}' uses '{}' without declaring it", m_Graph.m_Name, m_Graph.m_Passes[m_Pass].Name,
                          m_Graph.m_Resources[resource.Index].Name);
        }
    }

    Framebuffer* RenderGraphContext::GetFramebuffer(RenderGraphResource resource) const
    {
        Check(resource, false);
        return resource.Index < m_Graph.m_ResourceCount ? m_Graph.m_Resources[resource.Index].Bound : nullptr;
    }

    uint32_t RenderGraphContext::GetTexture(RenderGraphResource resource, uint32_t attachment) const
    {
        Check(resource, false);
        if (resource.Index >= m_Graph.m_ResourceCount)
            return 0;
        const auto& r = m_Graph.m_Resources[resource.Index];
        if (r.Kind == RenderGraph::ResourceKind::Texture)
            return r.Texture;
        return r.Bound ? r.Bound->GetColorAttachmentRendererID(attachment) : 0;
    }

    uint32_t RenderGraphContext::GetDepthTexture(RenderGraphResource resource) const
    {
        Check(resource, false);
        if (resource.Index >= m_Graph.m_ResourceCount)
            return 0;
        const auto& r = m_Graph.m_Resources[resource.Index];
        if (r.Kind == RenderGraph::ResourceKind::Texture)
            return r.DepthTexture ? r.Texture : 0;
        return r.Bound ? r.Bound->GetDepthAttachmentRendererID() : 0;
    }

    uint32_t RenderGraphContext::GetWidth(RenderGraphResource resource) const { return m_Graph.GetDesc(resource).Width; }
    uint32_t RenderGraphContext::GetHeight(RenderGraphResource resource) const { return m_Graph.GetDesc(resource).Height; }

    void RenderGraphContext::BindTarget(RenderGraphResource resource) const
    {
        Check(resource, true);
        if (resource.Index >= m_Graph.m_ResourceCount)
            return;
        const auto& r = m_Graph.m_Resources[resource.Index];
        if (RenderGraph::IsBufferKind(r.Kind))
        {
            ZM_CORE_ERROR("Render graph '{}', pass '{}': '{}' is a buffer, not a target", m_Graph.m_Name, m_Graph.m_Passes[m_Pass].Name, r.Name);
            return;
        }
        if (r.Kind == RenderGraph::ResourceKind::BoundTarget)
        {
            glBindFramebuffer(GL_FRAMEBUFFER, m_Graph.m_BoundFramebuffer);
            glViewport(m_Graph.m_BoundViewport[0], m_Graph.m_BoundViewport[1], m_Graph.m_BoundViewport[2], m_Graph.m_BoundViewport[3]);
        }
        else if (r.Bound)
            r.Bound->Bind();
    }

    const std::string& RenderGraphContext::GetPassName() const { return m_Graph.m_Passes[m_Pass].Name; }

    uint32_t RenderGraphContext::GetBuffer(RenderGraphResource resource) const
    {
        Check(resource, false);
        return resource.Index < m_Graph.m_ResourceCount ? m_Graph.m_Resources[resource.Index].BoundBuffer : 0;
    }

    uint32_t RenderGraphContext::GetBufferTexture(RenderGraphResource resource) const
    {
        Check(resource, false);
        return resource.Index < m_Graph.m_ResourceCount ? m_Graph.m_Resources[resource.Index].BoundBufferTexture : 0;
    }

    void RenderGraphContext::UploadBuffer(RenderGraphResource resource, const void* data, uint64_t bytes) const
    {
        Check(resource, true);
        if (resource.Index >= m_Graph.m_ResourceCount || !data || bytes == 0)
            return;
        const auto& r = m_Graph.m_Resources[resource.Index];
        if (!r.BoundBuffer)
            return;
        bytes = std::min(bytes, r.BufferDesc.Bytes);
        GLint previous = 0;
        glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &previous);
        glBindBuffer(GL_ARRAY_BUFFER, r.BoundBuffer);
        glBufferSubData(GL_ARRAY_BUFFER, 0, GLsizeiptr(bytes), data);
        glBindBuffer(GL_ARRAY_BUFFER, GLuint(previous));
    }

    // ------------------------------------------------------------------ pool

    namespace {
        struct PoolEntry
        {
            RenderGraphTargetDesc Desc;
            Ref<Framebuffer> Target;
            uint64_t LastUsed = 0;
            bool InUse = false;
        };
        std::vector<PoolEntry>& Pool()
        {
            static std::vector<PoolEntry> s_Pool;
            return s_Pool;
        }
        uint64_t s_PoolCreated = 0, s_PoolReused = 0;
    }

    Ref<Framebuffer> RenderTargetPool::Acquire(const RenderGraphTargetDesc& desc)
    {
        for (PoolEntry& e : Pool())
            if (!e.InUse && e.Desc == desc)
            {
                e.InUse = true;
                e.LastUsed = s_FrameCounter;
                s_PoolReused++;
                return e.Target;
            }
        PoolEntry& e = Pool().emplace_back();
        e.Desc = desc;
        e.Target = Framebuffer::Create(desc.ToSpecification());
        e.InUse = true;
        e.LastUsed = s_FrameCounter;
        s_PoolCreated++;
        return e.Target;
    }

    void RenderTargetPool::Release(const Ref<Framebuffer>& framebuffer)
    {
        for (PoolEntry& e : Pool())
            if (e.Target == framebuffer)
            {
                e.InUse = false;
                e.LastUsed = s_FrameCounter;
                return;
            }
    }

    void RenderTargetPool::Trim(uint64_t maxAge)
    {
        auto& pool = Pool();
        pool.erase(std::remove_if(pool.begin(), pool.end(), [&](const PoolEntry& e) { return !e.InUse && s_FrameCounter - e.LastUsed > maxAge; }), pool.end());
    }

    void RenderTargetPool::Clear() { Pool().clear(); }

    RenderTargetPool::Stats RenderTargetPool::GetStats()
    {
        Stats s;
        for (const PoolEntry& e : Pool())
        {
            s.Framebuffers++;
            s.InUse += e.InUse ? 1 : 0;
            s.Bytes += e.Desc.GetBytes();
        }
        s.Created = s_PoolCreated;
        s.Reused = s_PoolReused;
        return s;
    }

    // ------------------------------------------------------------------ buffer pool

    RenderGraphBufferObject::~RenderGraphBufferObject()
    {
        if (s_RendererShutDown)
            return;
        if (Texture)
            GL::DeleteTextures(1, &Texture);
        if (Buffer)
            GL::DeleteBuffers(1, &Buffer);
    }

    void RenderGraphBufferObject::Upload(const void* data, uint64_t bytes)
    {
        if (!Buffer || !data || bytes == 0)
            return;
        GLint previous = 0;
        glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &previous);
        glBindBuffer(GL_ARRAY_BUFFER, Buffer);
        glBufferSubData(GL_ARRAY_BUFFER, 0, GLsizeiptr(std::min(bytes, Desc.Bytes)), data);
        glBindBuffer(GL_ARRAY_BUFFER, GLuint(previous));
    }

    namespace {
        struct BufferPoolEntry
        {
            Ref<RenderGraphBufferObject> Object;
            uint64_t LastUsed = 0;
            bool InUse = false;
        };
        std::vector<BufferPoolEntry>& BufferPool()
        {
            static std::vector<BufferPoolEntry> s_Pool;
            return s_Pool;
        }
        uint64_t s_BufferPoolCreated = 0, s_BufferPoolReused = 0;

        GLenum BufferTextureFormat(RenderGraphBufferFormat format)
        {
            switch (format)
            {
                case RenderGraphBufferFormat::RGBA32UI: return GL_RGBA32UI;
                case RenderGraphBufferFormat::RGBA32F:  return GL_RGBA32F;
                case RenderGraphBufferFormat::R32F:     return GL_R32F;
                default:                                return GL_NONE;
            }
        }
    }

    Ref<RenderGraphBufferObject> RenderBufferPool::Acquire(const RenderGraphBufferDesc& desc)
    {
        for (BufferPoolEntry& e : BufferPool())
            if (!e.InUse && e.Object->Desc == desc)
            {
                e.InUse = true;
                e.LastUsed = s_FrameCounter;
                s_BufferPoolReused++;
                return e.Object;
            }
        BufferPoolEntry& e = BufferPool().emplace_back();
        e.Object = CreateRef<RenderGraphBufferObject>();
        e.Object->Desc = desc;
        GL::GenBuffers(1, &e.Object->Buffer);
        GLint previous = 0;
        glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &previous);
        glBindBuffer(GL_ARRAY_BUFFER, e.Object->Buffer);
        glBufferData(GL_ARRAY_BUFFER, GLsizeiptr(desc.Bytes), nullptr, GL_STREAM_DRAW);
        glBindBuffer(GL_ARRAY_BUFFER, GLuint(previous));
        if (const GLenum format = BufferTextureFormat(desc.Format); format != GL_NONE)
        {
            GLint active = 0, bound = 0;
            glGetIntegerv(GL_ACTIVE_TEXTURE, &active);
            glActiveTexture(GL_TEXTURE0);
            glGetIntegerv(GL_TEXTURE_BINDING_BUFFER, &bound);
            GL::GenTextures(1, &e.Object->Texture);
            glBindTexture(GL_TEXTURE_BUFFER, e.Object->Texture);
            glTexBuffer(GL_TEXTURE_BUFFER, format, e.Object->Buffer);
            glBindTexture(GL_TEXTURE_BUFFER, GLuint(bound));
            glActiveTexture(GLenum(active));
        }
        e.InUse = true;
        e.LastUsed = s_FrameCounter;
        s_BufferPoolCreated++;
        return e.Object;
    }

    void RenderBufferPool::Release(const Ref<RenderGraphBufferObject>& buffer)
    {
        for (BufferPoolEntry& e : BufferPool())
            if (e.Object == buffer)
            {
                e.InUse = false;
                e.LastUsed = s_FrameCounter;
                return;
            }
    }

    void RenderBufferPool::Trim(uint64_t maxAge)
    {
        auto& pool = BufferPool();
        pool.erase(std::remove_if(pool.begin(), pool.end(), [&](const BufferPoolEntry& e) { return !e.InUse && s_FrameCounter - e.LastUsed > maxAge; }),
                   pool.end());
    }

    void RenderBufferPool::Clear() { BufferPool().clear(); }

    RenderBufferPool::Stats RenderBufferPool::GetStats()
    {
        Stats s;
        for (const BufferPoolEntry& e : BufferPool())
        {
            s.Buffers++;
            s.InUse += e.InUse ? 1 : 0;
            s.Bytes += e.Object->Desc.Bytes;
        }
        s.Created = s_BufferPoolCreated;
        s.Reused = s_BufferPoolReused;
        return s;
    }

    // ------------------------------------------------------------------ debug view

    namespace {
        struct DebugState
        {
            bool Capturing = false;
            std::vector<RenderGraphSnapshot> Snapshots;
            std::string Graph, Resource, Pass;
            uint32_t Attachment = 0;
            RenderGraphDebug::ViewMode Mode = RenderGraphDebug::ViewMode::Auto;
            float Exposure = 1.0f;
            Ref<Framebuffer> Picture;
            Ref<Shader> FloatView, IntView;
            uint64_t Frame = 0;
        };
        DebugState& Debug()
        {
            static DebugState s;
            return s;
        }

        const char* s_ViewVS = R"(#version 410 core
out vec2 v_UV;
void main()
{
    vec2 pos = vec2((gl_VertexID << 1) & 2, gl_VertexID & 2);
    v_UV = pos;
    gl_Position = vec4(pos * 2.0 - 1.0, 0.0, 1.0);
}
)";
        // Mode: 0 colour (HDR: Reinhard after the exposure; RGBA8, exposure 0: as it is), 1 alpha, 2 motion (RG x 50 around grey), 3 depth.
        const char* s_ViewFloatFS = R"(#version 410 core
in vec2 v_UV;
layout(location = 0) out vec4 o_Color;
uniform sampler2D u_Source;
uniform int u_Mode;
uniform float u_Exposure;
void main()
{
    vec4 c = texture(u_Source, v_UV);
    vec3 rgb;
    if (u_Mode == 1) rgb = vec3(c.a);
    else if (u_Mode == 2) rgb = vec3(clamp(c.rg * 50.0 + 0.5, 0.0, 1.0), c.a > 0.5 ? 1.0 : 0.0);
    else if (u_Mode == 3) rgb = vec3(pow(clamp(1.0 - c.r, 0.0, 1.0), 0.25));
    else if (u_Exposure <= 0.0)
        rgb = clamp(c.rgb, 0.0, 1.0); // an 8-bit picture: as it is
    else
    {
        vec3 v = max(c.rgb * u_Exposure, vec3(0.0));
        rgb = pow(v / (1.0 + v), vec3(1.0 / 2.2));
    }
    o_Color = vec4(rgb, 1.0);
}
)";
        const char* s_ViewIntFS = R"(#version 410 core
in vec2 v_UV;
layout(location = 0) out vec4 o_Color;
uniform isampler2D u_Source;
void main()
{
    int id = texture(u_Source, v_UV).r;
    if (id < 0) { o_Color = vec4(0.0, 0.0, 0.0, 1.0); return; }
    uint h = uint(id) * 2654435761u;
    o_Color = vec4(float((h >> 8) & 255u) / 255.0, float((h >> 16) & 255u) / 255.0, float((h >> 24) & 255u) / 255.0, 1.0) * 0.8 + 0.2;
}
)";
    }

    void RenderGraphDebug::SetCapturing(bool capturing) { Debug().Capturing = capturing; }
    bool RenderGraphDebug::IsCapturing() { return Debug().Capturing; }
    const std::vector<RenderGraphSnapshot>& RenderGraphDebug::GetSnapshots() { return Debug().Snapshots; }

    const RenderGraphSnapshot* RenderGraphDebug::FindSnapshot(std::string_view graphName)
    {
        for (const RenderGraphSnapshot& s : Debug().Snapshots)
            if (s.Name == graphName)
                return &s;
        return nullptr;
    }

    void RenderGraphDebug::Store(const RenderGraphSnapshot& snapshot)
    {
        for (RenderGraphSnapshot& s : Debug().Snapshots)
            if (s.Name == snapshot.Name)
            {
                s = snapshot;
                return;
            }
        Debug().Snapshots.push_back(snapshot);
    }

    void RenderGraphDebug::SetView(std::string graph, std::string resource, uint32_t attachment, ViewMode mode, float exposure)
    {
        DebugState& d = Debug();
        if (d.Graph != graph || d.Resource != resource || d.Attachment != attachment)
            d.Frame = 0;
        d.Graph = std::move(graph);
        d.Resource = std::move(resource);
        d.Attachment = attachment;
        d.Mode = mode;
        d.Exposure = exposure;
    }

    void RenderGraphDebug::ClearView()
    {
        DebugState& d = Debug();
        d.Graph.clear();
        d.Resource.clear();
        d.Pass.clear();
        d.Frame = 0;
    }

    bool RenderGraphDebug::HasView() { return !Debug().Resource.empty(); }
    const std::string& RenderGraphDebug::GetViewGraph() { return Debug().Graph; }
    const std::string& RenderGraphDebug::GetViewResource() { return Debug().Resource; }
    uint32_t RenderGraphDebug::GetViewAttachment() { return Debug().Attachment; }
    RenderGraphDebug::ViewMode RenderGraphDebug::GetViewMode() { return Debug().Mode; }
    float RenderGraphDebug::GetViewExposure() { return Debug().Exposure; }
    uint32_t RenderGraphDebug::GetViewTexture()
    {
        return Debug().Picture && Debug().Frame ? Debug().Picture->GetColorAttachmentRendererID(0) : 0;
    }
    uint32_t RenderGraphDebug::GetViewWidth() { return Debug().Picture ? Debug().Picture->GetSpecification().Width : 0; }
    uint32_t RenderGraphDebug::GetViewHeight() { return Debug().Picture ? Debug().Picture->GetSpecification().Height : 0; }
    const std::string& RenderGraphDebug::GetViewPass() { return Debug().Pass; }
    uint64_t RenderGraphDebug::GetViewFrame() { return Debug().Frame; }

    void RenderGraphDebug::Capture(uint32_t texture, FramebufferTextureFormat format, uint32_t width, uint32_t height, const std::string& pass)
    {
        DebugState& d = Debug();
        if (!texture || width == 0 || height == 0)
            return;
        const bool integer = format == FramebufferTextureFormat::RED_INTEGER;
        Ref<Shader>& shader = integer ? d.IntView : d.FloatView;
        if (!shader)
            shader = Shader::Create(integer ? "RenderGraph_ViewID" : "RenderGraph_View", s_ViewVS, integer ? s_ViewIntFS : s_ViewFloatFS);
        if (!shader || !shader->IsValid())
            return;
        const uint32_t w = std::min(width, 2048u), h = std::min(height, 2048u);
        if (!d.Picture)
        {
            FramebufferSpecification spec;
            spec.Width = w;
            spec.Height = h;
            spec.Attachments = { FramebufferTextureFormat::RGBA8 };
            d.Picture = Framebuffer::Create(spec);
        }
        else if (d.Picture->GetSpecification().Width != w || d.Picture->GetSpecification().Height != h)
            d.Picture->Resize(w, h);

        // Whatever the passes left bound and enabled stays as it was.
        GLint framebuffer = 0, viewport[4] = {}, program = 0, active = 0, bound = 0;
        glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &framebuffer);
        glGetIntegerv(GL_VIEWPORT, viewport);
        glGetIntegerv(GL_CURRENT_PROGRAM, &program);
        glGetIntegerv(GL_ACTIVE_TEXTURE, &active);
        glActiveTexture(GL_TEXTURE0);
        glGetIntegerv(GL_TEXTURE_BINDING_2D, &bound);
        const GLboolean blend = glIsEnabled(GL_BLEND), depth = glIsEnabled(GL_DEPTH_TEST), cull = glIsEnabled(GL_CULL_FACE),
                        scissor = glIsEnabled(GL_SCISSOR_TEST);
        GLboolean mask[4] = {};
        glGetBooleanv(GL_COLOR_WRITEMASK, mask);
        glDisable(GL_BLEND);
        glDisable(GL_DEPTH_TEST);
        glDisable(GL_CULL_FACE);
        glDisable(GL_SCISSOR_TEST);
        glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        d.Picture->Bind();
        shader->Bind();
        shader->SetInt("u_Source", 0);
        int mode = 0;
        if (format == FramebufferTextureFormat::DEPTH24STENCIL8 || format == FramebufferTextureFormat::DEPTH32F || format == FramebufferTextureFormat::R32F)
            mode = 3;
        else if (d.Mode == ViewMode::Alpha)
            mode = 1;
        else if (d.Mode == ViewMode::Motion)
            mode = 2;
        if (!integer)
        {
            shader->SetInt("u_Mode", mode);
            shader->SetFloat("u_Exposure", format == FramebufferTextureFormat::RGBA8 ? 0.0f : d.Exposure);
        }
        glBindTexture(GL_TEXTURE_2D, texture);
        GLint compare = GL_NONE;
        if (mode == 3)
        {
            glGetTexParameteriv(GL_TEXTURE_2D, GL_TEXTURE_COMPARE_MODE, &compare);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_COMPARE_MODE, GL_NONE);
        }
        RenderCommand::DrawArrays(3);
        if (mode == 3)
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_COMPARE_MODE, compare);
        glBindTexture(GL_TEXTURE_2D, GLuint(bound));
        glActiveTexture(GLenum(active));
        glUseProgram(GLuint(program));
        glColorMask(mask[0], mask[1], mask[2], mask[3]);
        if (blend) glEnable(GL_BLEND);
        if (depth) glEnable(GL_DEPTH_TEST);
        if (cull) glEnable(GL_CULL_FACE);
        if (scissor) glEnable(GL_SCISSOR_TEST);
        glBindFramebuffer(GL_FRAMEBUFFER, GLuint(framebuffer));
        glViewport(viewport[0], viewport[1], viewport[2], viewport[3]);
        d.Pass = pass;
        d.Frame = RenderGraph::GetFrameCounter() + 1;
    }

    void RenderGraphDebug::Shutdown()
    {
        s_RendererShutDown = true;
        DebugState& d = Debug();
        d.Picture.reset();
        d.FloatView.reset();
        d.IntView.reset();
        d.Snapshots.clear();
        RenderTargetPool::Clear();
        RenderBufferPool::Clear();
    }

}
