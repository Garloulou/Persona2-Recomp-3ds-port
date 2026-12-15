#include "p2_bootstrap.hpp"

#if defined(P2_ANDROID_APP)
#include <SDL3/SDL_main.h>
#endif

int main(int argc, char **argv) {
    const p2_psp::ProfileIdentity identity{
        .id = "p2is",
        .title = "Persona 2: Innocent Sin",
        .disc_id = "ULUS-10584",
        .save_id = "ULUS10584",
#if defined(__3DS__)
        .ram_mb = 32u,
#else
        .ram_mb = 64u,
#endif
        .sim_hz = 30u,
        .skip_install_data = true,
        .discord_app_id = "1577640882298028225",
        .discord_large_image = "p2is_cover",
    };
    return p2_psp::run_bootstrap(identity, argc, argv);
}
