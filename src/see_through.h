// SPDX-License-Identifier: GPL-3.0-or-later
//
// Walls seen through. What stands between the camera and Ratchet is drawn with most of its pixels
// left out, so the camera keeps its distance instead of being pushed by every wall and step.
//
// The mod API has no way to change how the level is drawn, so this works below it, with the Vulkan
// renderer only (what the launcher starts on macOS). The shaders come compiled; on their way to the
// driver, the world's fragment shaders get a few instructions at their start. What those need is
// there already: the point's place, whether it belongs to a moby, and an array of uniforms that only
// Going Commando uses. If anything is not as expected (another OpenRAC, another renderer), nothing
// is changed, `ready()` stays false and the camera goes on minding the walls.
#pragma once

#include <dlfcn.h>
#include <mach-o/dyld.h>
#include <mach-o/loader.h>
#include <mach-o/nlist.h>

#include <algorithm>
#include <atomic>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <mutex>
#ifdef CALM_CAMERA_TRACE
#include <cstdio>
#include <pthread.h>
#endif
#include <string>
#include <unordered_map>
#include <vector>

namespace see_through {

using Words = std::vector<std::uint32_t>;

struct ModuleInfo {  // VkShaderModuleCreateInfo
    int type;
    const void* next;
    std::uint32_t flags;
    std::size_t size;
    const std::uint32_t* code;
};
using MakeModule = int (*)(void*, const ModuleInfo*, const void*, void*);
using Program = void (*)(unsigned);
using Location = int (*)(unsigned, const char*);
using Uniform4 = void (*)(int, float, float, float, float);

constexpr float kMobySpare = 0.9f;
constexpr int kSlots = 3, kFirstSlot = 13;  // of terrain_point_lights[16]

struct Where {
    int at[kSlots] = {-1, -1, -1}, tries = 600;
    bool known() const { return at[0] >= 0 && at[1] >= 0 && at[2] >= 0; }
};
struct Hooks {
    MakeModule make = nullptr;
    Program use = nullptr, link = nullptr;
    Location location = nullptr;
    Uniform4 uniform = nullptr;
    std::mutex lock;
    std::unordered_map<unsigned, Where> programs;
    std::atomic<int> changed{0}, refused{0};
    std::atomic<int> known{0};    // programs that take the values
    float next[kSlots][4] = {};  // what the camera last asked for
};
// Never freed: the renderer may still call through it while the mod goes.
inline Hooks& hooks() {
    static auto* h = new Hooks;
    return *h;
}

// SPIR-V, only as much of it as is needed here.
class Patch {
public:
    explicit Patch(Words words) : w(std::move(words)) {}

    // Puts the test at the start of a fragment shader of the world. False: it is not one; `failed`: it
    // is, but not as this knows it.
    bool run(bool& failed) {
        failed = false;
        if (w.size() < 6 || w[0] != 0x07230203u || !read()) {
            return false;
        }
        if (point == 0 || moby == 0 || block == 0 || lights < 0) {
            return false;
        }
        failed = true;
        if (first_type == 0 || first_function == 0 || code_at == 0 || first_label == 0 || flt == 0) {
            return false;
        }
        write();
        failed = false;
        return true;
    }
    Words w;

private:
    enum : std::uint32_t {
        kName = 5, kMemberName = 6, kImport = 11, kExtInst = 12, kMemoryModel = 14, kEntry = 15, kVoid = 19, kBool = 20, kInt = 21,
        kFloat = 22, kVector = 23, kPointer = 32, kConstant = 43, kFunction = 54, kVariable = 59, kLoad = 61, kChain = 65,
        kDecorate = 71, kExtract = 81, kToInt = 110, kSelect = 169, kPhi = 245, kMerge = 247, kLabel = 248, kBranchIf = 250, kKill = 252
    };
    std::uint32_t entry = 0, entry_at = 0, model_at = 0, first_type = 0, first_function = 0, code_at = 0, first_label = 0;
    std::uint32_t ext = 0, point = 0, moby = 0, block = 0, flt = 0, integer = 0, boolean = 0;
    int lights = -1;
    std::unordered_map<std::uint64_t, std::uint32_t> vectors, pointers;

    static std::uint64_t key(std::uint32_t a, std::uint32_t b) { return static_cast<std::uint64_t>(a) << 32 | b; }
    std::string text(std::size_t at, std::size_t end) const {
        std::string s;
        for (; at < end; ++at) {
            for (int b = 0; b < 4; ++b) {
                const char c = static_cast<char>(w[at] >> (8 * b));
                if (c == 0) {
                    return s;
                }
                s += c;
            }
        }
        return s;
    }

    bool read() {
        std::uint32_t strukt = 0;
        bool inside = false;
        for (std::size_t i = 5; i < w.size();) {
            const std::uint32_t op = w[i] & 0xFFFFu, n = w[i] >> 16;
            if (n == 0 || i + n > w.size()) {
                return false;
            }
            const auto at = static_cast<std::uint32_t>(i);
            if (op == kEntry) {
                if (w[i + 1] != 4 || entry != 0) {
                    return false;  // not a fragment shader
                }
                entry = w[i + 2], entry_at = at;
            } else if (op == kImport && text(i + 2, i + n) == "GLSL.std.450") {
                ext = w[i + 1];
            } else if (op == kMemoryModel) {
                model_at = at;
            } else if (op == kName) {
                const auto name = text(i + 2, i + n);
                if (name == "v_world_position") point = w[i + 1];
                if (name == "v_probe_selector") moby = w[i + 1];
                if (name == "gl_DefaultUniformBlock") strukt = w[i + 1];
            } else if (op == kMemberName && w[i + 1] == strukt && text(i + 3, i + n) == "terrain_point_lights") {
                lights = static_cast<int>(w[i + 2]);
            } else if (op >= kVoid && op <= 39 && first_type == 0) {
                first_type = at;
            }
            if (first_type != 0 && first_function == 0) {
                if (op == kFloat && w[i + 2] == 32) flt = w[i + 1];
                if (op == kInt && w[i + 2] == 32 && w[i + 3] == 1) integer = w[i + 1];
                if (op == kBool) boolean = w[i + 1];
                if (op == kVector) vectors[key(w[i + 2], w[i + 3])] = w[i + 1];
                if (op == kPointer) pointers[key(w[i + 2], w[i + 3])] = w[i + 1];
                if (op == kVariable && w[i + 3] == 2) {
                    const auto it = pointers.find(key(2, strukt));
                    if (it != pointers.end() && it->second == w[i + 1]) block = w[i + 2];
                }
            }
            if (op == kFunction) {
                if (first_function == 0) first_function = at;
                inside = w[i + 2] == entry;
            } else if (inside && op == kLabel && first_label == 0) {
                first_label = w[i + 1];
                code_at = at + n;
            } else if (inside && op == kVariable && code_at == at) {
                code_at = at + n;
            }
            i += n;
        }
        return entry != 0;
    }

    Words head, types, code;
    std::uint32_t id() { return w[3]++; }
    static void put(Words& to, std::uint32_t op, std::initializer_list<std::uint32_t> a) {
        to.push_back(static_cast<std::uint32_t>(a.size() + 1) << 16 | op);
        to.insert(to.end(), a);
    }
    std::uint32_t number(float v) {
        const auto r = id();
        put(types, kConstant, {flt, r, std::bit_cast<std::uint32_t>(v)});
        return r;
    }
    std::uint32_t number(std::int32_t v) {
        const auto r = id();
        put(types, kConstant, {integer, r, static_cast<std::uint32_t>(v)});
        return r;
    }
    std::uint32_t vector(std::uint32_t of, std::uint32_t n) {
        auto& r = vectors[key(of, n)];
        if (r == 0) {
            r = id();
            put(types, kVector, {r, of, n});
        }
        return r;
    }
    std::uint32_t pointer(std::uint32_t storage, std::uint32_t to) {
        auto& r = pointers[key(storage, to)];
        if (r == 0) {
            r = id();
            put(types, kPointer, {r, storage, to});
        }
        return r;
    }
    std::uint32_t op(std::uint32_t what, std::uint32_t type, std::uint32_t a, std::uint32_t b) {
        const auto r = id();
        put(code, what, {type, r, a, b});
        return r;
    }
    std::uint32_t add(std::uint32_t a, std::uint32_t b) { return op(129, flt, a, b); }
    std::uint32_t sub(std::uint32_t a, std::uint32_t b) { return op(131, flt, a, b); }
    std::uint32_t mul(std::uint32_t a, std::uint32_t b) { return op(133, flt, a, b); }
    std::uint32_t dot(std::uint32_t a, std::uint32_t b) { return op(148, flt, a, b); }
    std::uint32_t load(std::uint32_t type, std::uint32_t from) {
        const auto r = id();
        put(code, kLoad, {type, r, from});
        return r;
    }
    std::uint32_t part(std::uint32_t of, std::uint32_t n) {
        const auto r = id();
        put(code, kExtract, {flt, r, of, n});
        return r;
    }
    std::uint32_t xyz(std::uint32_t v4, std::uint32_t v3) {
        const auto r = id();
        put(code, 79, {v3, r, v4, v4, 0, 1, 2});
        return r;
    }
    std::uint32_t glsl(std::uint32_t what, std::uint32_t a) {
        const auto r = id();
        put(code, kExtInst, {flt, r, ext, what, a});
        return r;
    }

    void write() {
        const bool import = ext == 0;
        if (import) {
            ext = id();
        }
        if (integer == 0) {
            integer = id();
            put(types, kInt, {integer, 32, 1});
        }
        if (boolean == 0) {
            boolean = id();
            put(types, kBool, {boolean});
        }
        const auto v3 = vector(flt, 3), v4 = vector(flt, 4), v2 = vector(flt, 2), i2 = vector(integer, 2);
        const auto seen = id();  // gl_FragCoord
        put(types, kVariable, {pointer(1, v4), seen, 1});
        put(head, kDecorate, {seen, 11, 15});
        const auto uniform = pointer(2, v4);
        const auto zero = number(0.f), one = number(1.f), half = number(0.5f), near = number(0.05f), sixteenth = number(1.f / 16);
        const auto n1 = number(1), n2 = number(2), n3 = number(3), which = number(lights);
        auto clamp = [&](std::uint32_t v) {
            const auto r = id();
            put(code, kExtInst, {flt, r, ext, 43, v, zero, one});
            return r;
        };
        std::uint32_t p[kSlots];
        for (int i = 0; i < kSlots; ++i) {
            const auto at = id(), slot = number(kFirstSlot + i);
            put(code, kChain, {uniform, at, block, which, slot});
            p[i] = load(v4, at);
        }
        // p0: the camera, and how much is left out; p1: the way to him, and how far to see through;
        // p2: the height kept, the slope of the edge, the width of the opening.
        const auto place = load(v3, point);
        const auto way = op(131, v3, place, xyz(p[0], v3));
        const auto along = dot(way, xyz(p[1], v3));
        const auto across2 = sub(dot(way, way), mul(along, along));
        const auto max = [&](std::uint32_t a, std::uint32_t b) {
            const auto r = id();
            put(code, kExtInst, {flt, r, ext, 40, a, b});
            return r;
        };
        const auto off = op(136, flt, glsl(31, max(across2, zero)), max(along, near));
        // |moby_light.w|: 0 the level, 1 a moby, 2 one of the menus' and the HUD's. A moby must be well
        // before him: he is one, and so is what he holds and wears.
        const auto kind = glsl(4, part(load(v4, moby), 3));
        const auto spare = id();
        put(code, kSelect, {flt, spare, op(186, boolean, kind, half), number(kMobySpare), zero});
        const auto before = clamp(mul(sub(sub(part(p[1], 3), spare), along), number(1 / 0.3f)));
        const auto within = clamp(mul(sub(part(p[2], 2), off), part(p[2], 1)));
        const auto over = clamp(mul(sub(part(place, 2), part(p[2], 0)), number(1 / 0.45f)));
        const auto hide = mul(mul(part(p[0], 3), before), mul(within, over));
        // An even screen of 4 by 4 pixels.
        const auto c = load(v4, seen);
        const auto flat = id(), pixel = id();
        put(code, 79, {v2, flat, c, c, 0, 1});
        put(code, kToInt, {i2, pixel, flat});
        const auto x0 = id(), y0 = id();
        put(code, kExtract, {integer, x0, pixel, 0}), put(code, kExtract, {integer, y0, pixel, 1});
        auto bits = [&](std::uint32_t what, std::uint32_t a, std::uint32_t b) { return op(what, integer, a, b); };
        constexpr std::uint32_t kRight = 195, kLeft = 196, kOr = 197, kXor = 198, kAnd = 199;
        const auto x = bits(kAnd, x0, n3), y = bits(kAnd, y0, n3), q = bits(kXor, x, y);
        const auto rank = bits(kOr, bits(kOr, bits(kLeft, bits(kAnd, q, n1), n3), bits(kLeft, bits(kAnd, y, n1), n2)),
                               bits(kOr, bits(kAnd, q, n2), bits(kAnd, bits(kRight, y, n1), n1)));
        const auto step = id();
        put(code, 111, {flt, step, rank});
        const auto less = op(186, boolean, hide, mul(add(step, half), sixteenth));
        const auto world = op(184, boolean, kind, number(1.5f));
        const auto gone = op(167, boolean, less, world);
        const auto out = id(), on = id();
        put(code, kMerge, {on, 0}), put(code, kBranchIf, {gone, out, on});
        put(code, kLabel, {out}), put(code, kKill, {});
        put(code, kLabel, {on});

        Words r(w.begin(), w.begin() + 5);
        for (std::size_t i = 5; i < w.size();) {
            const std::uint32_t what = w[i] & 0xFFFFu, n = w[i] >> 16;
            if (i == model_at && import) {
                put(r, kImport, {ext, 0x4C534C47u, 0x6474732Eu, 0x3035342Eu, 0});  // "GLSL.std.450"
            }
            if (i == first_type) r.insert(r.end(), head.begin(), head.end());
            if (i == first_function) r.insert(r.end(), types.begin(), types.end());
            if (i == code_at) r.insert(r.end(), code.begin(), code.end());
            const auto at = r.size();
            r.insert(r.end(), w.begin() + static_cast<std::ptrdiff_t>(i), w.begin() + static_cast<std::ptrdiff_t>(i + n));
            if (i == entry_at) {
                r.push_back(seen);
                r[at] += 1u << 16;
            }
            if (what == kPhi && i > code_at) {
                for (std::size_t k = 4; k < n; k += 2) {
                    if (r[at + k] == first_label) r[at + k] = on;
                }
            }
            i += n;
        }
        w = std::move(r);
    }
};

inline int on_make(void* device, const ModuleInfo* info, const void* allocator, void* module) {
    auto& h = hooks();
    if (info != nullptr && info->code != nullptr) {
        Patch patch(Words(info->code, info->code + info->size / 4));
        bool failed = false;
        if (patch.run(failed)) {
            ModuleInfo mine = *info;
            mine.code = patch.w.data(), mine.size = patch.w.size() * 4;
            if (const int result = h.make(device, &mine, allocator, module); result == 0) {
                ++h.changed;
                return result;
            }
            failed = true;
        }
        h.refused += failed ? 1 : 0;
    }
    return h.make(device, info, allocator, module);
}
inline void on_link(unsigned program) {
    auto& h = hooks();
    {
        const std::lock_guard hold(h.lock);
        if (const auto it = h.programs.find(program); it != h.programs.end()) {
            h.known -= it->second.known() ? 1 : 0;
            h.programs.erase(it);
        }
    }
    h.link(program);
}
inline void give(Hooks& h, unsigned program, Where& where) {
    if (!where.known() && where.tries > 0) {
        --where.tries;
        for (int i = 0; i < kSlots; ++i) {
            where.at[i] = h.location(program, ("terrain_point_lights[" + std::to_string(kFirstSlot + i) + "]").c_str());
        }
        h.known += where.known() ? 1 : 0;
    }
    if (where.known()) {
        for (int i = 0; i < kSlots; ++i) {
            h.uniform(where.at[i], h.next[i][0], h.next[i][1], h.next[i][2], h.next[i][3]);
        }
    }
}
#ifdef CALM_CAMERA_TRACE
inline std::unordered_map<unsigned, int>& uses() { static auto* m = new std::unordered_map<unsigned, int>; return *m; }
inline std::unordered_map<std::uint64_t, int>& threads() { static auto* m = new std::unordered_map<std::uint64_t, int>; return *m; }
inline void count(Hooks& h, unsigned program) {
    std::uint64_t t = 0;
    pthread_threadid_np(nullptr, &t);
    ++threads()[t];
    if (h.programs[program].known()) ++uses()[program];
}
inline void report() {  // every 120 frames, from the game's thread
    static int n = 0;
    if (++n % 120 != 0) return;
    auto& h = hooks();
    std::uint64_t t = 0;
    pthread_threadid_np(nullptr, &t);
    const std::lock_guard hold(h.lock);
    std::fprintf(stderr, "SEE frame %d game thread %llu known %d uses", n, static_cast<unsigned long long>(t), h.known.load());
    for (auto& [p, c] : uses()) std::fprintf(stderr, " %u:%d", p, c);
    std::fprintf(stderr, " threads");
    for (auto& [p, c] : threads()) std::fprintf(stderr, " %llu:%d", static_cast<unsigned long long>(p), c);
    std::fprintf(stderr, "\n");
    uses().clear(), threads().clear();
}
#endif
// The only place that talks to the renderer, and only when it is itself about to draw with a program,
// so always on its own thread: the game's thread, where the camera is, runs beside it.
inline void on_use(unsigned program) {
    auto& h = hooks();
    h.use(program);
    if (program != 0) {
        const std::lock_guard hold(h.lock);
        give(h, program, h.programs[program]);
#ifdef CALM_CAMERA_TRACE
        count(h, program);
#endif
    }
}

// The data of this name in the game's own image, exported or not.
inline std::vector<void*> game_symbols(const char* name) {
    std::vector<void*> found;
    const auto* head = reinterpret_cast<const mach_header_64*>(_dyld_get_image_header(0));
    const auto slide = static_cast<std::uintptr_t>(_dyld_get_image_vmaddr_slide(0));
    const symtab_command* table = nullptr;
    std::uintptr_t base = 0;
    const char* at = reinterpret_cast<const char*>(head + 1);
    for (std::uint32_t i = 0; i < head->ncmds; ++i) {
        const auto* c = reinterpret_cast<const load_command*>(at);
        if (c->cmd == LC_SYMTAB) {
            table = reinterpret_cast<const symtab_command*>(c);
        } else if (c->cmd == LC_SEGMENT_64) {
            const auto* s = reinterpret_cast<const segment_command_64*>(c);
            if (std::strcmp(s->segname, SEG_LINKEDIT) == 0) base = s->vmaddr + slide - s->fileoff;
        }
        at += c->cmdsize;
    }
    if (table == nullptr || base == 0) {
        return found;
    }
    const auto* all = reinterpret_cast<const nlist_64*>(base + table->symoff);
    const char* names = reinterpret_cast<const char*>(base + table->stroff);
    for (std::uint32_t i = 0; i < table->nsyms; ++i) {
        if ((all[i].n_type & N_STAB) == 0 && (all[i].n_type & N_TYPE) == N_SECT && std::strcmp(names + all[i].n_un.n_strx, name) == 0) {
            found.push_back(reinterpret_cast<void*>(all[i].n_value + slide));
        }
    }
    return found;
}

// While the mods load: the renderer is there, the world's shaders are not yet.
inline void install() {
    auto& h = hooks();
    if (h.make != nullptr) {
        return;
    }
    auto find = [](const char* name) { return dlsym(RTLD_DEFAULT, name); };
    auto* use = static_cast<Program*>(find("_ZN7openrac2gl12glUseProgramE"));
    auto* link = static_cast<Program*>(find("_ZN7openrac2gl13glLinkProgramE"));
    // As these pointers are now. Later the game puts a layer over them that picks a variant of a
    // program at each draw, and does not tell of those.
    const auto* location = static_cast<Location*>(find("_ZN7openrac2gl20glGetUniformLocationE"));
    const auto* uniform = static_cast<Uniform4*>(find("_ZN7openrac2gl11glUniform4fE"));
    MakeModule* make = nullptr;  // SDL has one of the same name, unused
    for (void* p : game_symbols("_vkCreateShaderModule")) {
        if (*static_cast<MakeModule*>(p) != nullptr) make = static_cast<MakeModule*>(p);
    }
    if (!use || !link || !location || !uniform || !make || !*use || !*link || !*location || !*uniform) {
        return;
    }
    // Others call through here from now on, so this code stays, whatever happens to the mod.
    Dl_info self{};
    if (dladdr(reinterpret_cast<const void*>(&on_use), &self) == 0
        || dlopen(self.dli_fname, RTLD_NOW | RTLD_NODELETE) == nullptr) {
        return;
    }
    h.location = *location, h.uniform = *uniform;
    h.use = *use, h.link = *link, h.make = *make;
    *use = on_use, *link = on_link, *make = on_make;
}
// The world is drawn with changed shaders that get their values.
inline bool ready() {
    const auto& h = hooks();
    return h.changed > 0 && h.refused == 0 && h.known > 0;
}
inline void off() {
    auto& h = hooks();
    const std::lock_guard hold(h.lock);
    std::memset(h.next, 0, sizeof h.next);
}
// The mod goes, perhaps with the renderer gone before it: nothing is drawn or called here.
inline void leave() {
    auto& h = hooks();
    const std::lock_guard hold(h.lock);
    std::memset(h.next, 0, sizeof h.next);
}
// From the next picture on. `wide` 0 to 1: a narrow way to him, or nearly the whole picture.
inline void set(const float eye[3], const float him[3], float feet, float wide) {
    auto& h = hooks();
    const float way[3] = {him[0] - eye[0], him[1] - eye[1], him[2] - eye[2]};
    const float far = std::max(std::sqrt(way[0] * way[0] + way[1] * way[1] + way[2] * way[2]), 0.01f);
    float most = 0.7f, hide = 0.8f;
#ifdef CALM_CAMERA_TRACE
    if (const char* v = std::getenv("SEE_WIDE")) most = std::strtof(v, nullptr);
    if (const char* v = std::getenv("SEE_HIDE")) hide = std::strtof(v, nullptr);
#endif
    const float opening = 0.24f + (most - 0.24f) * wide;
    const std::lock_guard hold(h.lock);
    for (int i = 0; i < 3; ++i) {
        h.next[0][i] = eye[i], h.next[1][i] = way[i] / far;
    }
    h.next[0][3] = hide, h.next[1][3] = far - 0.2f;
    h.next[2][0] = feet + 0.15f, h.next[2][1] = 1 / (0.3f * opening), h.next[2][2] = opening;
}

}  // namespace see_through
