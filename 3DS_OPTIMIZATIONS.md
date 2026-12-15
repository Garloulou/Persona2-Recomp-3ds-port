# Optimisations 3DS & Portage vers un Renderer GPU (`citro3d` / PICA200)

Document de référence pour optimiser le portage Nintendo 3DS (`p2is.3dsx`) de *Persona 2: Innocent Sin* (`ULES-01557`), issu des mesures réalisées dans Azahar.

---

## État mesuré du dernier build

- **Binaire** : `out/3ds-p2is/bin/p2is.3dsx` (`21 973 100` octets / ~21 Mio, 38 unités AOT en `-Os` + interpréteur fallback).
- **Rendu** : fond noir corrigé (via `call.has_vertex_color ? src.color : call.material_color`).
- **Performance (frames 0→60)** : `frames=60 elapsed_ms=4405` (~**13,6 FPS** en moyenne, ~**14,5 FPS** sur les frames 30→60, `last_blit_ms=5`).
- **Coût GPU logiciel (`draws.log`)** : `total_draws=1000 total_gpu_ms=2595.2` (~43 %–59 % du temps de frame reste consommé par `SoftwareGpu`).
- **Mémoire (`boot.log`)** : `[3ds-mem] app_size=96 MiB, app_free=0 MiB, linear_free=0 MiB` sous Azahar (32 MiB RAM PSP + 2 MiB VRAM + `.3dsx` + tables `Runtime`).

---

## Peut-on passer à un Renderer GPU matériel (`citro3d` / PICA200) ?

**Oui, tout à fait.** Le toolchain déjà installé dispose déjà des composants nécessaires (`citro3d.h`, `libcitro3d.a`, et `picasso.exe` pour compiler les vertex shaders PICA200), et l'architecture du projet est déjà découplée du backend graphique :

- `gpu::GeState` (`profiles/p2_common/host/p2_ge_state.cpp`) décode les display lists PSP en `gpu::DrawCall` et `gpu::BlockTransfer` indépendants du renderer via `set_draw_sink()` et `set_transfer_sink()`.
- Il existe déjà deux backends GPU matériels comme modèles dans le dépôt : `p2_sdl_gpu.cpp` (Vulkan/SDL3) et `p2_d3d11_gpu.cpp` (Direct3D 11).

### Ce que `citro3d` apporterait immédiatement
1. **Suppression du goulot CPU de rasterisation** : les quads plein écran, sprites, UI, textes et la géométrie 3D seront rasterisés en matériel par le PICA200 (~`0–2 ms` de CPU au lieu de `40+ ms/frame`).
2. **Suppression de `extract_framebuffer_rgba()` et du downscale CPU** : `C3D_RenderTarget` rend directement dans la cible `400×240` (sans buffer intermédiaire `frame_rgba_` de ~522 Kio ni boucle de conversion pixel par pixel).
3. **Libération du CPU pour la logique PSP + audio** : objectif 30 FPS constant (cadence native de Persona 2 IS, `sim_hz = 30`).

### Architecture recommandée pour `p2_3ds_gpu.cpp`
- **CMake (`profiles/p2_common/cmake/p2_host.cmake`)** : lier `-lcitro3d` avant `-lctru` et compiler les vertex shaders `.v.pica` avec `picasso.exe` en `.shbin` embarqués (ou en en-tête C++).
- **Vertex Shaders (`.v.pica`)** :
  - Un shader **2D (`through = true`)** : prend `(x, y, z)`, `(u, v)`, `color` déjà en espace écran PSP `480×272` et applique une matrice ortho `480×272` adaptée au framebuffer 3DS (avec rotation 90° intégrée dans la projection PICA200 ou gérée par `C3D_RenderTarget`).
  - Un shader **3D (`through = false`)** : multiplie par `mvp` (ou `proj * view * world`) en registres uniforms `FVUNIFORM`.
- **Pipeline / États PICA200 (`C3D_TexEnv`, `C3D_AlphaBlend`, `C3D_DepthTest`)** :
  - `texture.function` (`0=MODULATE`, `1=DECAL`, `2=BLEND`, `3=REPLACE`) et `alpha_from_texture` (`TCC`) mappés sur les stages TEV (`C3D_TexEnvSrc` / `C3D_TexEnvOpRgb` / `C3D_TexEnvOpAlpha`).
  - `blend` (`SRC_ALPHA / INV_SRC_ALPHA`, additif `df=6/8`, `1-DST_ALPHA` `df=5`) mappé via `C3D_AlphaBlend`.
  - `alpha_test` mappé via `C3D_AlphaTest`.
  - `depth.test_enabled` / `depth.write_enabled` / `depth.function` mappés via `C3D_DepthTest`.
  - `viewport.scissor_*` mappé via `C3D_SetScissor` (en tenant compte de l'échelle `480×272 → 400×240` et de l'orientation PICA200).
- **Textures PICA200** :
  - Décoder en formats 16/32-bit puis convertir au **swizzle Morton 8×8** du PICA200 et inverser l'axe Y si nécessaire, stockés en **VRAM (`vramAlloc`)** en priorité puis `linearAlloc`.
- **VBO dynamique par frame** :
  - Pré-allouer un buffer circulaire en `linearAlloc` (ex : ~1–2 Mio) pour pousser les sommets des `DrawCall` de la frame sans `malloc` par draw.

### Points délicats PICA200 à anticiper
1. **Format Morton PICA200** : le GPU 3DS exige des textures swizzlées au format Morton 8×8 (pas le swizzle PSP 16×8 octets) et des dimensions puissances de 2 (déjà vrai pour la majorité des textures PSP, mais les textures NPOT nécessitent un padding ou ajustement UV).
2. **Double-buffering / Render-to-Texture PSP (`fb=0x04000000` vs `0x04088000`)** : mapper chaque adresse framebuffer PSP utilisée (`target.color_address`) soit sur la cible principale, soit sur une `C3D_RenderTarget` secondaire si le jeu lit ensuite le framebuffer comme texture (effets post-process / captures d'écran).
3. **Gestion `linearAlloc` + `vramAlloc`** : la 3DS n'a que 6 Mio de VRAM hardware et un `linearHeap` partagé avec la RAM application. Prévoir un cache textures strict (LRU avec limite d'octets, ex : 4–6 Mio) et libérer immédiatement les anciennes textures via `C3D_TexDelete`.
4. **Vertex lighting (`lighting_enabled`)** : si les scènes 3D utilisent l'éclairage matériel PSP, soit l'évaluer dans le shader `.v.pica` (ou `C3D_LightEnv`), soit garder un fallback CPU sur `lighting_enabled`.

---

## Liste complète des optimisations à faire

### A. `SoftwareGpu` CPU (`profiles/p2_common/host/p2_soft_gpu.cpp`) *(si on optimise avant ou en complément de `citro3d`)*
1. **Fusionner / sauter les double-clears** : `draws.log` montre 2 `clear_mode=1` consécutifs par frame sur le même `fb`. Sauter le second clear si le rectangle/couleur/flags sont identiques, ou le sauter si un quad opaque plein écran suit immédiatement.
2. **Remplissage `memset` sur les quads noirs opaques (`draw#4..7`)** : quand `black_vtx` (`sr=sg=sb=0`) et `ta == 255` sur tout un quad sans test de profondeur, remplacer la boucle pixel par un simple masque/zero-fill par ligne.
3. **Accélérer `raster_triangle_t` (scènes 3D donjons/combats)** :
   - Remplacer les barycentriques flottantes par pixel par une interpolation incrémentale en **virgule fixe 16.16** précalculée par triangle (`du_dx`, `dv_dx`, `dz_dx`, `dr_dx...`).
   - Déréférencer `fb_row` et `z_row` une fois par scanline `py` (hors boucle `px`).
   - Ajouter un chemin rapide pour `affine_uv` + `DepthTest=true` sans passer par `shade_pixel_t`.
4. **Spécialiser `kBlendInvDstAlpha` (`sf=2, df=5`)** : utilisé dès l'écran de chargement (`draw#49`), actuellement bloqué dans le chemin générique `blend_abgr_general` avec `switch` par pixel.
5. **Rasteriser / clipper directement pour `400×240`** ou en demi-résolution optionnelle (-26 % de pixels en `400×240` vs `480×272`).
6. **Mini-cache LRU de clés texture (O(1))** avant de calculer `gpu::texture_key` (évite de re-hasher les texels en RAM quand la même texture revient plusieurs fois dans la frame).
7. **Décodage partiel / tuilé des grandes planches `256×256`** : beaucoup de sprites (`draw#48`, `draw#300`) ne lisent qu'une zone `16×16` ou `58×9` dans une grande texture `256×256` CLUT.
8. **Chemin écriture directe pour targets 16-bit (`format != 3`)** dans `raster_sprite_t` si des render targets `5650`/`5551`/`4444` apparaissent en jeu.
9. **Fusionner `extract_framebuffer_rgba()` + `ctr_host_present_rgba()`** : lire directement le framebuffer PSP en RAM/VRAM et écrire directement en framebuffer 3DS sans buffer intermédiaire `frame_rgba_` (~522 Kio).

---

### B. Réduction agressive de la RAM *(critique pour Old 3DS ~64–80 Mio et pour libérer `app_free`)*
10. **Supprimer les unités AOT US inutiles de `_p2is_3ds_hot_units`** (`profiles/p2is/CMakeLists.txt` + `generated_3ds_hot_registry.cpp`) : profiler une partie EU complète (`ULES-01557`) et retirer les unités US de l'ancienne liste qui ne s'exécutent jamais. Économie estimée : **~5–8 Mio** de `.text/.rodata` en RAM *(ne recompile pas les grosses unités, juste le registre + link)*.
11. **Fusionner `direct_functions_` et `direct_chainable_` dans `src/runtime.cpp`** :
    - Ces deux vecteurs couvrent tout l'EBOOT (~3,5 Mio PSP) en double (~`7–8 Mio` de tables).
    - Remplacer `direct_chainable_` par un bitset (`N/8` octets = ~110 Kio) ou le bit poids faible du pointeur `RecompiledFunction`. **Gain : ~3,5–4 Mio de RAM.**
12. **Remplacer `Runtime::functions_` (`std::unordered_map<uint32_t, FunctionEntry>`)** dans `src/runtime.cpp` :
    - `FunctionEntry` alloue une `std::string name` par fonction AOT (~2 500–4 000 allocations heap `newlib`).
    - Sur `__3DS__`, utiliser un tableau plat trié `(addr, fn)` sans stocker les noms des fonctions `recomp_unit_*` (garder les noms uniquement pour les ~212 imports). **Gain : ~0,5–1 Mio + moins de fragmentation heap.**
13. **Libérer `NidRegistry` après résolution des imports** dans `profiles/p2_common/host/p2_bootstrap.cpp` : `nids.csv` contient des milliers de chaînes inutiles une fois les 212 imports liés au boot.
14. **Plafonner le cache de textures de `SoftwareGpu` en octets** (ex : max `4 Mio` de texels, ou `kMaxCachedTextures = 24..32` sur `__3DS__`) au lieu de 48 entrées arbitraires (48 textures 512×512 feraient encore 48 Mio).
15. **Allouer `SoftwareGpu::depth_buffer_` (`278 Kio`) à la demande (`lazy`)** uniquement dès qu'un draw active `depth.test_enabled` ou `depth.write_enabled`.
16. **Passer l'écran haut 3DS en `GSP_RGB565_OES`** au lieu de `GSP_BGR8_OES` dans `profiles/p2_common/host/p2_3ds_host.cpp` (-192 Kio de `linearAlloc`) et réduire `__ctru_linear_heap_size` vers `1024u * 1024u` (`1 Mio`) avec `kAudioChannels = 4`, `kAudioBufCount = 2`, `kAudioBufFrames = 1024`.
17. **Mesurer la vraie RAM heap libre via `mallinfo().fordblks`** : `osGetMemRegionFree()` peut afficher `0 MiB` dès que `newlib` `_sbrk` a réservé le bloc `APPLICATION` dans son allocateur interne.
18. **Packaging `.cia` avec mode mémoire étendue (`ExtMemoryMode` / `MODE3`)** pour Old 3DS si le Homebrew Launcher `.3dsx` n'expose pas assez de RAM `APPLICATION`.

---

### C. CPU, AOT & Interpréteur (`src/runtime.cpp`, `src/interpreter.cpp`, `profiles/p2is/`)
19. **Compiler les unités chaudes restantes vues dans `perf.log` (`frames=60`)** *(quand tu auras le temps pour un build AOT)* :
    - Prioritaires : `0108`, `0032`, `0017`, `0027`, `0031`, `0020`, `0131`, `0036`, `0033`, `0034`, `0104`, `0026`, `0130`, `0204`.
20. **Compiler les 4–6 unités les plus chaudes (`0143, 0206, 0139, 0140`) en `-O2`** plutôt que `-Os` (tout en gardant les autres en `-Os` pour la taille mémoire et le cache I-cache 16 Kio ARM11).
21. **Désactiver le profiling `g_entry_profile` (`std::unordered_map`) dans `src/interpreter.cpp`** en release (`note_entry`/`charge_entry` font un lookup hash à chaque entrée de bloc interprété).
22. **Activer `PSPRECOMP_AOT_PRODUCTION_FASTPATHS` sur 3DS** dans `src/runtime.cpp` : supprime `count_pc()`, compteurs de dispatch et checks de hooks sur chaque `invoke_chained_call` / `invoke_chained_unit`.
23. **Régler `g_budget` dans `src/interpreter.cpp`** (`8192u` → `16384u` ou profilé) pour limiter les allers-retours `interpret_allegrex` ↔ `Runtime::run()` sur les grosses boucles interprétées.
24. **Activer `osSetSpeedupEnable(true)`** au démarrage dans `ctr_host_init_early()` (`p2_3ds_host.cpp`) : sans effet sur Old 3DS, active **804 MHz + cache L2 sur New 3DS** (gain ×3 immédiat sur New 3DS).
25. **Passer les fichiers hôtes chauds (`p2_soft_gpu.cpp`, `src/runtime.cpp`, `src/interpreter.cpp`, `p2_ge_state.cpp`) en `-O3 -fomit-frame-pointer`**.

---

### D. Affichage, Blit & Pacing (`profiles/p2_common/host/p2_3ds_host.cpp`, `p2_sdl_host.cpp`)
26. **Blit `GSP_RGB565_OES` (16-bit)** : écrire un `uint16_t` aligné au lieu de 3 octets (`B, G, R`) divise par ~2 le coût mémoire/cache du transfert écran.
27. **Écrire vers le framebuffer en mémoire uncached ou via DMA (`GX_DisplayTransfer`)** si disponible, pour ne pas polluer le cache D-cache 16 Kio du CPU ARM11.
28. **Vérifier qu'aucun `sleep_for` / pacing PC dans `p2_sdl_host.cpp` ne freine la boucle** tant que le framerate est inférieur à `30 Hz`.
29. **Désactiver le rafraîchissement console texte continu sur l'écran du bas** en jeu (`std::printf`/`std::cout` pendant les chargements ralentissent la frame via le rendu texte software de `consoleInit`).

---

### E. GE State & Décodage (`profiles/p2_common/host/p2_ge_state.cpp`, `p2_texture_decode.cpp`)
30. **Fusionner `unswizzle()` + `decode_texels()` en une passe directe** dans `p2_texture_decode.cpp` : supprime 2 copies temporaires de la texture à chaque décodage (`data` + `unswizzle` scratch).
31. **Dérouler par mots 32-bit (`uint32_t`) les boucles `Clut8`, `Clut4`, `Rgba5551`, `Rgba4444`** (1 lecture 32-bit = 4 texels CLUT8 ou 8 texels CLUT4).
32. **Éviter la conversion float↔uint8 des couleurs et coordonnées 2D (`through=1`)** entre `GeState::draw_primitive` et `SoftwareGpu` pour les quads non indexés.
33. **Mettre en cache `mvp = projection * view * world`** dans `GeState` / `SoftwareGpu` au lieu de recalculer deux produits matriciels `4×4` à chaque draw 3D quand la matrice n'a pas changé.

---

### F. I/O ISO, Audio (`ndsp` / SAS / ATRAC3+) & Kernel HLE
34. **Optimiser `g_3ds_import_stubs` dans `profiles/p2_common/host/p2_bootstrap.cpp`** : remplacer le lookup `std::unordered_map` à chaque appel HLE/syscall PSP par une table indexée par `(pc - stub_base) >> 3` (O(1), zéro hash).
35. **Optimiser la lecture ISO (`profiles/p2_common/host/p2_iso.cpp`)** : utiliser `FILE *` avec gros tampon `setvbuf` (32 Kio) si `std::ifstream` sur `sdmc:/` fait trop d'appels `FSUSER` de petite taille.
36. **Déporter l'audio ou le rendu sur le Core 1 (`threadCreate` sur core #1 avec `APT_SetAppCpuTimeLimit`)** : aujourd'hui tout tourne sur le Core 0 ; déplacer le mixage `p2_sas_core.cpp` / `p2_hle_audio_codecs.cpp` (ou la rasterisation) sur le Core 1 libère du temps CPU sur Core 0 même sur Old 3DS.
37. **Alléger le DSP audio (`p2_sas_core.cpp`)** sur 3DS (ex : rééchantillonnage linéaire simple, désactivation optionnelle de la réverbération si trop coûteuse en combat).

---

### G. Nettoyage Debug Immédiat *(compil ~10 s, zéro grosse unité)*
38. **Retirer `sdmc:/3ds/p2is/draws.log` et le chrono `steady_clock::now()` par draw** dans `p2_soft_gpu.cpp` (supprime l'I/O SD et la mesure horloge à chaque draw).
39. **Retirer `perf.log`, `frame30.ppm`, `frame60.ppm` et l'ouverture/fermeture `boot.log` à chaque `ctr_host_log()`** dans `p2_3ds_host.cpp`.
40. **Ne jamais modifier les headers sous `include/psprecomp/`** lors des itérations rapides afin de garder des builds de 10–20 secondes sur `profiles/p2_common/host/*.cpp` et `src/runtime.cpp`.
