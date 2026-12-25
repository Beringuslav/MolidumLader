#pragma warning(push)
#pragma warning(disable: 4201 4706 4996)
#include <modloader/modloader.hpp>
#pragma warning(pop)
#include <cstring>

namespace {
const char* g_extensions[] = {"dat", nullptr};
const uint64_t kExpectedBehaviour = 0x8877665544332211ull;

class LegacyCppFixture : public modloader::basic_plugin {
public:
    const info& GetInfo() override {
        static const info plugin_info = {
            "Legacy C++ Fixture", "2.0", "MolidumLader C++ fixture", 38, g_extensions
        };
        return plugin_info;
    }
    bool OnStartup() override {
        // The original loader populates these fields after GetPluginData and
        // before OnStartup. The x86 worker must preserve that exact contract.
        if (!loader || !loader->gamepath || !Log || !data ||
            !data->name || !data->name[0] ||
            !data->author || std::strcmp(data->author, "MolidumLader C++ fixture") != 0 ||
            !data->version || std::strcmp(data->version, "2.0") != 0)
            return false;
        Log("legacy C++ basic_plugin startup marker");
        return true;
    }
    bool OnShutdown() override {
        if (Log) Log("legacy C++ basic_plugin shutdown marker");
        return true;
    }
    int GetBehaviour(modloader::file& file) override {
        if (_stricmp(file.filext(), "dat") != 0)
            return MODLOADER_BEHAVIOUR_NO;
        file.behaviour = kExpectedBehaviour;
        return MODLOADER_BEHAVIOUR_YES;
    }
    bool InstallFile(const modloader::file& file) override {
        return file.behaviour == kExpectedBehaviour;
    }
    bool ReinstallFile(const modloader::file& file) override {
        return file.behaviour == kExpectedBehaviour;
    }
    bool UninstallFile(const modloader::file& file) override {
        return file.behaviour == kExpectedBehaviour;
    }
    void Update() override {}
};

LegacyCppFixture g_fixture;
}
REGISTER_ML_PLUGIN(g_fixture);
