### Fork PS4Recomp na Androida (ARM64, Vulkan): scoping

Stan 2026-12-15. Fakty o kodzie odczytane z `wie-project/PS4Recomp` (HEAD `d0f891f`) i z repo
referencyjnych przez `gh`. Punkty zależne od urządzenia mierzy Spike A. Red-team: subagent Haiku 5.5.

### 1. Teza

Cały publiczny ekosystem PS4->PC (`dead-nation-ps4-recomp`, `rygt7`/`RyGT`) uruchamia kod x86-64 gry
wprost na hoście x86 i bierze GPU z shadPS4 video_core na Vulkanie. Rekompilację CPU x86-64 -> ARM64
ma tylko `wie-project/PS4Recomp` (cel: Apple Silicon). Port na Androida = lifter CPU z wie-project
+ renderer Vulkan (do wyboru: A albo B) + host Android. Wszystko GPL-2.0; tylko legalna kopia,
zero obejść DRM, nigdy nie dystrybuować gry ani rekompilatu.

### 2. Stan wie-project (zmierzony)

| Element | Stan | Praca pod Androida |
|---|---|---|
| Lifter Go (`pkg/`) | przenośny, 7 gałęzi `GOOS=="darwin"` w `cli.go` | mała |
| Emiter asm | składnia Apple/Mach-O: `__TEXT,__recomp_guest`, `@PAGE`/`@PAGEOFF`, prefiks `_`; x18 nietykany | średnia: port na GNU as/ELF + `max-page-size=16384` |
| TSO, semantyka FP, skoki pośrednie | działa na ARM64 (macOS) | re-pomiar, nie przepisanie |
| `gcn-recompiler` | shadPS4 shader_recompiler `32021e4`, SPIR-V natywnie | zero (MSL/SPIRV-Cross odpada) |
| Parser komend | własny walker PM4 (`ps4_gnm_ib.h`, opkody w `ps4_gnmdriver.h`) | zależy od wariantu |
| Renderer | ~30 tys. linii `.mm` Metalu w `libSceGnmDriver`, szew `GnmBackend` stypowany na Metal | A albo B |
| Prezentacja | `ps4_metal_screen.m` 2 180 linii, AppKit + CAMetalLayer | wymiana na `ANativeWindow` + `VK_KHR_android_surface` |
| UI-dialogi PS4 | 14 plików `.m` (AppKit) | natywne dialogi albo stuby |
| GCD | `dispatch/dispatch.h` w warstwie GPU | wątki POSIX |

Symbole Metalu nie wyciekają poza `libSceGnmDriver`/`libSceVideoOut`; reszta runtime woła przez
C-owy `recomp_runtime.{c,h}`.

### 3. Macierz decyzyjna A vs B

A: przepisać Metal wie-project na Vulkan. B: wszczepić `gpu/` z dead-nation (shadPS4:
`amdgpu/liverpool.cpp` + `renderer_vulkan/`, fasada `deadnation_gpu.h`) pod runtime wie-project.

| Kryterium (waga) | A | B |
|---|---|---|
| Pracochłonność renderera (3) | ~30 tys. linii do przetypowania, semantyka Metal != Vulkan (argument buffers vs deskryptory, bariery) | kod gotowy; praca to klej: pamięć gościa, PM4, flip/EOP, powierzchnia |
| Pokrycie gier (3) | tyle, ile wie-project na Macu | shadPS4 + dopracowania dead-nation/RyGT |
| Ryzyko integracji (2) | niskie, zostaje logika wie-project | średnie: styk pamięci gościa i synchronizacji z innym runtime |
| Pewność na Adreno (2) | nowy kod, nieprzetestowany na Adreno | shadPS4 ma buildy Android |
| Utrzymanie (1) | własny fork renderera, bez upstreamu | można dociągać poprawki shadPS4 |
| Wynik ważony (1-5 na kryterium) | 2x3 + 2x3 + 4x2 + 2x2 + 2x1 = 26 | 4x3 + 4x3 + 3x2 + 4x2 + 4x1 = 42 |

Rekomendacja: B. Spike A (wyniki: `tools/spike_a/RESULTS.md`) potwierdził ją na Adreno 830:
`VK_EXT_external_memory_host` nie ma, ale renderer shadPS4 go nie używa, a odwrotny kierunek działa
(pamięć Vulkana wyeksportowana jako fd i zmapowana pod stały adres gościa, spójna, bez kary dla CPU,
z działającym śledzeniem zapisów 2,4 µs/błąd). Brakujące fp64, EDS3 i GPL nie są twardo wymagane.

Decyzje B do podjęcia: który parser PM4 zostaje (`liverpool.cpp` shadPS4 jest spójny z jego
rasteryzerem); jak renderer dostaje pamięć gościa; zgodność wersji SPIR-V-Headers/sirit, VMA, fmt
między `gcn-recompiler` a `gpu/`; czytanie KODU dead-nation, nie README.

### 4. Plan i szacunki

Szacunki to tygodnie pełnej pracy jednej osoby, przybliżone; niepewność rośnie w dół tabeli.
Spike'i A, B, C są niezależne i mogą iść równolegle.

| Etap | Host | Bramka (liczba, nie "działa") | Szacunek | Ryzyko |
|---|---|---|---|---|
| Spike A: sonda Adreno | Fold | komplet danych z punktu 5 | ZROBIONE 2026-12-15 (kroki 1-6, trójkąt 120 fps) | - |
| Spike B: `gpu/` na x86 | Windows/Linux | klatka z przechwyconego bufora PM4, z flipem i EOP | 2-4 tyg. | średnie |
| Spike C: emiter ELF + realny ELF z SDK | Fold przez adb | X% skoków pośrednich rozwiązanych statycznie, zgodność różnicowa z buildem macOS | 2-4 tyg. | średnie |
| Integracja (B) | Fold | pierwsza klatka gry; % shaderów przez `spirv-val` i sterownik Adreno | 4-8 tyg. | wysokie |
| Host Android | Fold | lifecycle, składanie Folda (recreate swapchain), AAudio bez dryfu, 30 min bez throttlingu | 2-3 tyg. (szkielet z NMS) | średnie |
| Wariant A zamiast B | Fold | jw. dla integracji | +3-6 mies. | wysokie |

Zrekompilowany kod jest ARM64, więc gry nie uruchomisz na x86; na x86 testuje się tylko renderer
(Spike B). Pętla: kompilacja krzyżowa NDK, jeden przebieg zmierzony przed serią.

### 5. Spike A krok po kroku

Cel: rozstrzygnąć realność B na Adreno, zanim powstanie kod integracji. Część sondy istnieje w
projekcie NMS (sonda metal2vulkan: BC1-7 natywnie, brak `graphics_pipeline_library`).

1. Urządzenie: `adb shell getprop ro.product.model`, `adb shell getprop ro.build.version.sdk`,
   `adb shell getconf PAGE_SIZE`. Zrobione, gdy znamy model, API level i rozmiar strony (4 KB/16 KB).
2. Pełny raport Vulkana: `adb shell cmd gpu vkjson` (jeśli usługa to wspiera na tym buildzie), inaczej
   mała sonda NDK wypisująca `vkGetPhysicalDeviceFeatures2`, `Properties2`, rozszerzenia i
   `vkGetPhysicalDeviceFormatProperties`. Zrobione, gdy plik JSON leży w repo.
3. Z raportu odczytać i wpisać do tabeli: `VK_EXT_external_memory_host` (+ `minImportedHostPointerAlignment`),
   `wideLines`, `geometryShader`, `tessellationShader`, `VK_EXT_provoking_vertex`,
   `shaderBufferInt64Atomics`, `dualSrcBlend`, descriptor indexing (partially bound),
   `VK_EXT_extended_dynamic_state3`, `maxPushConstantsSize`, `maxPerStageDescriptor*`, BC i formaty
   render targetów używane przez GCN.
4. Test importu pamięci hosta: sonda alokuje `mmap` (wyrównany do `minImportedHostPointerAlignment`),
   importuje jako `VkBuffer`, GPU zapisuje wzór, CPU czyta. Zrobione, gdy wzór się zgadza albo mamy
   jawny błąd sterownika.
5. Test śledzenia zapisów: `mprotect` na regionie, licznik `SIGSEGV` przy zapisach co 4 KB i co
   16 KB. Zrobione, gdy znamy koszt jednego unieważnienia (µs) i ile fałszywych przy 16 KB.
6. Trójkąt NDK Vulkan na `ANativeWindow` ze szkieletu NMS. Zrobione, gdy jest zrzut ekranu z Folda.

Wynik decyzyjny: import pamięci działa i śledzenie przy 16 KB jest tanie -> B jedzie dalej.
Import nie działa -> wycena stagingu na klatkę przed decyzją A/B.

Rezultat (Fold7, kroki 1-5): strona hosta 4 KB; import pamięci hosta niedostępny, ale eksport fd +
`mmap` pod stały adres działa bez kary; B jedzie dalej z RAM-em gościa alokowanym przez Vulkan.
Szczegóły i tabela funkcji: `tools/spike_a/RESULTS.md`.

### 6. Ryzyka, które zostają otwarte

- Synchronizacja GPU<->CPU (flip, EOP, etykiety): brak sygnału = zawieszenie gry, nie czarny ekran.
- Budżet wydajności: ms CPU/GPU na klatkę, przepustowość LPDDR vs GDDR5, throttling, rozdęcie kodu
  AOT (i-cache, rozmiar `.so`). Pierwszy pomiar już w integracji, nie na końcu.
- Obserwowalność: mapa PC gościa -> ARM64 i tryb trace od pierwszego dnia; Snapdragon Profiler.
- Detiling GCN jako koszt compute (BC na Adreno 830 natywne, więc transkodowanie odpada).
