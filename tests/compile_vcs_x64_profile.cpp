#include "modloader/vcs_x64/target_profile.hpp"
#include "modloader/vcs_x64/iat_hook.hpp"
#include "modloader/vcs_x64/inline_hook.hpp"
#include "modloader/vcs_x64/entity_vtables.hpp"
#include "modloader/vcs_x64/menu_table_runtime.hpp"
#include "modloader/vcs_x64/remote_hook_manager.hpp"

int main() {
    modloader::vcs_x64::TargetProfile profile{};
    modloader::vcs_x64::BootstrapProfile bootstrap{};
    modloader::vcs_x64::IatHook hook{};
    const bool is_entity = modloader::vcs_x64::IsProfiledEntityObject(profile, nullptr);
    const bool bootstrap_valid = modloader::vcs_x64::ValidateBootstrapTarget(nullptr, bootstrap);
    return (profile.module == nullptr && bootstrap.module == nullptr &&
            !hook.installed && !is_entity && !bootstrap_valid) ? 0 : 1;
}
