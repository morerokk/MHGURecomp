/*
 * Copyright (c) 2026 Q2RTX FSR Vulkan contributors
 * SPDX-License-Identifier: MIT
 */

// What the blob accessors that compile GLSL at run time share (ffx_fsr3_shaderblobs.cpp: upscaler,
// ffx_fi_shaderblobs.cpp: frame interpolation, ffx_of_shaderblobs.cpp: optical flow): the compile, the SPIR-V
// reflection and the build-once entries. Each includer gets its own copy (anonymous namespace).
#pragma once

#include <FidelityFX/host/ffx_util.h>
#include "ffx_shader_blobs.h"

#include <algorithm>
#include <condition_variable>
#include <map>
#include <mutex>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <thread>
#include <vector>

#include "ffx_fsr3_glsl.h"

namespace {

// One resource kind of a blob: the arrays FfxShaderBlob points at.
struct Group {
    std::vector<std::string>  names;
    std::vector<const char*>  namePtrs;
    std::vector<uint32_t>     bindings, counts, spaces;
    uint32_t count() const { return (uint32_t)bindings.size(); }
};

struct Entry {
    int           state = 0;  // 0 being built, 1 ready, 2 failed
    uint32_t*     spv = nullptr;
    size_t        nwords = 0;
    Group         cbv, srv, uav, srvBuffer, uavBuffer, sampler;
    FfxShaderBlob blob = {};
};

// What reflection needs of a module: its variables with a descriptor binding.
struct Var {
    uint32_t    set, binding, count;
    int         kind;  // 0 constant buffer, 1 sampled image, 2 storage image, 3 sampler, 4 storage buffer
    bool        used;
    std::string name;
};

bool scan(const uint32_t* spv, size_t nwords, std::vector<Var>& vars)
{
    enum { OP_FUNCTION_CALL = 57, OP_IMAGE_TEXEL_POINTER = 60, OP_LOAD = 61, OP_STORE = 62, OP_ACCESS_CHAIN = 65,
           OP_IN_BOUNDS_ACCESS_CHAIN = 66, OP_NAME = 5, OP_TYPE_IMAGE = 25, OP_TYPE_SAMPLER = 26, OP_TYPE_ARRAY = 28,
           OP_TYPE_STRUCT = 30, OP_TYPE_POINTER = 32, OP_CONSTANT = 43, OP_VARIABLE = 59, OP_DECORATE = 71 };
    enum { DEC_BUFFER_BLOCK = 3, DEC_BINDING = 33, DEC_SET = 34 };
    enum { SC_UNIFORM_CONSTANT = 0, SC_UNIFORM = 2, SC_STORAGE_BUFFER = 12 };
    if (nwords < 5 || spv[0] != 0x07230203) return false;
    const uint32_t bound = spv[3];
    std::vector<uint32_t> op(bound), a(bound), b(bound), binding(bound, ~0u), set(bound, 0), value(bound);
    std::vector<std::string> name(bound);
    std::vector<bool> used(bound), bufferBlock(bound);
    for (size_t i = 5; i < nwords;) {
        const uint32_t* w = spv + i;
        const uint32_t  wc = w[0] >> 16, o = w[0] & 0xFFFF;
        if (!wc || i + wc > nwords) return false;
        if (o == OP_NAME && wc >= 3 && w[1] < bound) name[w[1]] = (const char*)(w + 2);
        else if (o == OP_DECORATE && wc >= 3 && w[1] < bound && w[2] == DEC_BUFFER_BLOCK) bufferBlock[w[1]] = true;
        else if (o == OP_DECORATE && wc >= 4 && w[1] < bound && w[2] == DEC_BINDING) binding[w[1]] = w[3];
        else if (o == OP_DECORATE && wc >= 4 && w[1] < bound && w[2] == DEC_SET) set[w[1]] = w[3];
        else if (o == OP_TYPE_IMAGE && wc >= 9 && w[1] < bound) op[w[1]] = o, a[w[1]] = w[7];  // sampled: 1 or 2 (storage)
        else if ((o == OP_TYPE_SAMPLER || o == OP_TYPE_STRUCT) && wc >= 2 && w[1] < bound) op[w[1]] = o;
        else if (o == OP_TYPE_ARRAY && wc >= 4 && w[1] < bound) op[w[1]] = o, a[w[1]] = w[2], b[w[1]] = w[3];  // element, length id
        else if (o == OP_TYPE_POINTER && wc >= 4 && w[1] < bound) op[w[1]] = o, a[w[1]] = w[3];
        else if (o == OP_CONSTANT && wc >= 4 && w[2] < bound) value[w[2]] = w[3];
        else if (o == OP_VARIABLE && wc >= 4 && w[2] < bound) op[w[2]] = o, a[w[2]] = w[1], b[w[2]] = w[3];  // pointer type, class
        else if ((o == OP_LOAD || o == OP_ACCESS_CHAIN || o == OP_IN_BOUNDS_ACCESS_CHAIN || o == OP_IMAGE_TEXEL_POINTER) && wc >= 4 && w[3] < bound)
            used[w[3]] = true;
        else if (o == OP_STORE && wc >= 3 && w[1] < bound) used[w[1]] = true;
        else if (o == OP_FUNCTION_CALL)
            for (uint32_t k = 4; k < wc; k++)
                if (w[k] < bound) used[w[k]] = true;
        i += wc;
    }
    for (uint32_t id = 1; id < bound; id++) {
        if (op[id] != OP_VARIABLE || binding[id] == ~0u) continue;
        uint32_t t = a[a[id]], count = 1;  // pointee
        while (t < bound && op[t] == OP_TYPE_ARRAY) count *= value[b[t]], t = a[t];
        if (t >= bound) return false;
        int kind;
        if (op[t] == OP_TYPE_STRUCT && (b[id] == SC_STORAGE_BUFFER || (b[id] == SC_UNIFORM && bufferBlock[t]))) kind = 4;
        else if (op[t] == OP_TYPE_STRUCT && b[id] == SC_UNIFORM) kind = 0;
        else if (op[t] == OP_TYPE_IMAGE && a[t] == 1 && b[id] == SC_UNIFORM_CONSTANT) kind = 1;
        else if (op[t] == OP_TYPE_IMAGE && a[t] == 2 && b[id] == SC_UNIFORM_CONSTANT) kind = 2;
        else if (op[t] == OP_TYPE_SAMPLER) kind = 3;
        else return false;  // (acceleration structures and the like: none in these shaders)
        vars.push_back({set[id], binding[id], count, kind, used[id], name[id]});
    }
    return true;
}

// The groups from the optimised module's variables that are used, with the names of the plain one's at those bindings.
bool reflect(Entry& e, const uint32_t* plain, size_t plainWords)
{
    std::vector<Var> vars, named;
    if (!scan(e.spv, e.nwords, vars) || !scan(plain, plainWords, named)) return false;
    std::map<uint64_t, const std::string*> names;
    for (const Var& v : named) names[(uint64_t)v.set << 32 | v.binding] = &v.name;
    std::sort(vars.begin(), vars.end(), [](const Var& x, const Var& y) { return x.set != y.set ? x.set < y.set : x.binding < y.binding; });
    for (const Var& v : vars) {
        auto it = names.find((uint64_t)v.set << 32 | v.binding);
        if (it == names.end() || it->second->empty()) return false;
        if (!v.used) continue;  // (declared only)
        // (a storage buffer is one descriptor type either way: the SDK's name, r_ or rw_, says which table patches it)
        Group& g = v.kind == 0 ? e.cbv : v.kind == 1 ? e.srv : v.kind == 2 ? e.uav : v.kind == 3 ? e.sampler
                   : it->second->compare(0, 3, "rw_") == 0 ? e.uavBuffer : e.srvBuffer;
        g.names.push_back(*it->second);
        g.bindings.push_back(v.binding);
        g.counts.push_back(v.count);
        g.spaces.push_back(v.set);
    }
    for (Group* g : {&e.cbv, &e.srv, &e.uav, &e.srvBuffer, &e.uavBuffer, &e.sampler})
        for (const std::string& n : g->names) g->namePtrs.push_back(n.c_str());
    return true;
}

void fillBlob(Entry& e)
{
    FfxShaderBlob blob = {
        (const uint8_t*)e.spv, (uint32_t)(e.nwords * 4),
        e.cbv.count(), e.srv.count(), e.uav.count(), e.srvBuffer.count(), e.uavBuffer.count(), e.sampler.count(), 0,
        e.cbv.namePtrs.data(), e.cbv.bindings.data(), e.cbv.counts.data(), e.cbv.spaces.data(),
        e.srv.namePtrs.data(), e.srv.bindings.data(), e.srv.counts.data(), e.srv.spaces.data(),
        e.uav.namePtrs.data(), e.uav.bindings.data(), e.uav.counts.data(), e.uav.spaces.data(),
        e.srvBuffer.namePtrs.data(), e.srvBuffer.bindings.data(), e.srvBuffer.counts.data(), e.srvBuffer.spaces.data(),
        e.uavBuffer.namePtrs.data(), e.uavBuffer.bindings.data(), e.uavBuffer.counts.data(), e.uavBuffer.spaces.data(),
        e.sampler.namePtrs.data(), e.sampler.bindings.data(), e.sampler.counts.data(), e.sampler.spaces.data(),
        nullptr, nullptr, nullptr, nullptr,
    };
    memcpy(&e.blob, &blob, sizeof blob);
}

// The blob in a slot of an accessor's table: built once, by whoever asks first, the others wait for it. The pass
// shader `glsl` is compiled with `defines`; `file` finds it and what it includes, `salt` identifies their contents.
std::mutex              mutex;
std::condition_variable built;

const Entry* cachedBlob(Entry*& slot, const char* glsl, const std::vector<std::string>& defines, const std::string& name,
                        const char* (*file)(const char*, size_t*), uint64_t salt)
{
    std::unique_lock<std::mutex> lock(mutex);
    if (slot) {
        Entry* e = slot;
        built.wait(lock, [e] { return e->state != 0; });
        return e->state == 1 ? e : nullptr;
    }
    Entry* e = slot = new Entry;
    lock.unlock();

    std::vector<const char*> defPtrs;
    for (const std::string& d : defines) defPtrs.push_back(d.c_str());

    size_t      length = 0;
    const char* src = file(glsl, &length);
    bool        ok = false;
    if (src) {
        size_t plainWords = 0;
        e->spv = vk_glsl_to_spirv_ex(src, length, name.c_str(), defPtrs.data(), (int)defPtrs.size(), file, salt, 1, &e->nwords);
        uint32_t* plain = vk_glsl_to_spirv_ex(src, length, (name + " (names)").c_str(), defPtrs.data(), (int)defPtrs.size(), file,
                                              salt, 0, &plainWords);
        ok = e->spv && plain && reflect(*e, plain, plainWords);
        if (e->spv && plain && !ok) ffxVkPortableLogf("%s: its resources could not be read from the SPIR-V", name.c_str());
        free(plain);
        if (ok) fillBlob(*e);
    } else {
        ffxVkPortableLogf("%s: no GLSL source", name.c_str());
    }
    lock.lock();
    e->state = ok ? 1 : 2;
    built.notify_all();
    return ok ? e : nullptr;
}

}  // namespace
