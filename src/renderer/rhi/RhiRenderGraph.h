#ifndef MECRAFT_RHI_RENDER_GRAPH_H
#define MECRAFT_RHI_RENDER_GRAPH_H

#include "renderer/rhi/RhiHandles.h"
#include "renderer/rhi/RhiResources.h"
#include "renderer/rhi/RhiTypes.h"

#include <cstdint>
#include <functional>
#include <limits>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

class RhiCommandList;
class RhiCommandListPool;
class RhiDevice;
class ThreadPool;

inline constexpr uint32_t kRgInvalidPassIndex = std::numeric_limits<uint32_t>::max();

/// Bounds the number of compiled passes recorded in one queue submission.
/// Keeping command replay bounded prevents a frame graph from producing an
/// unbounded backend command stream while preserving the graph's dependency
/// ordering between adjacent same-queue batches.
inline constexpr uint32_t kRgMaxPassesPerSubmissionBatch = 8u;

struct RgTextureHandle {
    uint32_t index = 0u;
    uint32_t generation = 0u;

    [[nodiscard]] constexpr bool isValid() const { return index != 0u && generation != 0u; }
};

struct RgBufferHandle {
    uint32_t index = 0u;
    uint32_t generation = 0u;

    [[nodiscard]] constexpr bool isValid() const { return index != 0u && generation != 0u; }
};

struct RgPassHandle {
    uint32_t index = 0u;
    uint32_t generation = 0u;

    [[nodiscard]] constexpr bool isValid() const { return index != 0u && generation != 0u; }
};

enum class RgPassType { Graphics, Compute, Copy, External };

enum class RgAccessType { Read, Write, ReadWrite };

enum class RgCompileError {
    None,
    EmptyName,
    InvalidTextureHandle,
    InvalidBufferHandle,
    InvalidPassHandle,
    DuplicateResourceAccess,
    InvalidTextureAccess,
    InvalidBufferAccess,
    ReadBeforeWrite,
    MissingExecuteCallback,
    CyclicDependency
};

enum class RgExecuteError {
    None,
    NotCompiled,
    DeviceMismatch,
    ResourceCreationFailed,
    TextureAliasingFailed,
    CommandListUnavailable,
    CommandRecordingFailed,
    PassExecutionFailed,
    SubmissionFailed,
    TimestampUnsupported,
    TimestampQueryFailed
};

enum class RgTimingPollResult { Unavailable, Available, Error };

struct RgTextureSubresourceRange {
    uint32_t baseMip = 0u;
    uint32_t mipCount = kRhiRemainingMipLevels;
    uint32_t baseLayer = 0u;
    uint32_t layerCount = kRhiRemainingArrayLayers;
    RhiTextureAspectFlags aspect = 0u;
};

struct RgBufferRange {
    uint64_t offset = 0u;
    uint64_t size = kRhiWholeSize;
};

struct RgImportedTextureDesc {
    const char* name = nullptr;
    RhiTextureHandle texture;
    RhiTextureDesc desc;
    RhiResourceState initialState = RhiResourceState::Undefined;
    RhiResourceState finalState = RhiResourceState::Undefined;
    RhiTextureViewHandle defaultView;
    RhiQueueType initialQueue = RhiQueueType::Graphics;
    RhiQueueType finalQueue = RhiQueueType::Graphics;
};

struct RgTransientTextureDesc {
    const char* name = nullptr;
    RhiTextureDesc desc;
    RhiResourceState finalState = RhiResourceState::Undefined;
};

struct RgImportedBufferDesc {
    const char* name = nullptr;
    RhiBufferHandle buffer;
    RhiBufferDesc desc;
    RhiResourceState initialState = RhiResourceState::Undefined;
    RhiResourceState finalState = RhiResourceState::Undefined;
    RhiQueueType initialQueue = RhiQueueType::Graphics;
    RhiQueueType finalQueue = RhiQueueType::Graphics;
};

struct RgTransientBufferDesc {
    const char* name = nullptr;
    RhiBufferDesc desc;
    RhiResourceState finalState = RhiResourceState::Undefined;
};

struct RgPassDesc {
    const char* name = nullptr;
    RgPassType type = RgPassType::Graphics;
    RhiQueueType queue = RhiQueueType::Graphics;
    /// Declares the execute callback safe to record from a worker thread: it
    /// must not mutate CPU state shared with other passes and may only reach
    /// the device through thread-safe entry points. Batches containing any
    /// pass without this flag always record on the calling thread.
    bool threadSafeRecord = false;
};

struct RgTextureAccess {
    RgTextureHandle texture;
    RgAccessType access = RgAccessType::Read;
    RhiResourceState state = RhiResourceState::ShaderRead;
    RgTextureSubresourceRange range;
};

struct RgBufferAccess {
    RgBufferHandle buffer;
    RgAccessType access = RgAccessType::Read;
    RhiResourceState state = RhiResourceState::StorageBuffer;
    RgBufferRange range;
};

struct RgTextureBarrierPlan {
    RgTextureHandle texture;
    RhiResourceState oldState = RhiResourceState::Undefined;
    RhiResourceState newState = RhiResourceState::Undefined;
    RgTextureSubresourceRange range;
    RhiQueueType sourceQueue = RhiQueueType::Graphics;
    RhiQueueType destinationQueue = RhiQueueType::Graphics;
    uint32_t sourcePass = kRgInvalidPassIndex;
};

struct RgBufferBarrierPlan {
    RgBufferHandle buffer;
    RhiResourceState oldState = RhiResourceState::Undefined;
    RhiResourceState newState = RhiResourceState::Undefined;
    RgBufferRange range;
    RhiQueueType sourceQueue = RhiQueueType::Graphics;
    RhiQueueType destinationQueue = RhiQueueType::Graphics;
    uint32_t sourcePass = kRgInvalidPassIndex;
};

struct RgResourceLifetime {
    uint32_t firstPass = 0u;
    uint32_t lastPass = 0u;
    bool used = false;
    /// True while every access to the resource runs on the graphics queue;
    /// only such transients may alias shared memory (cross-queue overlap is
    /// not ordered by the in-batch barrier chain).
    bool graphicsOnly = true;
};

/// Per-frame transient memory accounting for the aliasing allocator.
struct RgTransientMemoryStats {
    /// Bytes the transients claimed this frame would need as dedicated images.
    uint64_t aliasedRequestBytes = 0u;
    /// Bytes of the shared pages those claims actually landed on.
    uint64_t aliasedPageBytes = 0u;
    /// Total bytes allocated across all live shared pages.
    uint64_t totalPageBytes = 0u;
    uint32_t pageCount = 0u;
    uint32_t aliasedTextureCount = 0u;
};

struct RgCompiledPass {
    RgPassHandle handle;
    std::string name;
    RgPassType type = RgPassType::Graphics;
    RhiQueueType queue = RhiQueueType::Graphics;
    /// Mirrors RgPassDesc::threadSafeRecord for batch scheduling decisions.
    bool threadSafeRecord = false;
    std::vector<uint32_t> dependencies;
    std::vector<RgTextureBarrierPlan> textureBarriers;
    std::vector<RgBufferBarrierPlan> bufferBarriers;
    std::vector<RgTextureBarrierPlan> releaseTextureBarriers;
    std::vector<RgBufferBarrierPlan> releaseBufferBarriers;
};

struct RgCompileResult {
    RgCompileError error = RgCompileError::None;
    std::string message;

    [[nodiscard]] bool succeeded() const { return error == RgCompileError::None; }
};

struct RgSubmissionBatchPlan {
    /// Logical queue that records and executes all passes in this batch.
    RhiQueueType queue = RhiQueueType::Graphics;
    /// Compiled pass indices recorded into the batch command list in order.
    std::vector<uint32_t> passes;
    /// Earlier batch indices whose timeline tokens must complete before execution.
    std::vector<uint32_t> dependencies;
};

struct RgExecuteResult {
    RgExecuteError error = RgExecuteError::None;
    std::string message;
    std::vector<RhiSubmissionToken> submissions;
    /// CPU milliseconds spent resolving transient resources and recording
    /// every batch command list, measured on the successful path only.
    double recordMilliseconds = 0.0;
    /// CPU milliseconds spent submitting recorded batches to device queues.
    double submitMilliseconds = 0.0;
    /// Submission batches whose command lists were recorded on worker threads.
    uint32_t workerRecordedBatchCount = 0u;

    /// Reports whether every command list was recorded and submitted successfully.
    /// @return True only when no execution error was reported.
    [[nodiscard]] bool succeeded() const { return error == RgExecuteError::None; }

    /// Returns the token for the final graph submission in execution order.
    /// @return Final submission token, or an invalid token when nothing was submitted.
    [[nodiscard]] RhiSubmissionToken completionToken() const {
        return submissions.empty() ? RhiSubmissionToken{} : submissions.back();
    }
};

struct RgPassTiming {
    /// Debug name supplied by the pass declaration.
    std::string name;
    /// Logical queue that executed the measured pass.
    RhiQueueType queue = RhiQueueType::Graphics;
    /// GPU timestamp difference converted to nanoseconds by the RHI backend.
    uint64_t durationNanoseconds = 0u;
    /// Absolute GPU clock nanoseconds sampled when the pass started and ended.
    /// Values within one snapshot share a clock, so consumers can measure the
    /// scheduling gap between consecutive passes and the whole graph span.
    uint64_t beginNanoseconds = 0u;
    uint64_t endNanoseconds = 0u;
};

struct RgTimingSnapshot {
    /// Monotonic Render Graph execution identity associated with this snapshot.
    uint64_t execution = 0u;
    /// Timings in compiled pass execution order.
    std::vector<RgPassTiming> passes;

    /// Reports whether this snapshot contains a completed execution.
    /// @return True when the execution identity is non-zero.
    [[nodiscard]] bool isValid() const { return execution != 0u; }
};

class RgPassContext {
public:
    [[nodiscard]] RhiCommandList& commandList() const;
    [[nodiscard]] RhiTextureHandle texture(RgTextureHandle handle) const;

    /// Resolves the default texture view for an imported or transient graph texture.
    /// @param handle Texture handle declared by the executing pass.
    /// @return RHI view owned by the imported resource or transient allocation.
    [[nodiscard]] RhiTextureViewHandle textureView(RgTextureHandle handle) const;
    [[nodiscard]] RhiBufferHandle buffer(RgBufferHandle handle) const;

private:
    friend class RenderGraph;
    RgPassContext(RhiCommandList& commandList, const std::vector<RhiTextureHandle>& textures,
                  const std::vector<RhiTextureViewHandle>& textureViews, const std::vector<RhiBufferHandle>& buffers);

    RhiCommandList* m_commandList = nullptr;
    const std::vector<RhiTextureHandle>* m_textures = nullptr;
    const std::vector<RhiTextureViewHandle>* m_textureViews = nullptr;
    const std::vector<RhiBufferHandle>* m_buffers = nullptr;
};

using RgExecuteCallback = std::function<bool(RgPassContext&)>;

class RenderGraph;

class RenderGraphPassBuilder {
public:
    RenderGraphPassBuilder& readTexture(RgTextureHandle texture, RhiResourceState state = RhiResourceState::ShaderRead,
                                        RgTextureSubresourceRange range = {});
    RenderGraphPassBuilder& writeTexture(RgTextureHandle texture, RhiResourceState state,
                                         RgTextureSubresourceRange range = {});
    RenderGraphPassBuilder& readWriteTexture(RgTextureHandle texture, RhiResourceState state,
                                             RgTextureSubresourceRange range = {});
    RenderGraphPassBuilder& readBuffer(RgBufferHandle buffer, RhiResourceState state, RgBufferRange range = {});
    RenderGraphPassBuilder& writeBuffer(RgBufferHandle buffer, RhiResourceState state, RgBufferRange range = {});
    RenderGraphPassBuilder& readWriteBuffer(RgBufferHandle buffer, RhiResourceState state, RgBufferRange range = {});
    RenderGraphPassBuilder& dependsOn(RgPassHandle dependency);
    RenderGraphPassBuilder& setExecute(RgExecuteCallback callback);

    [[nodiscard]] RgPassHandle handle() const { return m_handle; }

private:
    friend class RenderGraph;
    RenderGraphPassBuilder(RenderGraph& graph, RgPassHandle handle);

    RenderGraph* m_graph = nullptr;
    RgPassHandle m_handle;
};

class RenderGraph {
public:
    RenderGraph();
    ~RenderGraph();
    RenderGraph(const RenderGraph&) = delete;
    RenderGraph& operator=(const RenderGraph&) = delete;

    [[nodiscard]] RgTextureHandle importTexture(const RgImportedTextureDesc& desc);
    [[nodiscard]] RgTextureHandle createTexture(const RgTransientTextureDesc& desc);
    [[nodiscard]] RgBufferHandle importBuffer(const RgImportedBufferDesc& desc);
    [[nodiscard]] RgBufferHandle createBuffer(const RgTransientBufferDesc& desc);
    [[nodiscard]] RenderGraphPassBuilder addPass(const RgPassDesc& desc);
    [[nodiscard]] RenderGraphPassBuilder editPass(RgPassHandle pass);

    [[nodiscard]] RgCompileResult compile();

    /// Records compiled passes, creates required transient resources, and submits
    /// dependency batches to their declared logical queues.
    /// @param device Device that owns imported and transient graph resources.
    /// @param commandListPool Pool used to allocate one command list per batch.
    /// @return Execution status and submission tokens in submission order.
    [[nodiscard]] RgExecuteResult execute(RhiDevice& device, RhiCommandListPool& commandListPool);

    /// Collects completed GPU pass timestamps without blocking for pending work.
    /// @param device Device used by the matching execute calls.
    /// @return Available after collecting at least one execution, Unavailable while
    /// work is pending, or Error when the device or query contract is violated.
    [[nodiscard]] RgTimingPollResult pollTimings(RhiDevice& device);

    /// Returns the most recently collected complete timing snapshot.
    /// @return Stable snapshot retained until a newer execution is collected or
    /// transient resources are released.
    [[nodiscard]] const RgTimingSnapshot& latestTimings() const { return m_latestTimings; }

    /// Destroys pooled transient resources and timestamp queries owned by a device.
    /// @param device Device passed to previous execute calls for this graph.
    void releaseTransientResources(RhiDevice& device);
    void reset();

    [[nodiscard]] const std::vector<RgCompiledPass>& compiledPasses() const { return activePlan().compiledPasses; }
    [[nodiscard]] const std::vector<RgResourceLifetime>& textureLifetimes() const {
        return activePlan().textureLifetimes;
    }
    [[nodiscard]] const std::vector<RgResourceLifetime>& bufferLifetimes() const {
        return activePlan().bufferLifetimes;
    }
    [[nodiscard]] const std::vector<RgTextureBarrierPlan>& epilogueTextureBarriers() const {
        return activePlan().epilogueTextureBarriers;
    }
    [[nodiscard]] const std::vector<RgBufferBarrierPlan>& epilogueBufferBarriers() const {
        return activePlan().epilogueBufferBarriers;
    }
    [[nodiscard]] const std::vector<RgSubmissionBatchPlan>& submissionBatches() const {
        return activePlan().submissionBatches;
    }
    [[nodiscard]] bool isCompiled() const { return m_compiled; }

    /// Enables placing lifetime-disjoint transient textures on shared memory
    /// pages. Effective only when the device reports textureAliasing; any
    /// per-texture failure falls back to a dedicated allocation.
    void setTextureAliasingEnabled(const bool enabled) { m_textureAliasingEnabled = enabled; }

    /// Enables recording eligible submission batches on worker threads. A
    /// batch is eligible only when every contained pass declared
    /// threadSafeRecord and the device backend supports recording off the
    /// device thread (Vulkan). Pass nullptr to record everything serially.
    /// @param pool Thread pool that runs worker recording tasks; must outlive
    /// every subsequent execute call, or be cleared beforehand.
    void setRecordThreading(ThreadPool* pool) { m_recordThreadPool = pool; }

    /// Invoked by execute() after transient resources are resolved and before
    /// any pass records, so pipelines can publish per-frame transient handles
    /// into pass-visible storage. resolvedTexture/resolvedTextureView are
    /// valid only inside the callback and inside pass execute callbacks.
    void setPreRecordCallback(std::function<void()> callback) { m_preRecordCallback = std::move(callback); }
    /// Returns the texture backing a graph handle for the current execution.
    /// @return Invalid handle outside execute() or for an invalid input.
    [[nodiscard]] RhiTextureHandle resolvedTexture(RgTextureHandle handle) const;
    /// Returns the default whole-texture view for the current execution.
    /// @return Invalid handle outside execute() or for an invalid input.
    [[nodiscard]] RhiTextureViewHandle resolvedTextureView(RgTextureHandle handle) const;
    [[nodiscard]] const RgTransientMemoryStats& transientMemoryStats() const { return m_transientMemoryStats; }

private:
    friend class RenderGraphPassBuilder;

    struct TextureRecord;
    struct BufferRecord;
    struct PassRecord;
    struct TransientTexture;
    struct TransientBuffer;
    struct TimingSlot;
    struct CompiledPlanKey;
    struct CachedPlan;
    struct CompileScratch;
    struct ExecuteScratch;

    /// Contiguous slot container that retains element allocations (names and
    /// nested vectors) across reset() calls to avoid per-frame heap churn.
    template <typename T> class ReusableStorage {
    public:
        [[nodiscard]] size_t size() const { return m_count; }
        [[nodiscard]] bool empty() const { return m_count == 0u; }
        [[nodiscard]] T& operator[](const size_t index) { return m_items[index]; }
        [[nodiscard]] const T& operator[](const size_t index) const { return m_items[index]; }
        [[nodiscard]] T* begin() { return m_items.data(); }
        [[nodiscard]] T* end() { return m_items.data() + m_count; }
        [[nodiscard]] const T* begin() const { return m_items.data(); }
        [[nodiscard]] const T* end() const { return m_items.data() + m_count; }

        /// Acquires the next slot, reusing warm storage capacity when available.
        /// @return Reference to the newly activated slot.
        [[nodiscard]] T& acquireSlot() {
            if (m_count < m_items.size()) {
                return m_items[m_count++];
            }
            m_items.emplace_back();
            return m_items[m_count++];
        }

        /// Resets the active count to zero while preserving element capacities.
        void resetCount() { m_count = 0u; }

    private:
        std::vector<T> m_items;
        size_t m_count = 0u;
    };

    [[nodiscard]] bool addTextureAccess(RgPassHandle pass, const RgTextureAccess& access);
    [[nodiscard]] bool addBufferAccess(RgPassHandle pass, const RgBufferAccess& access);
    [[nodiscard]] bool addDependency(RgPassHandle pass, RgPassHandle dependency);
    [[nodiscard]] bool setExecute(RgPassHandle pass, RgExecuteCallback callback);
    void setBuilderError(RgCompileError error, const char* message);

    [[nodiscard]] TextureRecord* textureRecord(RgTextureHandle handle);
    [[nodiscard]] const TextureRecord* textureRecord(RgTextureHandle handle) const;
    [[nodiscard]] BufferRecord* bufferRecord(RgBufferHandle handle);
    [[nodiscard]] const BufferRecord* bufferRecord(RgBufferHandle handle) const;
    [[nodiscard]] PassRecord* passRecord(RgPassHandle handle);
    [[nodiscard]] const PassRecord* passRecord(RgPassHandle handle) const;

    ReusableStorage<TextureRecord> m_textures;
    ReusableStorage<BufferRecord> m_buffers;
    ReusableStorage<PassRecord> m_passes;

    /// Compiled artifacts cached by structural topology. Frame graphs are
    /// redeclared every frame but alternate between a bounded set of topologies
    /// (half-rate passes, interleaved cascades, probe updates); activating a
    /// cached plan by pointer skips dependency/barrier compilation with zero
    /// copies.
    struct CompiledPlan {
        std::vector<RgCompiledPass> compiledPasses;
        std::vector<RgResourceLifetime> textureLifetimes;
        std::vector<RgResourceLifetime> bufferLifetimes;
        std::vector<RgTextureBarrierPlan> epilogueTextureBarriers;
        std::vector<RgBufferBarrierPlan> epilogueBufferBarriers;
        std::vector<RgSubmissionBatchPlan> submissionBatches;
        std::vector<uint32_t> passToBatch;
        std::vector<std::vector<uint32_t>> textureLastPasses;
        std::vector<uint32_t> bufferLastPasses;
    };

    /// Returns the currently active compiled plan, or a static empty plan when
    /// the graph is not compiled.
    /// @return Immutable view of the active compiled plan.
    [[nodiscard]] const CompiledPlan& activePlan() const {
        if (m_activePlan != nullptr) {
            return *m_activePlan;
        }
        static const CompiledPlan kEmptyPlan{};
        return kEmptyPlan;
    }

    /// Computes a fast allocation-free 64-bit structural hash of the current
    /// graph declaration for LRU plan cache lookup.
    /// @return 64-bit structural fingerprint.
    [[nodiscard]] uint64_t computeStructuralFingerprint() const;
    /// Checks exact structural equality between the current graph declaration
    /// and a cached plan key without heap allocations, preventing hash-collision
    /// mis-hits.
    /// @param key Stored structural key of a candidate cache entry.
    /// @return True only when every topology-relevant field matches exactly.
    [[nodiscard]] bool matchesPlanKey(const CompiledPlanKey& key) const;
    /// Copies the current graph's topology-relevant fields into a reusable
    /// structural key on plan cache miss.
    /// @param key Destination key whose vectors retain capacity across evictions.
    void capturePlanKey(CompiledPlanKey& key) const;

    /// Bounded LRU cache capacity; m_compiledPlanCache is reserved to this
    /// size on construction so pointers to cached CompiledPlan entries remain
    /// stable for the lifetime of the graph.
    static constexpr size_t kCompiledPlanCacheCapacity = 64u;
    std::vector<uint64_t> m_planCacheFingerprints;
    std::vector<CachedPlan> m_compiledPlanCache;
    uint64_t m_planCacheTick = 0u;
    /// Scratch target for cache-miss compilation, swapped in O(1) into the LRU
    /// cache upon success so failed compiles never evict valid entries.
    CompiledPlan m_scratchPlan;
    /// Pointer into m_compiledPlanCache for the active compiled frame, or
    /// nullptr when not compiled.
    const CompiledPlan* m_activePlan = nullptr;
    std::unique_ptr<CompileScratch> m_compileScratch;
    std::unique_ptr<ExecuteScratch> m_executeScratch;

    std::vector<TransientTexture> m_transientTextures;
    std::vector<TransientBuffer> m_transientBuffers;

    /// One shared memory block hosting placed transient textures whose frame
    /// lifetimes never overlap. Claims are re-collected every frame; members
    /// live in m_transientTextures tagged with the page index.
    struct AliasPageClaim {
        uint32_t firstPass = 0u;
        uint32_t lastPass = 0u;
    };
    struct AliasPage {
        RhiMemoryHandle memory;
        RhiTextureMemoryRequirements requirements;
        std::vector<AliasPageClaim> frameClaims;
        uint32_t claimsGeneration = 0u;
    };
    struct TextureRequirementsCacheEntry {
        RhiTextureDesc desc{};
        RhiTextureMemoryRequirements requirements{};
        bool supported = false;
    };
    [[nodiscard]] bool lookupTextureRequirements(RhiDevice& device, const RhiTextureDesc& desc,
                                                 RhiTextureMemoryRequirements& requirements);

    /// Returns this worker thread's command list pool, creating it on first
    /// use. Pools must be constructed on the recording thread because backend
    /// pools bind their owner thread at construction time.
    [[nodiscard]] RhiCommandListPool* acquireWorkerCommandListPool(RhiDevice& device);
    /// Destroys every worker-thread pool; called from the teardown paths so
    /// device objects never outlive the device. Pools are recreated lazily.
    void destroyWorkerCommandListPools();
    [[nodiscard]] TransientTexture* resolveAliasedTransient(RhiDevice& device, const TextureRecord& record,
                                                            const RgResourceLifetime& lifetime,
                                                            const RhiTextureMemoryRequirements& requirements);
    std::vector<AliasPage> m_aliasPages;
    std::vector<TextureRequirementsCacheEntry> m_textureRequirementsCache;
    RgTransientMemoryStats m_transientMemoryStats;
    bool m_textureAliasingEnabled = true;
    std::function<void()> m_preRecordCallback;
    /// Set while execute() runs so resolvedTexture/resolvedTextureView work
    /// from the pre-record callback and pass callbacks.
    const std::vector<RhiTextureHandle>* m_currentResolvedTextures = nullptr;
    const std::vector<RhiTextureViewHandle>* m_currentResolvedTextureViews = nullptr;

    /// Optional pool for worker-thread batch recording; not owned.
    ThreadPool* m_recordThreadPool = nullptr;
    /// One command list pool per worker thread that has recorded for this
    /// graph. Guarded by m_workerPoolMutex; pools are created inside worker
    /// tasks and destroyed with the graph's transient resources.
    std::mutex m_workerPoolMutex;
    std::unordered_map<std::thread::id, std::unique_ptr<RhiCommandListPool>> m_workerCommandListPools;

    std::vector<TimingSlot> m_timingSlots;
    RgTimingSnapshot m_latestTimings;
    RhiDevice* m_runtimeDevice = nullptr;
    bool m_compiled = false;
    bool m_builderError = false;
    RgCompileError m_builderErrorCode = RgCompileError::None;
    std::string m_builderErrorMessage;
    uint32_t m_generation = 1u;
    uint64_t m_execution = 0u;
};

#endif // MECRAFT_RHI_RENDER_GRAPH_H
