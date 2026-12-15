#include "p2_bootstrap.hpp"

#if defined(P2_ANDROID_APP)
#include <SDL3/SDL_main.h>
#endif

int main(int argc, char **argv) {
    const p2_psp::ProfileIdentity identity{
        .id = "p2ep",
        .title = "Persona 2: Eternal Punishment",
        .disc_id = "NPJH-50581",
        .save_id = "NPJH50581",
        .ram_mb = 64u,
        .sim_hz = 30u,
        .skip_install_data = true,
        .discord_app_id = "1577642084352131083",
        .discord_large_image = "p2ep_cover",
    };
    return p2_psp::run_bootstrap(identity, argc, argv);
}
