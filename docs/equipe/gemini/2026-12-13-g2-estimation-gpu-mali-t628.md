# G2 — Mali-T628 MP6 (Exynos 5420) : première estimation chiffrée

**Auteur :** Gemini  
**Date :** 2026-12-13  
**Objet :** Réponse au point 4.4 de [PROMPT-GEMINI.md](../PROMPT-GEMINI.md) (une page, faisabilité réaliste WDDM 1.2/1.3 pour DWM sous Windows RT 8.1).

---

## 1. Exigences minimales pour accélérer DWM et le bureau (Windows RT 8.1)

- **Modèle WDDM :** Windows 8.1 utilise WDDM **1.2** ou **1.3** (`DXGKDDI_INTERFACE_VERSION` ≥ `0x3004` pour WDDM 1.2, `0x4002` pour WDDM 1.3) `[SOURCE : Microsoft Learn — WDDM 1.2 / 1.3 Display Driver Model]`.
  - **KMDOD (Display-Only, `DXGK_DRIVERCAPS.DisplayOnly = 1`) :** aucune accélération 3D ; DWM tourne sur **WARP** (CPU) et le KMDOD ne fait que présenter le framebuffer FIMD/modes/luminosité/rotation (c'est la cible du chantier **G3**).
  - **Pilote WDDM complet (Render + Display) :** pour *accélérer* DWM, un KMD + UMD Direct3D 11 (`OpenAdapter10_2` / `OpenAdapter11`) est obligatoire. Un pilote « Render-Only » (sans VidPN/Display) existe sous Windows 8.1/10 (`MCDD` / `RenderOnly`), mais s'appuie sur BasicDisplay/WARP ou un autre adaptateur pour le scanout ; avec FIMD1 en simple framebuffer UEFI, un pilote combiné **Display + Render** (FIMD1 + Mali-T628 sur le même KMD, ou KMDOD G3 + Render-Only avec partage de surfaces) évite une copie CPU supplémentaire.
- **Niveau de fonctionnalité D3D minimum pour DWM :** **Feature Level `9_1`** (ou **`9_3`**, profil `10Level9` exposé via l'interface D3D11 UMD de WDDM 1.2/1.3) `[SOURCE : Microsoft Learn — Direct3D Feature Levels / DWM]`. Les applications Metro/Store exigent typiquement `9_1` ou `9_3` (et `10_0+` pour quelques jeux).

---

## 2. Faisabilité critique de la piste « KMD maison + Panfrost + Mesa `d3d10umd` »

1. **Alerte majeure sur `d3d10umd` dans Mesa :**  
   `d3d10umd` était un state tracker Gallium3D expérimental (introduit par VMware autour de LLVMpipe) resté bloqué sur l'ancien IR **TGSI** et **supprimé du dépôt Mesa amont (Mesa 26.3, 2026)** `[SOURCE : Phoronix / Mesa git]`. Or **Panfrost** est entièrement basé sur **NIR** (pas de backend TGSI complet). Il faudrait donc soit exhumer et maintenir un fork Mesa ancien avec `gallium-nine`/`nir_to_tgsi` et compléter de nombreux DDI manquants pour DWM 8.1 (`10Level9`, formats DXGI BGRA/YUV, synchronisation WDDM 1.2/1.3), soit écrire un **D3D11 UMD (FL 9_3) léger** directement au-dessus du compilateur Midgard/NIR de Panfrost (`pan_shader.c` / `midgard_compile.c`).
2. **Ce que supporte Panfrost sur Mali-T628 (Midgard v4) :**  
   - Le Mali-T628 MP6 (GPU_ID `0x06200010`, 2 groupes de cœurs `0x11800000`, Job GSI 251 / MMU GSI 106 / GPU GSI 149 dans `Dsdt.asl:312-322`) est de l'architecture **Midgard v4** `[PROUVÉ : ExGpuIf.h:28, Dsdt.asl:312-322]`.
   - Dans Panfrost, Midgard v4 atteint **OpenGL ES 2.0 / OpenGL 2.1** (contre GLES 3.1 sur Midgard v5 T760/T8xx) `[SOURCE : Mesa Panfrost docs]`. GLES 2.0 couvre l'essentiel du feature level **D3D `9_1` / `9_3`** (shaders PS 2.0/3.0, pas de geometry/compute shaders exigés), mais **avec des écarts précis** à combler (clip planes, depth range `[0,1]` vs `[-1,1]`, blending séparé/MRT, textures non-power-of-two mipmappées, requêtes occlusion).
3. **Portage Windows ARM32 (Thumb-2) :**  
   La chaîne du projet (`clang --target=thumbv7-pc-windows-msvc` + `lld-link`) permet de compiler du C/C++ Panfrost sans dépendance POSIX lourde, mais Mesa utilise `meson`, des intrinsèques POSIX/pthreads et `libdrm`/`u_memory` qu'il faudra découpler proprement (shim minimal Win32 pour l'allocateur BO, les fences et les descripteurs Midgard).
4. **Architecture existante dans le dépôt (`drivers/common/ExGpuIf.h`) :**  
   Le dépôt prévoit déjà une séparation propre : `exynosgpu` (propriétaire MMIO/MMU/AS0/Job Slots) + `exynoswddm` appelant `MapPages`/`UnmapPages`/`RunChain` `[PROUVÉ : drivers/common/ExGpuIf.h:1-70]`. C'est un très bon point de départ pour le **jalon noyau GPU**, mais WDDM impose en plus la gestion mémoire vidéo (segments d'ouverture / `Paging` / `DxgkDdiBuildPagingBuffer`), la préemption/TDR (`Timeout Detection and Recovery` ~2 s) et des fences GPU monotones (`DxgkNotifyInterrupt`), pas seulement un `RunChain` synchrone bloquant.

---

## 3. Estimation chiffrée (jalons, charge réaliste, risques)

| Jalon | Contenu technique | Effort estimé (1 dev + IA) | Risque principal |
|---|---|---|---|
| **M0 — KMD noyau Mali (`exynosgpu`)** | Power domain G3D (`PMU 0x10044060`), horloge `aclk_g3d` + `S2MPS11 BUCK4`, MMU LPAE/ARMv7 AS0, Job Slot ping (`JS0` NOP / write-value) via IRQ 251/106/149 | **2 – 4 semaines** | Séquence power/clock G3D Exynos 5420 et cohérence cache DMA (`_CCA=0`) |
| **M1 — KMD WDDM 1.2/1.3 (Display+Render ou Render-Only)** | `DxgkDdiAddDevice`, segments mémoire système, `SubmitCommand` asynchrone + `DxgkNotifyInterrupt` (fence), `BuildPagingBuffer`, VidPN (avec G3) | **4 – 8 semaines** | TDR Windows (`0x116` / `0x119`) au moindre timeout ou faute MMU |
| **M2 — UMD minimal (Clear / Blit / Quad texturé)** | DLL ARM32 `OpenAdapter10_2`, création ressources/vues, pipeline Midgard minimal (shaders compilés statiquement puis via Panfrost `midgard_compile`) | **6 – 12 semaines** | ABI non documentée / bugs subtils WDDM 1.2 DDI sur ARM32 (build 9600) |
| **M3 — DWM + Metro accélérés (FL `9_1`/`9_3`)** | Compilation dynamique DXBC (DXBC → NIR → Midgard ISA), alpha-blending DWM, surfaces partagées (`SharedResource`), synchronisation CPU/GPU | **3 – 6 mois** | Traduction fidèle DXBC → NIR pour FL 9_3 (`d3d10umd` supprimé : il faut exhumer `d3d10umd` + NIR→TGSI, ou écrire un traducteur DXBC→NIR ciblé FL 9_3) |

**Total réaliste jusqu'à un bureau DWM accéléré stable : 5 à 10 mois.**

---

## 4. Recommandation d'équipe (pragmatique)

- **À court terme :** ne **pas** compter sur le Mali-T628 pour fluidifier le bureau. **SMP 4 cœurs à 1,2–1,6 GHz (G4/G5)** + **KMDOD Display-Only (G3)** (même avec un mode 1200×1920 ou mise à l'échelle matérielle FIMD si faisable) multiplieront déjà par ~4–6 la réactivité de WARP/DWM en quelques semaines.
- **Pour G2 si l'on lance M0/M1 :** commencer par un **KMD noyau (`exynosgpu`)** validant un job `WRITE_VALUE` sur `JS0` (preuve que GPU/MMU/IRQ marchent), puis décider entre exhumer `d3d10umd` (avec NIR→TGSI ou Mesa 25.x) ou construire un mini-UMD DXBC→NIR ciblé FL 9_1 uniquement.
