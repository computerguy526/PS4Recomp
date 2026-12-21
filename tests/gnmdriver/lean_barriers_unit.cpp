// Host test of the lean-barrier rule and rewrite (pkg/runtime/modules/libSceGnmDriver/ps4_gnm_lean_barriers.h).
// Synthetic MSL texts in SPIRV-Cross's layout. No Metal.
#include <assert.h>
#include <stdio.h>

#include <string>

#include "ps4_gnm_lean_barriers.h"

using namespace ps4gnm;

static const char* kFull = "threadgroup_barrier(mem_flags::mem_device | mem_flags::mem_threadgroup | mem_flags::mem_texture);";

static std::string Kernel(const std::string& params, const std::string& body) {
    return "#include <metal_stdlib>\nusing namespace metal;\n\n"
           "template<typename T, size_t Num>\nstruct spvUnsafeArray\n{\n    T elements[Num ? Num : 1];\n"
           "    device T& operator [] (size_t pos) device\n    {\n        return elements[pos];\n    }\n};\n\n"
           "kernel void main0(" + params + ")\n{\n" + body + "}\n";
}

static bool Ok(const std::string& t, std::string* why = nullptr) { return LeanBarriersCheck(t, why); }

int main() {
    const std::string ro = "const device uint* in [[buffer(1)]], texture2d<float, access::write> out [[texture(0)]], uint3 id [[thread_position_in_grid]]";
    // the shape of the lighting kernels: LDS exchange with full barriers, reads only, one write at the end
    const std::string good = Kernel(ro, std::string("    threadgroup uint lds[64];\n    lds[id.x] = in[id.x];\n    ") + kFull +
                                            "\n    uint v = lds[63u - id.x];\n    " + kFull + "\n    if (v != 0u)\n    {\n"
                                            "        out.write(float4(float(v)), uint2(id.xy));\n    }\n");
    std::string why;
    assert(Ok(good, &why));
    uint32_t n = 0;
    const std::string lean = LeanBarriers(good, &n);
    assert(n == 2);
    assert(lean.find("mem_device") == std::string::npos && lean.find("mem_texture") == std::string::npos);
    assert(lean.find("threadgroup_barrier(mem_flags::mem_threadgroup);") != std::string::npos);
    // everything else byte-identical
    std::string back = lean;
    for (size_t at; (at = back.find("threadgroup_barrier(mem_flags::mem_threadgroup)")) != std::string::npos;)
        back.replace(at, strlen("threadgroup_barrier(mem_flags::mem_threadgroup)"), std::string(kFull).substr(0, strlen(kFull) - 1));
    assert(back == good);

    // a barrier with only device flags keeps the execution barrier
    uint32_t m = 0;
    assert(LeanBarriers("threadgroup_barrier(mem_flags::mem_device);", &m) == "threadgroup_barrier(mem_flags::mem_none);" && m == 1);
    // already lean barriers are left alone (and not counted)
    assert(LeanBarriers("threadgroup_barrier(mem_flags::mem_threadgroup);", &m) == "threadgroup_barrier(mem_flags::mem_threadgroup);" && m == 0);

    // writable buffer -> no
    const std::string rw = "device uint* outb [[buffer(1)]], uint3 id [[thread_position_in_grid]]";
    assert(!Ok(Kernel(rw, std::string("    outb[id.x] = 1u;\n    ") + kFull + "\n"), &why) && why == "writable device memory");
    // a cast to a writable pointer in the body -> no
    assert(!Ok(Kernel(ro, std::string("    *(device uint*)in = 0u;\n    ") + kFull + "\n"), &why));
    // atomics -> no
    assert(!Ok(Kernel(ro, std::string("    atomic_fetch_add_explicit((volatile device atomic_uint*)in, 1u, memory_order_relaxed);\n    ") +
                              kFull + "\n"), &why));
    // read_write texture -> no
    assert(!Ok(Kernel("texture2d<float, access::read_write> t [[texture(0)]]", std::string("    ") + kFull + "\n"), &why) &&
           why == "read_write texture");
    // a texture write before a barrier -> no
    assert(!Ok(Kernel(ro, std::string("    out.write(float4(1.0), uint2(id.xy));\n    ") + kFull + "\n"), &why) &&
           why == "texture write before a barrier");
    // a texture write after the last barrier but in a loop (its back edge reaches the barrier again) -> no
    assert(!Ok(Kernel(ro, std::string("    for (;;)\n    {\n        ") + kFull +
                              "\n        out.write(float4(1.0), uint2(id.xy));\n        if (id.x == 0u)\n        {\n            break;\n"
                              "        }\n    }\n"), &why) && why == "texture write in a loop");
    // a write after a closed loop is fine
    assert(Ok(Kernel(ro, std::string("    for (;;)\n    {\n        ") + kFull +
                             "\n        if (id.x == 0u)\n        {\n            break;\n        }\n    }\n"
                             "    out.write(float4(1.0), uint2(id.xy));\n"), &why));
    // do-while loop is a loop too
    assert(!Ok(Kernel(ro, std::string("    do\n    {\n        ") + kFull +
                              "\n        out.write(float4(1.0), uint2(id.xy));\n    } while (id.x == 0u);\n"), &why));
    // no flagged barrier -> nothing to do
    assert(!Ok(Kernel(ro, "    out.write(float4(1.0), uint2(id.xy));\n"), &why) && why == "no barrier with device or texture flags");
    // not a kernel
    assert(!Ok("fragment float4 main0() { return float4(0.0); }", &why) && why == "not a kernel");
    // the spvUnsafeArray template's device accessors do not count; a device helper elsewhere does
    assert(!Ok("void helper(device uint* p)\n{\n    p[0] = 1u;\n}\n" + good, &why) && why == "writable device memory");

    // words
    assert(!ParseLeanBarriers(nullptr).On() && !ParseLeanBarriers("0").On() && !ParseLeanBarriers("").On());
    assert(ParseLeanBarriers("1").all && ParseLeanBarriers("all").Wants(42));
    const LeanBarrierWords l = ParseLeanBarriers("531e605ea32d4e7c, 0x12,zz,7");
    assert(!l.all && l.Wants(0x531e605ea32d4e7cull) && l.Wants(0x12) && l.Wants(7) && !l.Wants(8) && l.texts.size() == 3);
    printf("lean_barriers_unit: OK\n");
    return 0;
}
