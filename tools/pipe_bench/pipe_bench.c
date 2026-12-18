// pipe_bench: how long the Vulkan driver takes to make one pipeline from given SPIR-V modules, with no pipeline cache.
// The modules are what the runtime gives the driver (NXRT_VK_SPV_DUMP=<folder>); their descriptor layout is read back from the modules.
//   pipe_bench cs <compute.spv>
//   pipe_bench mesh <mesh.spv> [<fragment.spv>|-] [<task.spv>]
//   pipe_bench vf <vertex.spv> [<fragment.spv>|-]
// Prints "<ms>" (or "FAILED <VkResult>"). Run with __GL_SHADER_DISK_CACHE=0 so NVIDIA's own shader cache does not answer.
#include <vulkan/vulkan.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <time.h>

static double now_ms(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1e3 + t.tv_nsec / 1e6; }
static uint32_t *load(const char *p, size_t *nw) {
    FILE *f = fopen(p, "rb"); if (!f) { fprintf(stderr, "cannot open %s\n", p); exit(2); }
    fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
    uint32_t *w = malloc(n); if (fread(w, 1, n, f) != (size_t)n) exit(2); fclose(f); *nw = n / 4; return w;
}

// ---------- reflection: (set, binding) -> descriptor type and count ----------
enum { MAXB = 512 };
typedef struct { uint32_t set, binding, count; VkDescriptorType type; VkShaderStageFlags stages; } bind_t;
static bind_t g_b[MAXB]; static int g_nb;
static uint32_t g_fs_outputs;   // fragment output locations written

static void reflect(const uint32_t *w, size_t nw, VkShaderStageFlags stage) {
    uint32_t bound = w[3];
    uint32_t *op = calloc(bound, 4), **def = calloc(bound, sizeof *def), *set = malloc(bound * 4), *bnd = malloc(bound * 4), *loc = malloc(bound * 4);
    uint8_t *block = calloc(bound, 1), *bufblock = calloc(bound, 1);
    memset(set, 0xff, bound * 4); memset(bnd, 0xff, bound * 4); memset(loc, 0xff, bound * 4);
    for (size_t i = 5; i < nw;) {
        uint32_t o = w[i] & 0xffff, n = w[i] >> 16; if (!n) break;
        const uint32_t *x = w + i;
        if (o == 71 && n >= 3) {   // OpDecorate
            if (x[2] == 34) set[x[1]] = x[3]; else if (x[2] == 33) bnd[x[1]] = x[3]; else if (x[2] == 30) loc[x[1]] = x[3];
            else if (x[2] == 2) block[x[1]] = 1; else if (x[2] == 3) bufblock[x[1]] = 1;
        }
        // result ids: types (no result type) and the rest (result type first)
        uint32_t rid = 0;
        if ((o >= 19 && o <= 39) || o == 5341) rid = x[1];               // OpType*
        else if (o == 43 || o == 59 || o == 44) rid = x[2];               // OpConstant, OpVariable, OpConstantComposite
        if (rid && rid < bound) { op[rid] = o; def[rid] = (uint32_t *)x; }
        i += n;
    }
    for (uint32_t id = 1; id < bound; id++) {
        if (op[id] != 59) continue;
        const uint32_t *v = def[id]; uint32_t sc = v[3];
        if (sc == 3 && stage == VK_SHADER_STAGE_FRAGMENT_BIT && loc[id] != 0xffffffffu && loc[id] < 8) g_fs_outputs |= 1u << loc[id];   // Output
        if (set[id] == 0xffffffffu || bnd[id] == 0xffffffffu) continue;
        uint32_t t = def[v[1]][3];   // the pointer's pointee
        uint32_t count = 1;
        for (;;) {
            if (op[t] == 28) { uint32_t c = def[t][3]; count *= def[c][3]; t = def[t][2]; }        // OpTypeArray
            else if (op[t] == 29) { count *= 4096; t = def[t][2]; }                               // OpTypeRuntimeArray
            else break;
        }
        VkDescriptorType dt;
        if (sc == 12) dt = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        else if (sc == 2) dt = bufblock[t] ? VK_DESCRIPTOR_TYPE_STORAGE_BUFFER : VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
        else if (op[t] == 27) dt = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        else if (op[t] == 26) dt = VK_DESCRIPTOR_TYPE_SAMPLER;
        else if (op[t] == 25) { uint32_t dim = def[t][3], sampled = def[t][7];
            dt = dim == 5 ? (sampled == 2 ? VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER : VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER)
                          : (sampled == 2 ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE : VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE); }
        else continue;
        int k = 0; for (; k < g_nb; k++) if (g_b[k].set == set[id] && g_b[k].binding == bnd[id]) break;
        if (k == g_nb) { if (g_nb == MAXB) continue; g_b[g_nb++] = (bind_t){set[id], bnd[id], count, dt, 0}; }
        g_b[k].stages |= stage; if (count > g_b[k].count) g_b[k].count = count;
    }
    free(op); free(def); free(set); free(bnd); free(loc); free(block); free(bufblock);
}

// ---------- device: every feature it has of the chain below, the extensions the runtime uses ----------
static VkDevice dev; static VkPhysicalDevice pd;
static void make_device(void) {
    VkApplicationInfo ai = {VK_STRUCTURE_TYPE_APPLICATION_INFO, NULL, "pipe_bench", 1, NULL, 0, VK_API_VERSION_1_3};
    VkInstanceCreateInfo ici = {VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, NULL, 0, &ai};
    VkInstance inst; if (vkCreateInstance(&ici, NULL, &inst)) { fprintf(stderr, "no instance\n"); exit(2); }
    uint32_t n = 8; VkPhysicalDevice pds[8]; vkEnumeratePhysicalDevices(inst, &n, pds);
    pd = pds[0];
    for (uint32_t i = 0; i < n; i++) { VkPhysicalDeviceProperties p; vkGetPhysicalDeviceProperties(pds[i], &p); if (p.vendorID == 0x10de) { pd = pds[i]; break; } }
    const char *want[] = {"VK_EXT_mesh_shader", "VK_EXT_shader_atomic_float", "VK_EXT_depth_clip_control", "VK_EXT_extended_dynamic_state3", "VK_EXT_vertex_input_dynamic_state",
                          "VK_KHR_shader_float_controls", "VK_EXT_shader_demote_to_helper_invocation", "VK_KHR_fragment_shader_barycentric", "VK_EXT_fragment_shader_interlock",
                          "VK_EXT_shader_stencil_export", "VK_EXT_transform_feedback", "VK_EXT_custom_border_color", "VK_KHR_shader_draw_parameters",
                          "VK_KHR_shader_subgroup_uniform_control_flow", "VK_KHR_shader_maximal_reconvergence", "VK_KHR_pipeline_executable_properties"};
    uint32_t ne = 0; vkEnumerateDeviceExtensionProperties(pd, NULL, &ne, NULL);
    VkExtensionProperties *ep = malloc(ne * sizeof *ep); vkEnumerateDeviceExtensionProperties(pd, NULL, &ne, ep);
    const char *on[32]; uint32_t non = 0;
    for (size_t k = 0; k < sizeof want / sizeof *want; k++) for (uint32_t i = 0; i < ne; i++) if (!strcmp(ep[i].extensionName, want[k])) { on[non++] = want[k]; break; }
    VkPhysicalDevicePipelineExecutablePropertiesFeaturesKHR pe = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PIPELINE_EXECUTABLE_PROPERTIES_FEATURES_KHR};
    VkPhysicalDeviceShaderMaximalReconvergenceFeaturesKHR mr = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_MAXIMAL_RECONVERGENCE_FEATURES_KHR, &pe};
    VkPhysicalDeviceShaderSubgroupUniformControlFlowFeaturesKHR ucf = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_SUBGROUP_UNIFORM_CONTROL_FLOW_FEATURES_KHR, &mr};
    VkPhysicalDeviceShaderAtomicFloatFeaturesEXT af = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_ATOMIC_FLOAT_FEATURES_EXT, &ucf};
    VkPhysicalDeviceMeshShaderFeaturesEXT msf = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MESH_SHADER_FEATURES_EXT, &af};
    VkPhysicalDeviceVulkan13Features f13 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES, &msf};
    VkPhysicalDeviceVulkan12Features f12 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES, &f13};
    VkPhysicalDeviceVulkan11Features f11 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES, &f12};
    VkPhysicalDeviceFeatures2 f2 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &f11};
    vkGetPhysicalDeviceFeatures2(pd, &f2);
    msf.multiviewMeshShader = msf.primitiveFragmentShadingRateMeshShader = 0;   // need features this device was not given
    float pr = 1; VkDeviceQueueCreateInfo q = {VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, NULL, 0, 0, 1, &pr};
    VkDeviceCreateInfo dci = {VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, &f2, 0, 1, &q, 0, NULL, non, on, NULL};
    VkResult r = vkCreateDevice(pd, &dci, NULL, &dev); if (r) { fprintf(stderr, "no device (%d)\n", r); exit(2); }
}

static VkShaderModule module(const uint32_t *w, size_t nw) {
    VkShaderModuleCreateInfo ci = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0, nw * 4, w};
    VkShaderModule m; if (vkCreateShaderModule(dev, &ci, NULL, &m)) { fprintf(stderr, "module failed\n"); exit(2); } return m;
}
static VkPipelineLayout layout(void) {
    VkDescriptorSetLayout sl[8] = {0}; uint32_t top = 0;
    for (int i = 0; i < g_nb; i++) if (g_b[i].set + 1 > top) top = g_b[i].set + 1;
    for (uint32_t s = 0; s < top; s++) {
        VkDescriptorSetLayoutBinding lb[MAXB]; uint32_t n = 0;
        for (int i = 0; i < g_nb; i++) if (g_b[i].set == s) lb[n++] = (VkDescriptorSetLayoutBinding){g_b[i].binding, g_b[i].type, g_b[i].count, VK_SHADER_STAGE_ALL, NULL};
        VkDescriptorSetLayoutCreateInfo ci = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, NULL, 0, n, lb};
        if (vkCreateDescriptorSetLayout(dev, &ci, NULL, &sl[s])) { fprintf(stderr, "set layout %u failed\n", s); exit(2); }
    }
    VkPushConstantRange pc = {VK_SHADER_STAGE_ALL, 0, 128};
    VkPipelineLayoutCreateInfo ci = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, NULL, 0, top, sl, 1, &pc};
    VkPipelineLayout l; if (vkCreatePipelineLayout(dev, &ci, NULL, &l)) { fprintf(stderr, "layout failed\n"); exit(2); } return l;
}

int main(int argc, char **argv) {
    if (argc < 3) { fprintf(stderr, "pipe_bench cs|mesh|vf <spv>...\n"); return 2; }
    const char *mode = argv[1];
    uint32_t *w[3] = {0}; size_t nw[3] = {0};
    VkShaderStageFlagBits st[3]; int ns = 0;
    if (!strcmp(mode, "cs")) { st[0] = VK_SHADER_STAGE_COMPUTE_BIT; ns = 1; }
    else if (!strcmp(mode, "mesh")) { st[0] = VK_SHADER_STAGE_MESH_BIT_EXT; st[1] = VK_SHADER_STAGE_FRAGMENT_BIT; st[2] = VK_SHADER_STAGE_TASK_BIT_EXT; ns = argc - 2 < 3 ? argc - 2 : 3; }
    else if (!strcmp(mode, "vf")) { st[0] = VK_SHADER_STAGE_VERTEX_BIT; st[1] = VK_SHADER_STAGE_FRAGMENT_BIT; ns = argc - 2 < 2 ? argc - 2 : 2; }
    else { fprintf(stderr, "unknown mode\n"); return 2; }
    for (int i = 0; i < ns; i++) if (strcmp(argv[2 + i], "-")) { w[i] = load(argv[2 + i], &nw[i]); reflect(w[i], nw[i], st[i]); }
    make_device();
    VkPipelineLayout pl = layout();
    VkPipelineShaderStageCreateInfo ss[3]; uint32_t nss = 0;
    for (int i = 0; i < ns; i++) if (w[i]) ss[nss++] = (VkPipelineShaderStageCreateInfo){VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0, st[i], module(w[i], nw[i]), "main", NULL};
    VkPipeline p; VkResult r; double t0 = now_ms();
    if (ns == 1 && st[0] == VK_SHADER_STAGE_COMPUTE_BIT) {
        VkComputePipelineCreateInfo ci = {VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, NULL, getenv("PIPE_STATS") ? VK_PIPELINE_CREATE_CAPTURE_STATISTICS_BIT_KHR : 0, ss[0], pl, VK_NULL_HANDLE, -1};
        r = vkCreateComputePipelines(dev, VK_NULL_HANDLE, 1, &ci, NULL, &p);
    } else {
        int mesh = st[0] == VK_SHADER_STAGE_MESH_BIT_EXT;
        VkPipelineVertexInputStateCreateInfo vi = {VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
        VkPipelineInputAssemblyStateCreateInfo ia = {VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, NULL, 0, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST};
        VkPipelineViewportStateCreateInfo vp = {VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, NULL, 0, 1, NULL, 1, NULL};
        VkPipelineRasterizationStateCreateInfo rs = {VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO, NULL, 0, 0, 0, VK_POLYGON_MODE_FILL, VK_CULL_MODE_NONE, VK_FRONT_FACE_COUNTER_CLOCKWISE, 0, 0, 0, 0, 1};
        VkPipelineMultisampleStateCreateInfo ms = {VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO, NULL, 0, VK_SAMPLE_COUNT_1_BIT};
        VkPipelineDepthStencilStateCreateInfo ds = {VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO, NULL, 0, 1, 1, VK_COMPARE_OP_LESS_OR_EQUAL};
        VkPipelineColorBlendAttachmentState cba[8]; uint32_t nc = 0;
        for (int l = 0; l < 8; l++) if (g_fs_outputs >> l & 1) nc = l + 1;
        for (uint32_t l = 0; l < nc; l++) cba[l] = (VkPipelineColorBlendAttachmentState){0, 0, 0, 0, 0, 0, 0, 0xf};
        VkPipelineColorBlendStateCreateInfo cb = {VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, NULL, 0, 0, 0, nc, cba};
        VkDynamicState dyn[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
        VkPipelineDynamicStateCreateInfo dy = {VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, NULL, 0, 2, dyn};
        VkFormat cf[8]; for (uint32_t l = 0; l < nc; l++) cf[l] = VK_FORMAT_R16G16B16A16_SFLOAT;
        VkPipelineRenderingCreateInfo ri = {VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO, NULL, 0, nc, cf, VK_FORMAT_D32_SFLOAT, VK_FORMAT_UNDEFINED};
        VkGraphicsPipelineCreateInfo ci = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, &ri, 0, nss, ss, mesh ? NULL : &vi, mesh ? NULL : &ia, NULL, &vp, &rs, &ms, &ds, &cb, &dy, pl, VK_NULL_HANDLE, 0, VK_NULL_HANDLE, -1};
        r = vkCreateGraphicsPipelines(dev, VK_NULL_HANDLE, 1, &ci, NULL, &p);
    }
    double t = now_ms() - t0;
    if (r) { printf("FAILED %d\n", r); return 1; }
    printf("%.0f\n", t);
    if (getenv("PIPE_STATS")) {   // the driver's statistics of each executable (registers, spills, instructions)
        PFN_vkGetPipelineExecutablePropertiesKHR gp = (PFN_vkGetPipelineExecutablePropertiesKHR)vkGetDeviceProcAddr(dev, "vkGetPipelineExecutablePropertiesKHR");
        PFN_vkGetPipelineExecutableStatisticsKHR gs = (PFN_vkGetPipelineExecutableStatisticsKHR)vkGetDeviceProcAddr(dev, "vkGetPipelineExecutableStatisticsKHR");
        VkPipelineInfoKHR pi = {VK_STRUCTURE_TYPE_PIPELINE_INFO_KHR, NULL, p}; uint32_t ne = 0;
        if (gp && gs && !gp(dev, &pi, &ne, NULL)) {
            VkPipelineExecutablePropertiesKHR ep[8]; if (ne > 8) ne = 8; for (uint32_t i = 0; i < ne; i++) ep[i] = (VkPipelineExecutablePropertiesKHR){VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_PROPERTIES_KHR};
            gp(dev, &pi, &ne, ep);
            for (uint32_t e = 0; e < ne; e++) {
                VkPipelineExecutableInfoKHR ei = {VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_INFO_KHR, NULL, p, e}; uint32_t ns2 = 0; gs(dev, &ei, &ns2, NULL);
                VkPipelineExecutableStatisticKHR st2[64]; if (ns2 > 64) ns2 = 64; for (uint32_t i = 0; i < ns2; i++) st2[i] = (VkPipelineExecutableStatisticKHR){VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_STATISTIC_KHR};
                gs(dev, &ei, &ns2, st2);
                printf("  [%s]\n", ep[e].name);
                for (uint32_t i = 0; i < ns2; i++) { printf("    %-40s ", st2[i].name);
                    switch (st2[i].format) { case VK_PIPELINE_EXECUTABLE_STATISTIC_FORMAT_UINT64_KHR: printf("%llu\n", (unsigned long long)st2[i].value.u64); break;
                        case VK_PIPELINE_EXECUTABLE_STATISTIC_FORMAT_INT64_KHR: printf("%lld\n", (long long)st2[i].value.i64); break;
                        case VK_PIPELINE_EXECUTABLE_STATISTIC_FORMAT_FLOAT64_KHR: printf("%g\n", st2[i].value.f64); break; default: printf("%d\n", (int)st2[i].value.b32); } }
            }
        }
    }
    return 0;
}
