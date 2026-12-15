### Spike A: wyniki na Galaxy Z Fold7 (2026-12-15)

Sonda: `vkprobe.c` (NDK 26.1, `aarch64-linux-android31`, ELF z `max-page-size=16384`), uruchamiana
przez `adb shell /data/local/tmp/ps4_vkprobe`. Surowe dane: `probe_fold7.txt`, `device.txt`.
Ponowienie: zbudować poleceniem z sekcji niżej, `adb push`, `chmod 755`, uruchomić.

### Urządzenie

SM-F966B, SoC SM8750, Adreno 830, Android 17 (SDK 37), kernel `6.6.127-android15-...-4k`, strona
hosta **4 KB**. Vulkan: instancja 1.4.0, urządzenie 1.3.284, sterownik 0x80320040, 171 rozszerzeń.

### Pamięć gościa (decyduje o wariancie B)

| Test | Wynik |
|---|---|
| `VK_EXT_external_memory_host` | **brak** |
| Renderer dead-nation (shadPS4) używa `external_memory_host`? | **nie** (`gh search code`: 0 trafień) |
| Pamięć Vulkana -> eksport opaque fd -> `mmap` pod stały adres `0x6000000000` (`MAP_FIXED_NOREPLACE`) | **działa** (`fixed=1`) |
| Wymaganie eksportu | `DEDICATED_ONLY` (features 0x7): alokacja dedykowana na bufor |
| Spójność CPU zapis -> GPU kopia -> CPU odczyt (16 MB) | **0 niezgodności** |
| Przepustowość CPU na mapowaniu fd vs anonimowa | 35,3 / 60,9 GB/s vs 34,9 / 55,0 GB/s (odczyt / zapis), czyli bez kary (pierwszy przebieg 23,9 / 34,6 vs 26,6 / 43,3, szum) |
| Śledzenie zapisów `mprotect`+SIGSEGV na mapowaniu fd | działa, **2,4 µs/błąd**, 1 strona gościa na błąd |
| Śledzenie zapisów na pamięci anonimowej | 3,1-5,9 µs/błąd (rozrzut między przebiegami) |

Wniosek: RAM gościa może być pamięcią zaalokowaną przez Vulkan i zmapowaną przez CPU pod adresy
gościa, bez kopii staging i bez kary dla CPU. Brak `external_memory_host` nie blokuje B.
Ograniczenie: alokacje dedykowane, czyli RAM gościa jako jeden lub kilka dużych buforów.

### Funkcje istotne dla shadPS4 i GCN

| Funkcja | Adreno 830 | Uwaga |
|---|---|---|
| BC1-BC7 | sampled: tak | color/storage: nie (normalne dla BC) |
| geometryShader, tessellationShader | tak | koszt do zmierzenia |
| wideLines, dualSrcBlend, logicOp, depthClamp, fillModeNonSolid, multiViewport | tak | |
| shaderFloat64 | **nie** | gcn-recompiler ma `LowerFp64ToFp32` (recompiler.cpp:105); profil wie-project i tak ma fp64 = false (Metal) |
| shaderInt64, shaderBufferInt64Atomics | tak | |
| shaderSharedInt64Atomics | **nie** | do sprawdzenia, czy shadPS4 tego wymaga |
| `VK_EXT_extended_dynamic_state3` | **nie** | w shadPS4 opcjonalne (`unlink`, vk_instance.cpp:682) |
| `VK_EXT_graphics_pipeline_library` | **nie** | brak łagodzenia przycięć kompilacji: potrzebny cache potoków (jak w NMS) |
| provoking_vertex, vertex_input_dynamic_state, robustness2, custom_border_color, depth_clip_control, dynamic_rendering, push_descriptor, transform_feedback, shader_stencil_export, maintenance4/5 | tak | |
| descriptor indexing, partially bound, BDA, timeline semaphore, scalar block layout | tak | |
| maxPushConstantsSize | 256 | |
| maxBoundDescriptorSets | 7 | |
| D24_UNORM_S8_UINT, D32_SFLOAT_S8_UINT | tak (depth) | |
| Kolejki | 0: graphics+compute (3), 1: compute, 2: sparse | async compute możliwe |

### Odpowiedź Spike A

Wariant B jest realny na Adreno 830. Żadna z brakujących funkcji nie jest twardym wymaganiem
renderera ani translatora shaderów. Zmienia się model pamięci względem desktopowego shadPS4: RAM
gościa trzeba alokować przez Vulkan (eksport fd, dedykowane alokacje) i mapować pod adresy gościa.
To decyzja do Spike C/integracji: jak alokator pamięci gościa wie-project zbuduje przestrzeń adresową.

Otwarte: `shaderSharedInt64Atomics` w shadPS4, koszt geometry/tessellation na Adreno.

### Krok 6: trójkąt na `ANativeWindow`

Katalog `triangle/`: NativeActivity w C (`android_native_app_glue`, bez Javy i Gradle), shadery
GLSL kompilowane `glslc` z NDK 28.2, APK składany przez `build.sh` (aapt2, zipalign `-P 16`,
apksigner z kluczem debug). Dowód: `triangle/logcat_fold7.txt`, `triangle/triangle_fold7.png`.

| Pomiar | Wynik |
|---|---|
| Powierzchnia `VK_KHR_android_surface` | support=1, 1080x2520 (ekran zewnętrzny, Fold złożony) |
| Format swapchaina | 37 = `R8G8B8A8_UNORM`, 5 formatów dostępnych |
| `currentTransform` / supportedTransforms | 0x1 (IDENTITY) / 0x1ff |
| minImageCount / obrazy swapchaina | 4 / 5 |
| Tworzenie potoku (2 shadery) | 6,44 ms |
| FIFO | **120 fps** stabilnie (118,7 i 120,8 w oknach 2 s), 300 klatek w 2,52 s |
| Obraz | trójkąt z interpolacją kolorów, zgodny z shaderem |

Uwagi dla hosta: przy zablokowanym ekranie system zatrzymuje aktywność, zanim da okno; testowa
aktywność ma `showWhenLocked`/`turnScreenOn` (bez odblokowywania). Rotacja i rozłożenie Folda
(drugi ekran, zmiana rozmiaru, pre-transform) nie były tu testowane: to robota hosta, nie Spike A.
NMS ma już do tego szkielet.

**Spike A zamknięty: kroki 1-6 zrobione, wariant B bez blokad sprzętowych.**

### Build sondy

```bash
NDK="$LOCALAPPDATA/Android/Sdk/ndk/26.1.10909125"
"$NDK/toolchains/llvm/prebuilt/windows-x86_64/bin/clang.exe" --target=aarch64-linux-android31 -O2 \
  -Wall -Wextra -Wno-unused-parameter -Wno-missing-field-initializers \
  -Wl,-z,max-page-size=16384 -o vkprobe vkprobe.c -lvulkan
MSYS_NO_PATHCONV=1 adb push vkprobe /data/local/tmp/ps4_vkprobe
MSYS_NO_PATHCONV=1 adb shell 'chmod 755 /data/local/tmp/ps4_vkprobe && /data/local/tmp/ps4_vkprobe'
```
