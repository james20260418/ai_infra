// 场景脚本共享小工具：素材/输出目录与环境变量覆盖。
#ifndef JPOV_TEST_AUDIO_SCENE_COMMON_H_
#define JPOV_TEST_AUDIO_SCENE_COMMON_H_

#include <cstdlib>
#include <filesystem>
#include <string>

namespace scene {

inline std::string EnvOr(const char* name, const std::string& fallback) {
    const char* v = std::getenv(name);
    return (v != nullptr && v[0] != '\0') ? std::string(v) : fallback;
}

inline std::string AssetDir() {
    return EnvOr("JPOV_AUDIO_ASSETS", "tools/jpov/test/audio/assets");
}

inline std::string OutputDir() {
    // bazel run 的 cwd 是 runfiles 目录；BUILD_WORKSPACE_DIRECTORY 指向真实工作区根。
    const std::string ws = EnvOr("BUILD_WORKSPACE_DIRECTORY", "");
    const std::string fallback =
        ws.empty() ? std::string("output/audio_scenes") : ws + "/output/audio_scenes";
    return EnvOr("JPOV_AUDIO_OUT", fallback);
}

inline std::string EnsureOutputDir() {
    const std::string dir = OutputDir();
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    return dir;
}

}  // namespace scene

#endif  // JPOV_TEST_AUDIO_SCENE_COMMON_H_
