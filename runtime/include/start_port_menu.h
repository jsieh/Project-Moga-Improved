// Native-integrated "Opcs." (Port Options) tab & "Gráficos"/"Sistemas" submenus for MH3's Select (-) Menu (RMHP08).
//
// Renders 100% with MH3's own native UI textures (sprites 488, 500-508, 540-559, 581, 1868-1940)
// and MH3's own native bitmap font (0x802E2344 / 0x8005C874) directly inside DrawFrame, while
// exposing exact normalized hit rects & state to touch_controls.cpp for input and mouse/touch.
#pragma once

#include <cstdint>

struct GuestCall;

namespace StartPortMenu {

constexpr int kOpcsRowCount     = 5; // 0 = Gráficos, 1 = Sistemas, 2 = Controles, 3 = Logros, 4 = Guardado
constexpr int kGfxOptionCount   = 12;
constexpr int kSysOptionCount   = 8; // Page 1 (0..6) + Page 2 (7 = Editar HUD)
constexpr int kCtrlOptionCount  = 7;
constexpr int kMacroOptionCount = 4;
constexpr int kDesignOptionCount = 3;
constexpr int kSaveOptionCount  = 3;

struct RectNorm {
    float x = 0.0f;
    float y = 0.0f;
    float w = 0.0f;
    float h = 0.0f;
    bool valid = false;
};

struct RenderContext {
    int mode = 0;            // 0 = native (+ Opcs.), 1 = Opcs., 2 = Gráficos, 3 = Sistemas,
                             // 4 = Controles, 5 = Botones especiales (Macros), 6 = Diseño, 7 = Guardado
    int opcsCursor = 0;      // selected row on Opcs. tab (0..4)
    int gfxCursor = 0;       // selected row inside Gráficos submenu (0..6)
    int sysCursor = 0;       // selected row inside Sistemas submenu (0..7; 0..6 = Page 1/2, 7 = Page 2/2)
    int ctrlCursor = 0;      // selected row inside Controles submenu (0..6)
    int macroCursor = 0;     // selected row inside Botones especiales submenu (0..3)
    int designCursor = 0;    // selected row inside Diseño submenu (0..2)
    int saveCursor = 0;      // selected row inside Guardado submenu (0..2)

    // Gráficos (7 options — default: Wii 1x, 4:3, 30 FPS, V-Sync Sí, FPS Sí, HD No, Bloom No)
    int resolutionIndex = 0; // 0..5
    int aspectIndex = 2;     // 0=16:9, 1=Full, 2=4:3
    int fpsIndex = 0;        // 0=30, 1=60, 2=90, 3=120
    bool vsync = true;
    bool showFps = true;
    bool hdTextures = false;
    int bloomLevel = 0;
    int sssrLevel = 0;
    int ssgrLevel = 0;      // 0..3
    int ssdlLevel = 0;
    int ssbloomLevel = 0;
    int textureShift = 0;

    // Sistemas (7 options)
    int langChoice = 0;      // 0=ES, 1=EN, 2=FR, 3=DE, 4=IT (drives Idioma + 5-lang menu text)
    bool damageNumbers = false;
    bool targetCamera = false;
    bool drinkWalk = false;
    bool modernBowgun = false;
    int rumbleLevel = 0;     // 0=Off, 1=Soft, 2=Normal, 3=Strong
    bool wildsHud = false;
    bool sysEditing = false; // True when user pressed A to edit the focused Sistemas option value

    // Controles (7 options) & Macros (4 options)
    bool touchVisible = true;
    int opacityIndex = 3;    // 0=25%, 1=50%, 2=75%, 3=100%
    int touchSensIndex = 1;  // 0=0.5x, 1=1.0x, 2=1.5x, 3=2.0x
    bool macro1 = false;
    bool macro2 = false;
    bool macro3 = false;
    bool macro4 = false;
};

struct State {
    bool rootActive = false; // True when Select (-) Menu root (Cazador / Info) is open & visible
    int nativeTab = 0;       // 0 = Cazador, 1 = Info (2 = Ciudad online)
    int tabCount = 2;        // 2 offline/quest, 3 online Loc Lac City
    int rowCount = 6;        // Active row count (typically 6)
    float hudScaleX = 1.3333f;

    // Exact live layout rects normalized to [0..1] of the rendered game viewport (for hit-testing)
    RectNorm frameBox{};                      // Main Select Menu panel (sprite 488, 256x192)
    RectNorm descBox{};                       // Bottom dark-green description box (sprite 581, 256x80)
    RectNorm cazTab{};                        // "Cazador" tab slot (sprite 501 relative to 488)
    RectNorm infoTab{};                       // "Info" tab slot (sprite 502 relative to 488)
    RectNorm opcsTab{};                       // 3rd tab slot "Opcs." (sprite 503 relative to 488)
    RectNorm onlineOpcsBtn{};                 // Online 3-tab mode: native "[L] Opcs." button under descBox (581)
    RectNorm row0{};                          // First menu item strip (sprite 540 anchor, 208x22)
    RectNorm optValBoxes[kGfxOptionCount]{};  // Exact right value boxes for all 7 Gráficos rows (1891..1897)
    float rowStrideNorm = 0.0f;               // Vertical row stride normalized to [0..1] (26 / 480)
};

// Called from touch_controls.cpp each frame to tell the game-thread native renderer what to draw.
void SetRenderContext(const RenderContext& ctx);

// Called in DrawFrame right before Layers(...) to suppress underlying Cazador/Info draw in Mode 1/2.
// Returns saved layer byte (0xFF if not suppressed).
uint8_t BeginUiSuppressIfNeeded();

// Called in DrawFrame right after Layers(...) to restore the layer byte.
void EndUiSuppress(uint8_t savedLayer);

// Called each frame from DrawFrame on the game thread (scratchBuf >= 0x200 bytes in guest stack).
void UpdateFromGameHud(GuestCall& call, uint32_t scratchBuf);

// Called when outside an active gameplay frame.
void Clear();

// Thread-safe snapshot for touch_controls.cpp (auto-expires if DrawFrame stops running).
State GetState();

// Queue a native MH3 menu sound effect (0=Confirm, 1=Cancel, 3=Cursor, 6=Tab) to play on game thread.
void QueueSound(int seId);

// Request switching MH3's underlying Select Menu tab (0=Cazador, 1=Info, 2=Ciudad).
void RequestNativeTab(int tab);

// Request MH3's native close-menu transition for the Select (-) Menu.
void RequestCloseMenu();

// Request a game-thread instant hot-swap & Capcom relocation of MH3's localized text tables
// (choice: 0=ES, 1=EN, 2=FR, 3=DE, 4=IT). Safe to call from UI thread anytime.
void RequestLanguageHotSwap(int choice);

} // namespace StartPortMenu
