// The thin layer between Blood and wgpu-native. It owns GPU objects and nothing
// else: what to draw, where and when is decided in Blood.
#include "pocketlux.h"
#include "webgpu/webgpu.h"
#include "webgpu/wgpu.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SLOTS 3          // frames in flight: the GPU never waits for the encoder
#define SHADOW_SIZE 4096
#define MAX_MESHES 65536
#define MAX_TEXTURES 4096
#define MAX_MATERIALS 16384
#define GLOBALS_BYTES 1024
#define VERTEX_BYTES 32    // position, normal, uv
#define INSTANCE_BYTES 80  // 3x4 matrix, colour, material
#define DRAW_WORDS 5       // mesh, material, first instance, count, flags
enum { GLASS = 1, CUTOUT = 2, UNSEEN = 4 };

typedef struct { WGPUBuffer vertices, indices; uint32_t count; } Mesh;
typedef struct { WGPUTexture texture; WGPUTextureView view; } Texture;
typedef struct {
    WGPUBuffer globals, instances, pixels;
    uint64_t instance_bytes;
    WGPUBindGroup main_group, shadow_group, shade_group;
    bool busy, mapped, failed;
} Slot;

static struct {
    WGPUInstance instance;
    WGPUAdapter adapter;
    WGPUDevice device;
    WGPUQueue queue;
    uint32_t width, height;
    bool video;  // NV12 for the encoder, otherwise RGBA
    WGPUSampler linear, compare, around;
    WGPUBindGroupLayout main_layout, shadow_layout, texture_layout, material_layout, shade_layout;
    WGPURenderPipeline solid, cutout, glass, sky, shadow, shadow_cutout, depth, depth_cutout, shade, tone, luma, chroma;
    WGPUTexture color_ms, color, depth_ms, shadow_map, near_depth, shade_map, panorama, ldr, y_plane, uv_plane;
    WGPUTextureView color_ms_view, color_view, depth_view, shadow_view, near_depth_view, shade_view, panorama_view, ldr_view, y_view, uv_view;
    WGPUBindGroup tone_group, yuv_group;
    Mesh *meshes;
    uint32_t mesh_count;
    Texture *textures;
    uint32_t texture_count;
    WGPUBindGroup *materials;
    uint32_t material_count;
    Slot slots[SLOTS];
    uint32_t head, in_flight;
    char info[512];
    char error[2048];
} G;

static int fail(const char *message) {
    if (!G.error[0]) snprintf(G.error, sizeof G.error, "%s", message);
    return -1;
}

static WGPUStringView text(const char *s) { return (WGPUStringView){s, strlen(s)}; }

static uint32_t copy_out(const char *from, uint8_t *out, size_t room) {
    size_t n = strlen(from);
    if (n > room) n = room;
    memcpy(out, from, n);
    return (uint32_t)n;
}

uint32_t plx_error(uint8_t *out, size_t room) { return copy_out(G.error, out, room); }
uint32_t plx_gpu_info(uint8_t *out, size_t room) { return copy_out(G.info, out, room); }

static void on_error(WGPUDevice const *device, WGPUErrorType type, WGPUStringView m, void *a, void *b) {
    (void)device; (void)type; (void)a; (void)b;
    if (!G.error[0]) snprintf(G.error, sizeof G.error, "GPU error: %.*s", (int)m.length, m.data);
}
static void on_lost(WGPUDevice const *device, WGPUDeviceLostReason reason, WGPUStringView m, void *a, void *b) {
    (void)device; (void)a; (void)b;
    if (reason == WGPUDeviceLostReason_Destroyed || reason == WGPUDeviceLostReason_CallbackCancelled) return;
    if (!G.error[0]) snprintf(G.error, sizeof G.error, "The GPU stopped responding: %.*s", (int)m.length, m.data);
}
static void on_device(WGPURequestDeviceStatus status, WGPUDevice device, WGPUStringView m, void *a, void *b) {
    (void)a; (void)b;
    if (status == WGPURequestDeviceStatus_Success) G.device = device;
    else snprintf(G.error, sizeof G.error, "Could not open the GPU: %.*s", (int)m.length, m.data);
}

// want: 0 any, 1 integrated, 2 discrete, 3 software
static int pick_adapter(uint32_t want) {
    WGPUAdapter list[16];
    WGPUInstanceEnumerateAdapterOptions options = {.backends = WGPUInstanceBackend_Primary};
    size_t n = wgpuInstanceEnumerateAdapters(G.instance, &options, NULL);
    if (n > 16) n = 16;
    n = wgpuInstanceEnumerateAdapters(G.instance, &options, list);
    int best = -1, best_score = -1;
    for (size_t i = 0; i < n; i++) {
        WGPUAdapterInfo info = {0};
        wgpuAdapterGetInfo(list[i], &info);
        int score = -1;
        switch (info.adapterType) {
        case WGPUAdapterType_DiscreteGPU: score = want == 1 || want == 3 ? -1 : 30; break;
        case WGPUAdapterType_IntegratedGPU: score = want == 2 || want == 3 ? -1 : 20; break;
        case WGPUAdapterType_CPU: score = want == 0 || want == 3 ? 1 : -1; break;
        default: score = want == 0 ? 5 : -1;
        }
        // Same chip through two drivers: Vulkan avoids the slow D3D shader compiler.
        if (score >= 0 && info.backendType == WGPUBackendType_Vulkan) score += 1;
        if (score > best_score) {
            best_score = score;
            best = (int)i;
            const char *kind = info.adapterType == WGPUAdapterType_DiscreteGPU ? "dedicated"
                : info.adapterType == WGPUAdapterType_IntegratedGPU ? "integrated"
                : info.adapterType == WGPUAdapterType_CPU ? "software, slow" : "unknown kind";
            const char *api = info.backendType == WGPUBackendType_Vulkan ? "Vulkan"
                : info.backendType == WGPUBackendType_D3D12 ? "Direct3D 12"
                : info.backendType == WGPUBackendType_Metal ? "Metal" : "other";
            snprintf(G.info, sizeof G.info, "%.*s (%s, %s)", (int)info.device.length, info.device.data, kind, api);
        }
        wgpuAdapterInfoFreeMembers(info);
    }
    for (size_t i = 0; i < n; i++) {
        if ((int)i == best) G.adapter = list[i];
        else wgpuAdapterRelease(list[i]);
    }
    return best < 0 ? fail("No graphics chip of that kind was found. Updating the graphics driver may help.") : 0;
}

static WGPUTexture texture(uint32_t w, uint32_t h, WGPUTextureFormat format, uint32_t samples, WGPUTextureUsage usage, WGPUTextureView *view) {
    WGPUTexture t = wgpuDeviceCreateTexture(G.device, &(WGPUTextureDescriptor){
        .usage = usage, .dimension = WGPUTextureDimension_2D, .size = {w, h, 1}, .format = format,
        .mipLevelCount = 1, .sampleCount = samples});
    *view = wgpuTextureCreateView(t, NULL);
    return t;
}

static WGPUBuffer buffer(uint64_t size, WGPUBufferUsage usage) {
    return wgpuDeviceCreateBuffer(G.device, &(WGPUBufferDescriptor){.size = size, .usage = usage});
}

static WGPUBindGroupLayout layout(const WGPUBindGroupLayoutEntry *entries, size_t n) {
    return wgpuDeviceCreateBindGroupLayout(G.device, &(WGPUBindGroupLayoutDescriptor){.entryCount = n, .entries = entries});
}

static WGPUBindGroup group(WGPUBindGroupLayout l, const WGPUBindGroupEntry *entries, size_t n) {
    return wgpuDeviceCreateBindGroup(G.device, &(WGPUBindGroupDescriptor){.layout = l, .entryCount = n, .entries = entries});
}

typedef struct {
    const char *vertex, *fragment;
    WGPUBindGroupLayout layouts[2];
    uint32_t layout_count;
    bool meshes, blend, depth_write, depth_test, soft_edges, bias;
    WGPUTextureFormat color, depth;
    uint32_t samples;
} Kind;

static WGPURenderPipeline pipeline(WGPUShaderModule module, Kind k) {
    static const WGPUVertexAttribute per_vertex[] = {
        {.format = WGPUVertexFormat_Float32x3, .offset = 0, .shaderLocation = 0},
        {.format = WGPUVertexFormat_Float32x3, .offset = 12, .shaderLocation = 1},
        {.format = WGPUVertexFormat_Float32x2, .offset = 24, .shaderLocation = 2}};
    static const WGPUVertexAttribute per_instance[] = {
        {.format = WGPUVertexFormat_Float32x4, .offset = 0, .shaderLocation = 3},
        {.format = WGPUVertexFormat_Float32x4, .offset = 16, .shaderLocation = 4},
        {.format = WGPUVertexFormat_Float32x4, .offset = 32, .shaderLocation = 5},
        {.format = WGPUVertexFormat_Float32x4, .offset = 48, .shaderLocation = 6},
        {.format = WGPUVertexFormat_Float32x4, .offset = 64, .shaderLocation = 7}};
    const WGPUVertexBufferLayout buffers[] = {
        {.stepMode = WGPUVertexStepMode_Vertex, .arrayStride = VERTEX_BYTES, .attributeCount = 3, .attributes = per_vertex},
        {.stepMode = WGPUVertexStepMode_Instance, .arrayStride = INSTANCE_BYTES, .attributeCount = 5, .attributes = per_instance}};
    WGPUPipelineLayout pl = wgpuDeviceCreatePipelineLayout(G.device, &(WGPUPipelineLayoutDescriptor){
        .bindGroupLayoutCount = k.layout_count, .bindGroupLayouts = k.layouts});
    WGPUBlendState blend = {
        .color = {WGPUBlendOperation_Add, WGPUBlendFactor_SrcAlpha, WGPUBlendFactor_OneMinusSrcAlpha},
        .alpha = {WGPUBlendOperation_Add, WGPUBlendFactor_One, WGPUBlendFactor_OneMinusSrcAlpha}};
    WGPUColorTargetState target = {.format = k.color, .blend = k.blend ? &blend : NULL, .writeMask = WGPUColorWriteMask_All};
    WGPUFragmentState fragment = {.module = module, .entryPoint = k.fragment ? text(k.fragment) : text(""), .targetCount = k.color == WGPUTextureFormat_Undefined ? 0 : 1, .targets = &target};
    WGPUDepthStencilState depth = {
        .format = k.depth,
        .depthWriteEnabled = k.depth_write ? WGPUOptionalBool_True : WGPUOptionalBool_False,
        .depthCompare = k.depth_test ? WGPUCompareFunction_LessEqual : WGPUCompareFunction_Always,
        .stencilFront = {.compare = WGPUCompareFunction_Always}, .stencilBack = {.compare = WGPUCompareFunction_Always},
        .depthBias = k.bias ? 2 : 0, .depthBiasSlopeScale = k.bias ? 2.f : 0.f};
    WGPURenderPipeline p = wgpuDeviceCreateRenderPipeline(G.device, &(WGPURenderPipelineDescriptor){
        .layout = pl,
        .vertex = {.module = module, .entryPoint = text(k.vertex), .bufferCount = k.meshes ? 2 : 0, .buffers = buffers},
        .primitive = {.topology = WGPUPrimitiveTopology_TriangleList, .frontFace = WGPUFrontFace_CCW, .cullMode = WGPUCullMode_None},
        .depthStencil = k.depth == WGPUTextureFormat_Undefined ? NULL : &depth,
        .multisample = {.count = k.samples, .mask = 0xFFFFFFFF, .alphaToCoverageEnabled = k.soft_edges},
        .fragment = k.fragment ? &fragment : NULL});
    wgpuPipelineLayoutRelease(pl);
    return p;
}

#define STAGES_BOTH (WGPUShaderStage_Vertex | WGPUShaderStage_Fragment)
static const WGPUBindGroupLayoutEntry GLOBALS_ENTRY = {
    .binding = 0, .visibility = STAGES_BOTH, .buffer = {.type = WGPUBufferBindingType_Uniform}};

static uint32_t stride(uint32_t bytes) { return (bytes + 255) & ~255u; }
static uint64_t frame_bytes(void) {
    return G.video ? (uint64_t)stride(G.width) * (G.height + G.height / 2) : (uint64_t)stride(G.width * 4) * G.height;
}

int plx_open(uint32_t width, uint32_t height, uint32_t want, uint32_t video, const uint8_t *shader, size_t shader_len) {
    memset(&G, 0, sizeof G);
    G.width = width; G.height = height; G.video = video != 0;
    G.meshes = calloc(MAX_MESHES, sizeof *G.meshes);
    G.textures = calloc(MAX_TEXTURES, sizeof *G.textures);
    G.materials = calloc(MAX_MATERIALS, sizeof *G.materials);
    if (!G.meshes || !G.textures || !G.materials) return fail("Out of memory.");
    G.instance = wgpuCreateInstance(NULL);
    if (!G.instance) return fail("Could not start the graphics library.");
    if (pick_adapter(want)) return -1;
    WGPULimits limits = {0};
    wgpuAdapterGetLimits(G.adapter, &limits);
    if (width > limits.maxTextureDimension2D || height > limits.maxTextureDimension2D) return fail("The picture is larger than this graphics chip allows.");
    wgpuAdapterRequestDevice(G.adapter, &(WGPUDeviceDescriptor){
        .deviceLostCallbackInfo = {.mode = WGPUCallbackMode_AllowProcessEvents, .callback = on_lost},
        .uncapturedErrorCallbackInfo = {.callback = on_error}},
        (WGPURequestDeviceCallbackInfo){.mode = WGPUCallbackMode_AllowProcessEvents, .callback = on_device});
    for (int i = 0; i < 10000 && !G.device && !G.error[0]; i++) wgpuInstanceProcessEvents(G.instance);
    if (!G.device) return fail("Could not open the GPU.");
    G.queue = wgpuDeviceGetQueue(G.device);

    WGPUShaderSourceWGSL source = {.chain = {.sType = WGPUSType_ShaderSourceWGSL}, .code = {(const char *)shader, shader_len}};
    WGPUShaderModule module = wgpuDeviceCreateShaderModule(G.device, &(WGPUShaderModuleDescriptor){.nextInChain = &source.chain});
    if (G.error[0]) return -1;

    G.linear = wgpuDeviceCreateSampler(G.device, &(WGPUSamplerDescriptor){
        .addressModeU = WGPUAddressMode_Repeat, .addressModeV = WGPUAddressMode_Repeat, .addressModeW = WGPUAddressMode_Repeat,
        .magFilter = WGPUFilterMode_Linear, .minFilter = WGPUFilterMode_Linear, .mipmapFilter = WGPUMipmapFilterMode_Linear,
        .lodMaxClamp = 32, .maxAnisotropy = 4});
    // Wraps sideways only, for the panorama.
    G.around = wgpuDeviceCreateSampler(G.device, &(WGPUSamplerDescriptor){
        .addressModeU = WGPUAddressMode_Repeat, .addressModeV = WGPUAddressMode_ClampToEdge, .addressModeW = WGPUAddressMode_ClampToEdge,
        .magFilter = WGPUFilterMode_Linear, .minFilter = WGPUFilterMode_Linear, .mipmapFilter = WGPUMipmapFilterMode_Linear,
        .lodMaxClamp = 32, .maxAnisotropy = 1});
    G.compare = wgpuDeviceCreateSampler(G.device, &(WGPUSamplerDescriptor){
        .addressModeU = WGPUAddressMode_ClampToEdge, .addressModeV = WGPUAddressMode_ClampToEdge, .addressModeW = WGPUAddressMode_ClampToEdge,
        .magFilter = WGPUFilterMode_Linear, .minFilter = WGPUFilterMode_Linear, .mipmapFilter = WGPUMipmapFilterMode_Nearest,
        .lodMaxClamp = 1, .compare = WGPUCompareFunction_LessEqual, .maxAnisotropy = 1});

    const WGPUTextureBindingLayout COLOUR = {.sampleType = WGPUTextureSampleType_Float, .viewDimension = WGPUTextureViewDimension_2D};
    const WGPUSamplerBindingLayout SMOOTH = {.type = WGPUSamplerBindingType_Filtering};
    G.shadow_layout = layout(&GLOBALS_ENTRY, 1);
    G.main_layout = layout((WGPUBindGroupLayoutEntry[]){GLOBALS_ENTRY,
        {.binding = 1, .visibility = WGPUShaderStage_Fragment, .texture = {.sampleType = WGPUTextureSampleType_Depth, .viewDimension = WGPUTextureViewDimension_2D}},
        {.binding = 2, .visibility = WGPUShaderStage_Fragment, .sampler = {.type = WGPUSamplerBindingType_Comparison}},
        {.binding = 3, .visibility = WGPUShaderStage_Fragment, .texture = COLOUR}, {.binding = 4, .visibility = WGPUShaderStage_Fragment, .sampler = SMOOTH},
        {.binding = 5, .visibility = WGPUShaderStage_Fragment, .texture = COLOUR}}, 6);
    G.shade_layout = layout((WGPUBindGroupLayoutEntry[]){GLOBALS_ENTRY,
        {.binding = 1, .visibility = WGPUShaderStage_Fragment, .texture = {.sampleType = WGPUTextureSampleType_Depth, .viewDimension = WGPUTextureViewDimension_2D}}}, 2);
    G.material_layout = layout((WGPUBindGroupLayoutEntry[]){
        {.binding = 0, .visibility = WGPUShaderStage_Fragment, .texture = COLOUR}, {.binding = 1, .visibility = WGPUShaderStage_Fragment, .sampler = SMOOTH},
        {.binding = 2, .visibility = WGPUShaderStage_Fragment, .texture = COLOUR}, {.binding = 3, .visibility = WGPUShaderStage_Fragment, .texture = COLOUR}}, 4);
    G.texture_layout = layout((WGPUBindGroupLayoutEntry[]){
        {.binding = 0, .visibility = WGPUShaderStage_Fragment, .texture = COLOUR}, {.binding = 1, .visibility = WGPUShaderStage_Fragment, .sampler = SMOOTH}}, 2);

    const WGPUTextureFormat HDR = WGPUTextureFormat_RGBA16Float, DEPTH = WGPUTextureFormat_Depth32Float, RGBA = WGPUTextureFormat_RGBA8Unorm;
    Kind solid = {.vertex = "mesh_vertex", .fragment = "mesh_fragment", .layouts = {G.main_layout, G.material_layout}, .layout_count = 2,
        .meshes = true, .depth_write = true, .depth_test = true, .color = HDR, .depth = DEPTH, .samples = 4};
    G.solid = pipeline(module, solid);
    Kind cutout = solid; cutout.fragment = "cutout_fragment"; cutout.soft_edges = true;
    G.cutout = pipeline(module, cutout);
    Kind glass = solid; glass.blend = true; glass.depth_write = false;
    G.glass = pipeline(module, glass);
    G.sky = pipeline(module, (Kind){.vertex = "sky_vertex", .fragment = "sky_fragment", .layouts = {G.main_layout}, .layout_count = 1,
        .depth_test = true, .color = HDR, .depth = DEPTH, .samples = 4});
    Kind shadow = {.vertex = "shadow_vertex", .layouts = {G.shadow_layout, G.material_layout}, .layout_count = 2,
        .meshes = true, .depth_write = true, .depth_test = true, .bias = true, .depth = DEPTH, .samples = 1};
    G.shadow = pipeline(module, shadow);
    Kind shadow_cutout = shadow; shadow_cutout.vertex = "shadow_cutout_vertex"; shadow_cutout.fragment = "hole_fragment";
    G.shadow_cutout = pipeline(module, shadow_cutout);
    Kind near_depth = shadow; near_depth.vertex = "depth_vertex"; near_depth.bias = false;
    G.depth = pipeline(module, near_depth);
    Kind depth_cutout = near_depth; depth_cutout.vertex = "depth_cutout_vertex"; depth_cutout.fragment = "hole_fragment";
    G.depth_cutout = pipeline(module, depth_cutout);
    G.shade = pipeline(module, (Kind){.vertex = "full_vertex", .fragment = "shade_fragment", .layouts = {G.shade_layout}, .layout_count = 1, .color = WGPUTextureFormat_R8Unorm, .samples = 1});
    G.tone = pipeline(module, (Kind){.vertex = "full_vertex", .fragment = "tone_fragment", .layouts = {G.texture_layout}, .layout_count = 1, .color = RGBA, .samples = 1});
    G.luma = pipeline(module, (Kind){.vertex = "full_vertex", .fragment = "luma_fragment", .layouts = {G.texture_layout}, .layout_count = 1, .color = WGPUTextureFormat_R8Unorm, .samples = 1});
    G.chroma = pipeline(module, (Kind){.vertex = "full_vertex", .fragment = "chroma_fragment", .layouts = {G.texture_layout}, .layout_count = 1, .color = WGPUTextureFormat_RG8Unorm, .samples = 1});
    wgpuShaderModuleRelease(module);

    const WGPUTextureUsage DRAW = WGPUTextureUsage_RenderAttachment, READ = WGPUTextureUsage_TextureBinding, COPY = WGPUTextureUsage_CopySrc;
    G.color_ms = texture(width, height, HDR, 4, DRAW, &G.color_ms_view);
    G.color = texture(width, height, HDR, 1, DRAW | READ, &G.color_view);
    G.depth_ms = texture(width, height, DEPTH, 4, DRAW, &G.depth_view);
    G.shadow_map = texture(SHADOW_SIZE, SHADOW_SIZE, DEPTH, 1, DRAW | READ, &G.shadow_view);
    // Contact shadows are worked out at half size: a quarter of the work, and they are soft anyway.
    G.near_depth = texture((width + 1) / 2, (height + 1) / 2, DEPTH, 1, DRAW | READ, &G.near_depth_view);
    G.shade_map = texture((width + 1) / 2, (height + 1) / 2, WGPUTextureFormat_R8Unorm, 1, DRAW | READ, &G.shade_view);
    G.ldr = texture(width, height, RGBA, 1, DRAW | READ | COPY, &G.ldr_view);
    if (G.video) {
        G.y_plane = texture(width, height, WGPUTextureFormat_R8Unorm, 1, DRAW | COPY, &G.y_view);
        G.uv_plane = texture(width / 2, height / 2, WGPUTextureFormat_RG8Unorm, 1, DRAW | COPY, &G.uv_view);
    }
    G.tone_group = group(G.texture_layout, (WGPUBindGroupEntry[]){{.binding = 0, .textureView = G.color_view}, {.binding = 1, .sampler = G.linear}}, 2);
    G.yuv_group = group(G.texture_layout, (WGPUBindGroupEntry[]){{.binding = 0, .textureView = G.ldr_view}, {.binding = 1, .sampler = G.linear}}, 2);

    for (int i = 0; i < SLOTS; i++) {
        Slot *s = &G.slots[i];
        s->globals = buffer(GLOBALS_BYTES, WGPUBufferUsage_Uniform | WGPUBufferUsage_CopyDst);
        s->pixels = buffer(frame_bytes(), WGPUBufferUsage_CopyDst | WGPUBufferUsage_MapRead);
        WGPUBindGroupEntry g = {.binding = 0, .buffer = s->globals, .size = GLOBALS_BYTES};
        s->shadow_group = group(G.shadow_layout, &g, 1);
        s->shade_group = group(G.shade_layout, (WGPUBindGroupEntry[]){g, {.binding = 1, .textureView = G.near_depth_view}}, 2);
    }
    const uint8_t white[4] = {255, 255, 255, 255}, flat[4] = {128, 128, 255, 255};
    const float black[4] = {0, 0, 0, 1};
    plx_texture(1, 1, white, 4, 1);  // texture 0: no picture
    plx_texture(1, 1, flat, 4, 0);   // texture 1: no bumps
    plx_material(0, 1, 0);           // material 0: plain
    if (plx_panorama(1, 1, black, 4)) return -1;
    wgpuDevicePoll(G.device, false, NULL);
    return G.error[0] ? -1 : 0;
}

int64_t plx_mesh(const float *vertices, size_t floats, const uint32_t *indices, size_t index_count) {
    if (G.mesh_count == MAX_MESHES) return fail("Too many meshes.");
    if (!floats || !index_count) return fail("A mesh has no triangles.");
    Mesh *m = &G.meshes[G.mesh_count];
    m->vertices = buffer(floats * 4, WGPUBufferUsage_Vertex | WGPUBufferUsage_CopyDst);
    m->indices = buffer(index_count * 4, WGPUBufferUsage_Index | WGPUBufferUsage_CopyDst);
    m->count = (uint32_t)index_count;
    wgpuQueueWriteBuffer(G.queue, m->vertices, 0, vertices, floats * 4);
    wgpuQueueWriteBuffer(G.queue, m->indices, 0, indices, index_count * 4);
    return G.error[0] ? -1 : G.mesh_count++;
}

// Colour textures. Mip levels are averaged in linear light, so detail does not
// shimmer or darken far away.
int64_t plx_texture(uint32_t w, uint32_t h, const uint8_t *rgba, size_t bytes, uint32_t is_color) {
    if (G.texture_count == MAX_TEXTURES) return fail("Too many textures.");
    if (!w || !h || bytes != (size_t)w * h * 4) return fail("A texture has the wrong size.");
    static float to_linear[256];
    if (to_linear[255] == 0)
        for (int i = 0; i < 256; i++) { float c = i / 255.f; to_linear[i] = c <= .04045f ? c / 12.92f : powf((c + .055f) / 1.055f, 2.4f); }
    uint32_t levels = 1;
    for (uint32_t m = w > h ? w : h; m > 1; m >>= 1) levels++;
    Texture *t = &G.textures[G.texture_count];
    t->texture = wgpuDeviceCreateTexture(G.device, &(WGPUTextureDescriptor){
        .usage = WGPUTextureUsage_TextureBinding | WGPUTextureUsage_CopyDst, .dimension = WGPUTextureDimension_2D, .size = {w, h, 1},
        .format = is_color ? WGPUTextureFormat_RGBA8UnormSrgb : WGPUTextureFormat_RGBA8Unorm, .mipLevelCount = levels, .sampleCount = 1});
    const uint8_t *from = rgba;
    uint8_t *owned = NULL;
    for (uint32_t level = 0;; level++) {
        wgpuQueueWriteTexture(G.queue, &(WGPUTexelCopyTextureInfo){.texture = t->texture, .mipLevel = level}, from, (size_t)w * h * 4,
            &(WGPUTexelCopyBufferLayout){.bytesPerRow = w * 4, .rowsPerImage = h}, &(WGPUExtent3D){w, h, 1});
        if (level + 1 == levels) break;
        uint32_t nw = w > 1 ? w / 2 : 1, nh = h > 1 ? h / 2 : 1;
        uint8_t *next = malloc((size_t)nw * nh * 4);
        if (!next) { free(owned); return fail("Out of memory."); }
        for (uint32_t y = 0; y < nh; y++) for (uint32_t x = 0; x < nw; x++) for (int c = 0; c < 4; c++) {
            uint32_t x0 = x * 2 < w ? x * 2 : w - 1, x1 = x0 + 1 < w ? x0 + 1 : x0, y0 = y * 2 < h ? y * 2 : h - 1, y1 = y0 + 1 < h ? y0 + 1 : y0;
            uint8_t a = from[(y0 * (size_t)w + x0) * 4 + c], b = from[(y0 * (size_t)w + x1) * 4 + c], d = from[(y1 * (size_t)w + x0) * 4 + c], e = from[(y1 * (size_t)w + x1) * 4 + c];
            float v;
            if (c == 3 || !is_color) v = (a + b + d + e) / 4.f;
            else {
                v = (to_linear[a] + to_linear[b] + to_linear[d] + to_linear[e]) / 4;
                v = 255 * (v <= .0031308f ? v * 12.92f : 1.055f * powf(v, 1 / 2.4f) - .055f);
            }
            next[(y * (size_t)nw + x) * 4 + c] = (uint8_t)(v + .5f);
        }
        free(owned);
        from = owned = next; w = nw; h = nh;
    }
    free(owned);
    t->view = wgpuTextureCreateView(t->texture, NULL);
    return G.error[0] ? -1 : G.texture_count++;
}

int64_t plx_material(uint32_t color, uint32_t bumps, uint32_t surface) {
    if (G.material_count == MAX_MATERIALS) return fail("Too many materials.");
    if (color >= G.texture_count || bumps >= G.texture_count || surface >= G.texture_count) return fail("Internal: a material points at a missing texture.");
    G.materials[G.material_count] = group(G.material_layout, (WGPUBindGroupEntry[]){
        {.binding = 0, .textureView = G.textures[color].view}, {.binding = 1, .sampler = G.linear},
        {.binding = 2, .textureView = G.textures[bumps].view}, {.binding = 3, .textureView = G.textures[surface].view}}, 4);
    return G.error[0] ? -1 : G.material_count++;
}

static uint16_t half(float f) {
    if (!(f > 0)) return 0;
    if (f > 65000) f = 65000;
    union { float f; uint32_t u; } v = {f};
    int e = (int)(v.u >> 23) - 112;
    if (e <= 0) return e < -10 ? 0 : (uint16_t)(((v.u & 0x7FFFFF) | 0x800000) >> (14 - e));
    return (uint16_t)(e << 10 | (v.u & 0x7FFFFF) >> 13);
}

// The sky all around, as a 2:1 picture. Its smaller copies stand in for rough reflections.
int plx_panorama(uint32_t w, uint32_t h, const float *rgba, size_t floats) {
    if (!w || !h || floats != (size_t)w * h * 4) return fail("The sky picture has the wrong size.");
    uint32_t levels = 1;
    for (uint32_t m = w > h ? w : h; m > 1; m >>= 1) levels++;
    G.panorama = wgpuDeviceCreateTexture(G.device, &(WGPUTextureDescriptor){
        .usage = WGPUTextureUsage_TextureBinding | WGPUTextureUsage_CopyDst, .dimension = WGPUTextureDimension_2D, .size = {w, h, 1},
        .format = WGPUTextureFormat_RGBA16Float, .mipLevelCount = levels, .sampleCount = 1});
    float *now = malloc(floats * 4);
    uint16_t *small = malloc(floats * 2);
    if (!now || !small) { free(now); free(small); return fail("Out of memory."); }
    memcpy(now, rgba, floats * 4);
    for (uint32_t level = 0;; level++) {
        for (size_t i = 0; i < (size_t)w * h * 4; i++) small[i] = half(now[i]);
        wgpuQueueWriteTexture(G.queue, &(WGPUTexelCopyTextureInfo){.texture = G.panorama, .mipLevel = level}, small, (size_t)w * h * 8,
            &(WGPUTexelCopyBufferLayout){.bytesPerRow = w * 8, .rowsPerImage = h}, &(WGPUExtent3D){w, h, 1});
        if (level + 1 == levels) break;
        // Averaging in place is safe: each result lands before its sources.
        uint32_t nw = w > 1 ? w / 2 : 1, nh = h > 1 ? h / 2 : 1;
        for (uint32_t y = 0; y < nh; y++) for (uint32_t x = 0; x < nw; x++) for (int c = 0; c < 4; c++) {
            size_t x0 = x * 2 < w ? x * 2 : w - 1, x1 = x0 + 1 < w ? x0 + 1 : x0, y0 = y * 2 < h ? y * 2 : h - 1, y1 = y0 + 1 < h ? y0 + 1 : y0;
            now[(y * (size_t)nw + x) * 4 + c] = (now[(y0 * w + x0) * 4 + c] + now[(y0 * w + x1) * 4 + c] + now[(y1 * w + x0) * 4 + c] + now[(y1 * w + x1) * 4 + c]) / 4;
        }
        w = nw; h = nh;
    }
    free(now); free(small);
    G.panorama_view = wgpuTextureCreateView(G.panorama, NULL);
    for (int i = 0; i < SLOTS; i++) {
        Slot *s = &G.slots[i];
        s->main_group = group(G.main_layout, (WGPUBindGroupEntry[]){{.binding = 0, .buffer = s->globals, .size = GLOBALS_BYTES},
            {.binding = 1, .textureView = G.shadow_view}, {.binding = 2, .sampler = G.compare},
            {.binding = 3, .textureView = G.panorama_view}, {.binding = 4, .sampler = G.around}, {.binding = 5, .textureView = G.shade_view}}, 6);
    }
    return G.error[0] ? -1 : 0;
}

static void on_mapped(WGPUMapAsyncStatus status, WGPUStringView m, void *slot, void *b) {
    (void)b;
    Slot *s = slot;
    s->mapped = status == WGPUMapAsyncStatus_Success;
    s->failed = !s->mapped;
    if (s->failed && !G.error[0]) snprintf(G.error, sizeof G.error, "Could not read the picture back: %.*s", (int)m.length, m.data);
}

static void full_screen(WGPUCommandEncoder e, WGPUTextureView target, WGPURenderPipeline p, WGPUBindGroup g) {
    WGPURenderPassColorAttachment color = {.view = target, .depthSlice = WGPU_DEPTH_SLICE_UNDEFINED, .loadOp = WGPULoadOp_Clear, .storeOp = WGPUStoreOp_Store};
    WGPURenderPassEncoder pass = wgpuCommandEncoderBeginRenderPass(e, &(WGPURenderPassDescriptor){.colorAttachmentCount = 1, .colorAttachments = &color});
    wgpuRenderPassEncoderSetPipeline(pass, p);
    wgpuRenderPassEncoderSetBindGroup(pass, 0, g, 0, NULL);
    wgpuRenderPassEncoderDraw(pass, 3, 1, 0, 0);
    wgpuRenderPassEncoderEnd(pass);
    wgpuRenderPassEncoderRelease(pass);
}

// Draws the meshes whose flags, under `mask`, equal `want`.
static void meshes(WGPURenderPassEncoder pass, const uint32_t *draws, size_t n, uint32_t mask, uint32_t want) {
    uint32_t last = UINT32_MAX;
    for (size_t i = 0; i < n; i++, draws += DRAW_WORDS) {
        if ((draws[4] & mask) != want) continue;
        Mesh *m = &G.meshes[draws[0]];
        if (draws[1] != last) wgpuRenderPassEncoderSetBindGroup(pass, 1, G.materials[draws[1]], 0, NULL);
        last = draws[1];
        wgpuRenderPassEncoderSetVertexBuffer(pass, 0, m->vertices, 0, WGPU_WHOLE_SIZE);
        wgpuRenderPassEncoderSetIndexBuffer(pass, m->indices, WGPUIndexFormat_Uint32, 0, WGPU_WHOLE_SIZE);
        wgpuRenderPassEncoderDrawIndexed(pass, m->count, draws[3], 0, 0, draws[2]);
    }
}

// Depth only: from the sun for shadows, or from the camera for contact shadows.
static void depth_pass(WGPUCommandEncoder e, WGPUTextureView target, Slot *s, WGPURenderPipeline solid, WGPURenderPipeline cutout, const uint32_t *draws, size_t n, uint32_t skip) {
    WGPURenderPassDepthStencilAttachment depth = {.view = target, .depthLoadOp = WGPULoadOp_Clear, .depthStoreOp = WGPUStoreOp_Store, .depthClearValue = 1};
    WGPURenderPassEncoder pass = wgpuCommandEncoderBeginRenderPass(e, &(WGPURenderPassDescriptor){.depthStencilAttachment = &depth});
    wgpuRenderPassEncoderSetBindGroup(pass, 0, s->shadow_group, 0, NULL);
    wgpuRenderPassEncoderSetVertexBuffer(pass, 1, s->instances, 0, WGPU_WHOLE_SIZE);
    wgpuRenderPassEncoderSetPipeline(pass, solid);
    meshes(pass, draws, n, skip | CUTOUT, 0);
    wgpuRenderPassEncoderSetPipeline(pass, cutout);
    meshes(pass, draws, n, skip | CUTOUT, CUTOUT);
    wgpuRenderPassEncoderEnd(pass);
    wgpuRenderPassEncoderRelease(pass);
}

// Draws one frame and starts reading it back. Take a frame first when `plx_waiting` is full.
int plx_frame(const float *globals, size_t global_floats, const float *instances, size_t instance_floats, const uint32_t *draws, size_t draw_words) {
    if (G.error[0]) return -1;
    if (G.in_flight == SLOTS) return fail("Internal: no free frame.");
    size_t bytes = instance_floats * 4, count = bytes / INSTANCE_BYTES, n = draw_words / DRAW_WORDS;
    if (global_floats * 4 > GLOBALS_BYTES) return fail("Internal: too many globals.");
    for (size_t i = 0; i < n; i++) {
        const uint32_t *d = draws + i * DRAW_WORDS;
        if (d[0] >= G.mesh_count || d[1] >= G.material_count || (uint64_t)d[2] + d[3] > count) return fail("Internal: a draw points outside its data.");
    }
    Slot *s = &G.slots[G.head];
    if (s->instance_bytes < bytes || !s->instances) {
        if (s->instances) wgpuBufferRelease(s->instances);
        s->instance_bytes = bytes + bytes / 2 + INSTANCE_BYTES;
        s->instances = buffer((s->instance_bytes + 3) & ~3ull, WGPUBufferUsage_Vertex | WGPUBufferUsage_CopyDst);
    }
    wgpuQueueWriteBuffer(G.queue, s->globals, 0, globals, global_floats * 4);
    if (bytes) wgpuQueueWriteBuffer(G.queue, s->instances, 0, instances, bytes);

    WGPUCommandEncoder e = wgpuDeviceCreateCommandEncoder(G.device, NULL);
    depth_pass(e, G.shadow_view, s, G.shadow, G.shadow_cutout, draws, n, GLASS);
    depth_pass(e, G.near_depth_view, s, G.depth, G.depth_cutout, draws, n, GLASS | UNSEEN);
    full_screen(e, G.shade_view, G.shade, s->shade_group);

    // Multisampled colour and depth are discarded: integrated chips share memory
    // bandwidth with the processor, so nothing is written that is not needed.
    WGPURenderPassColorAttachment color = {.view = G.color_ms_view, .resolveTarget = G.color_view, .depthSlice = WGPU_DEPTH_SLICE_UNDEFINED,
        .loadOp = WGPULoadOp_Clear, .storeOp = WGPUStoreOp_Discard};
    WGPURenderPassDepthStencilAttachment depth = {.view = G.depth_view, .depthLoadOp = WGPULoadOp_Clear, .depthStoreOp = WGPUStoreOp_Discard, .depthClearValue = 1};
    WGPURenderPassEncoder pass = wgpuCommandEncoderBeginRenderPass(e, &(WGPURenderPassDescriptor){.colorAttachmentCount = 1, .colorAttachments = &color, .depthStencilAttachment = &depth});
    wgpuRenderPassEncoderSetBindGroup(pass, 0, s->main_group, 0, NULL);
    wgpuRenderPassEncoderSetVertexBuffer(pass, 1, s->instances, 0, WGPU_WHOLE_SIZE);
    wgpuRenderPassEncoderSetPipeline(pass, G.solid);
    meshes(pass, draws, n, GLASS | CUTOUT | UNSEEN, 0);
    wgpuRenderPassEncoderSetPipeline(pass, G.cutout);
    meshes(pass, draws, n, GLASS | CUTOUT | UNSEEN, CUTOUT);
    wgpuRenderPassEncoderSetPipeline(pass, G.sky);
    wgpuRenderPassEncoderDraw(pass, 3, 1, 0, 0);
    wgpuRenderPassEncoderSetPipeline(pass, G.glass);
    meshes(pass, draws, n, GLASS | UNSEEN, GLASS);
    wgpuRenderPassEncoderEnd(pass);
    wgpuRenderPassEncoderRelease(pass);

    full_screen(e, G.ldr_view, G.tone, G.tone_group);
    if (G.video) {
        full_screen(e, G.y_view, G.luma, G.yuv_group);
        full_screen(e, G.uv_view, G.chroma, G.yuv_group);
        uint32_t row = stride(G.width);
        wgpuCommandEncoderCopyTextureToBuffer(e, &(WGPUTexelCopyTextureInfo){.texture = G.y_plane},
            &(WGPUTexelCopyBufferInfo){.buffer = s->pixels, .layout = {.bytesPerRow = row, .rowsPerImage = G.height}}, &(WGPUExtent3D){G.width, G.height, 1});
        wgpuCommandEncoderCopyTextureToBuffer(e, &(WGPUTexelCopyTextureInfo){.texture = G.uv_plane},
            &(WGPUTexelCopyBufferInfo){.buffer = s->pixels, .layout = {.offset = (uint64_t)row * G.height, .bytesPerRow = row, .rowsPerImage = G.height / 2}}, &(WGPUExtent3D){G.width / 2, G.height / 2, 1});
    } else {
        wgpuCommandEncoderCopyTextureToBuffer(e, &(WGPUTexelCopyTextureInfo){.texture = G.ldr},
            &(WGPUTexelCopyBufferInfo){.buffer = s->pixels, .layout = {.bytesPerRow = stride(G.width * 4), .rowsPerImage = G.height}}, &(WGPUExtent3D){G.width, G.height, 1});
    }
    WGPUCommandBuffer commands = wgpuCommandEncoderFinish(e, NULL);
    wgpuCommandEncoderRelease(e);
    if (commands) { wgpuQueueSubmit(G.queue, 1, &commands); wgpuCommandBufferRelease(commands); }
    if (G.error[0]) return -1;
    s->busy = true; s->mapped = s->failed = false;
    wgpuBufferMapAsync(s->pixels, WGPUMapMode_Read, 0, frame_bytes(), (WGPUBufferMapCallbackInfo){
        .mode = WGPUCallbackMode_AllowProcessEvents, .callback = on_mapped, .userdata1 = s});
    G.head = (G.head + 1) % SLOTS;
    G.in_flight++;
    return 0;
}

uint32_t plx_waiting(void) { return G.in_flight; }
uint32_t plx_slots(void) { return SLOTS; }

// Waits for the oldest frame. Rows are written without padding, to `out` or to the encoder.
static int take(uint8_t *out, size_t room) {
    if (!G.in_flight) return fail("Internal: no frame to take.");
    Slot *s = &G.slots[(G.head + SLOTS - G.in_flight) % SLOTS];
    while (!s->mapped && !s->failed && !G.error[0]) wgpuDevicePoll(G.device, true, NULL);
    if (s->failed || G.error[0]) return -1;
    const uint8_t *pixels = wgpuBufferGetConstMappedRange(s->pixels, 0, frame_bytes());
    uint32_t row = G.video ? G.width : G.width * 4, rows = G.video ? G.height + G.height / 2 : G.height, pitch = stride(row);
    int result = 0;
    if (out) {
        if (room != (size_t)row * rows) result = fail("Internal: wrong picture size.");
        else for (uint32_t y = 0; y < rows; y++) memcpy(out + (size_t)y * row, pixels + (size_t)y * pitch, row);
    } else if (pitch == row) result = plx_encoder_write(pixels, (size_t)row * rows);
    else for (uint32_t y = 0; y < rows && !result; y++) result = plx_encoder_write(pixels + (size_t)y * pitch, row);
    if (result) fail("The video encoder stopped early.");
    wgpuBufferUnmap(s->pixels);
    s->busy = false;
    G.in_flight--;
    return result;
}

int plx_take(uint8_t *out, size_t room) { return take(out, room); }
int plx_take_to_encoder(void) { return take(NULL, 0); }

void plx_close(void) {
    // The process is about to end; the driver frees the rest with the device.
    if (G.device) { wgpuDevicePoll(G.device, true, NULL); wgpuDeviceDestroy(G.device); }
    free(G.meshes); free(G.textures); free(G.materials);
    G.meshes = NULL; G.textures = NULL; G.materials = NULL; G.device = NULL;
}
