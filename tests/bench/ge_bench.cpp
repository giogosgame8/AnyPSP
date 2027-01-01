// Speed and results of the software renderer.
//
//   anypsp_ge_bench                      draws typical scenes and prints the time of each
//   anypsp_ge_bench random N             draws N random scenes and prints a checksum of video
//                                        memory for each, to compare two versions of the renderer
//
//   anypsp_ge_bench compare N            draws N random scenes on the CPU and on the graphics card
//                                        and counts the bytes of video memory that differ
//   anypsp_ge_bench reflections N        the same with textures that were drawn before
//
// With ANYPSP_GPU=1 the graphics card draws. The number of threads can follow at the end. 0 draws every shape at once.
#include "bench/ge_scenes.hpp"
#include "gpu/shape_drawer.hpp"

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <cstdlib>
#include <string>

namespace {

using anypsp_test::Scene;

int g_threads = -1; // the renderer's own choice

bool use_card(Scene& scene) {
    static bool told = false;
    std::string problem;
    scene.ge.set_drawer(anypsp::gpu::make_shape_drawer(problem, std::filesystem::temp_directory_path() / "anypsp_bench_shaders.bin"));
    if (!scene.ge.has_drawer() && !std::exchange(told, true)) std::printf("No graphics card: %s\n", problem.c_str());
    return scene.ge.has_drawer();
}

void set_up(Scene& scene) {
    if (std::getenv("ANYPSP_GPU")) use_card(scene);
    scene.ge.set_deferred(g_threads != 0);
    if (g_threads > 0) scene.ge.set_threads(static_cast<uint32_t>(g_threads));
}

template <typename Draw>
void time_scene(const char* name, Draw draw) {
    Scene scene(1);
    set_up(scene);
    using Clock = std::chrono::steady_clock;
    const auto begin = Clock::now();
    int frames = 0;
    double ms = 0.0;
    while (ms < 1000.0) {
        scene.clear();
        draw(scene);
        scene.ge.on_finish();
        if (scene.ge.has_drawer()) scene.ge.flush(); // or it would only collect work
        ++frames;
        ms = std::chrono::duration<double, std::milli>(Clock::now() - begin).count();
    }
    std::printf("%-34s %8.2f ms per frame   %016llx\n", name, ms / frames,
                static_cast<unsigned long long>(scene.checksum()));
}

/// A wavy floor of small triangles.
void mesh(Scene& scene, uint32_t cells) {
    const auto step = 8.0f / static_cast<float>(cells);
    for (uint32_t row = 0; row < cells; ++row) {
        for (uint32_t i = 0; i <= cells; ++i) {
            for (uint32_t side = 0; side < 2; ++side) {
                const float x = static_cast<float>(i) * step - 4.0f, z = -2.0f - static_cast<float>(row + side) * step;
                scene.vertex(x, z, 0xFF000000u | (i * 0x040302u), x, static_cast<float>((i * row) % 7) * 0.1f - 1.0f, z);
            }
        }
        scene.draw(4, false);
    }
}

void typical() {
    time_scene("clear only", [](Scene&) {});
    time_scene("4 full screens, texture", [](Scene& s) {
        for (int i = 0; i < 4; ++i) {
            s.texture(static_cast<uint32_t>(i) * 0x40000, 3, 8, 8, true);
            s.vertex(0, 0, 0xFFFFFFFF, 0, 0, 0);
            s.vertex(1, 1, 0xFFFFFFFF, 480, 272, 0);
            s.draw(6, true);
        }
    });
    time_scene("4 full screens, blended", [](Scene& s) {
        s.set(0x21, 1);
        s.set(0xDF, 0x32);
        for (int i = 0; i < 4; ++i) {
            s.texture(static_cast<uint32_t>(i) * 0x40000, 5, 8, 8, true);
            s.vertex(0, 0, 0x80FFFFFF, 0, 0, 0);
            s.vertex(1, 1, 0x80FFFFFF, 480, 272, 0);
            s.draw(6, true);
        }
        s.set(0x21, 0);
    });
    time_scene("400 sprites, 20 textures", [](Scene& s) {
        s.set(0x21, 1);
        s.set(0xDF, 0x32);
        for (uint32_t i = 0; i < 400; ++i) {
            s.texture((i % 20) * 0x4000, 5, 7, 7, false);
            const auto x = static_cast<float>(i * 37 % 440), y = static_cast<float>(i * 53 % 240);
            s.vertex(0, 0, 0xC0FFFFFF, x, y, 0);
            s.vertex(1, 1, 0xC0FFFFFF, x + 32, y + 32, 0);
            s.draw(6, true);
        }
        s.set(0x21, 0);
    });
    time_scene("20,000 triangles, texture, depth", [](Scene& s) {
        s.set(0x23, 1);
        s.set(0xDE, 7);
        s.texture(0, 3, 8, 8, true);
        mesh(s, 100);
        s.set(0x23, 0);
    });
    time_scene("20,000 corners, 4 near lights", [](Scene& s) {
        s.set(0x17, 1);
        for (uint32_t light = 0; light < 4; ++light) {
            s.set(0x18 + light, 1);
            s.set(0x5F + light, 0x101); // near, with highlights
            for (uint32_t i = 0; i < 3; ++i) s.set_float(0x63 + light * 3 + i, static_cast<float>((light + i) % 3) - 1.0f);
            s.set_float(0x7B + light * 3, 1.0f);
            s.set(0x90 + light * 3, 0x604020);
            s.set(0x91 + light * 3, 0x204060);
        }
        s.set(0x56, 0xFFFFFF);
        s.set(0x57, 0xFFFFFF);
        s.set_float(0x5B, 8.0f);
        mesh(s, 100);
        s.set(0x17, 0);
    });
    time_scene("100 curved surfaces", [](Scene& s) {
        s.set(0x36, 0x0808);
        for (uint32_t patch = 0; patch < 100; ++patch) {
            for (uint32_t i = 0; i < 16; ++i) {
                const auto x = static_cast<float>(patch % 10 * 3 + i % 4), y = static_cast<float>(patch / 10 * 3 + i / 4);
                s.vertex(x, y, 0xFF000000u | (i * 0x0F0E0Du), x * 0.25f - 4.0f, y * 0.15f - 2.0f, -5.0f - static_cast<float>(i % 3));
            }
            s.set(0x12, 3u | (7u << 2) | (3u << 7));
            s.ge.on_curve(false, 0x404, s.start, 0);
            s.start = s.at;
        }
        s.start = s.at = anypsp_test::kVertices;
    });
    time_scene("5,000 lines", [](Scene& s) {
        for (uint32_t i = 0; i < 10000; ++i) {
            s.vertex(0, 0, 0xFF000000u | (i * 0x030201u), static_cast<float>(i * 37 % 480), static_cast<float>(i * 53 % 272), 0);
        }
        s.draw(1, true);
    });
}

/// Without the card: shapes that wait for each other and are shared between threads, against one after the other.
int compare(int count, bool reflections, int first, bool with_card) {
    uint64_t total = 0, large = 0, scenes = 0;
    for (int seed = first; seed < first + count; ++seed) {
        Scene cpu(static_cast<uint32_t>(seed)), card(static_cast<uint32_t>(seed));
        set_up(cpu);
        card.ge.set_deferred(true);
        if (with_card && !use_card(card)) return 1;
        for (Scene* scene : {&cpu, &card}) {
            if (reflections) anypsp_test::draw_reflections(*scene), scene->ge.on_finish(), scene->ge.flush();
            else anypsp_test::draw_random(*scene);
        }
        const uint8_t *a = cpu.mem.host_ptr(0x04000000, 0x200000), *b = card.mem.host_ptr(0x04000000, 0x200000);
        uint32_t differ = 0;
        for (uint32_t i = 0; i < 0x200000; ++i) {
            if (a[i] == b[i]) continue;
            if (differ == 0) std::printf("first at %06X: %02X and %02X\n", i, a[i], b[i]);
            ++differ;
            if (std::abs(a[i] - b[i]) > 8) ++large;
        }
        if (differ) std::printf("scene %d: %u bytes differ\n", seed, differ), ++scenes;
        total += differ;
    }
    std::printf("%llu of %d scenes differ, %llu bytes, %llu by more than 8\n", static_cast<unsigned long long>(scenes), count,
                static_cast<unsigned long long>(total), static_cast<unsigned long long>(large));
    return 0;
}

} // namespace

int main(int argc, char** argv) {
    if (argc >= 3 && std::string(argv[1]) == "compare") return compare(std::atoi(argv[2]), false, argc >= 4 ? std::atoi(argv[3]) : 1, true);
    if (argc >= 3 && std::string(argv[1]) == "threads") return compare(std::atoi(argv[2]), false, argc >= 4 ? std::atoi(argv[3]) : 1, false);
    if (argc >= 3 && std::string(argv[1]) == "reflections") return compare(std::atoi(argv[2]), true, argc >= 4 ? std::atoi(argv[3]) : 1, true);
    const bool random = argc >= 3 && std::string(argv[1]) == "random";
    const int threads = random ? 3 : 1;
    if (argc > threads) g_threads = std::atoi(argv[threads]);
    if (!random) {
        typical();
        return 0;
    }
    const int count = std::atoi(argv[2]);
    for (int seed = 1; seed <= count; ++seed) {
        Scene scene(static_cast<uint32_t>(seed));
        set_up(scene);
        std::printf("%d %016llx\n", seed, static_cast<unsigned long long>(anypsp_test::draw_random(scene)));
    }
    return 0;
}
