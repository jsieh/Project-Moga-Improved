// Native-integrated "Opcs." Select (-) Menu bridge & 100% native MH3 UI renderer (RMHP08).
#include "start_port_menu.h"

#include "disc_image.h"
#include "guest_call.h"
#include "memory.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <initializer_list>
#include <mutex>
#include <string>

namespace {

// Verified RMHP08 Select (-) Menu struct & functions (from func_802A0804, func_802A1778,
// func_80438BA0, func_802A001C, func_802A0060, and live RAM inspection):
constexpr uint32_t kSelectMenuWork    = 0x806AED48u; // 0x806B0000 - 4792 (player 0, stride 816)
constexpr uint32_t kMenuLayerOff      = 0u;          // u8: 0 = root Cazador/Info, 1 = submenu, 2 = closing
constexpr uint32_t kMenuSubStepOff    = 1u;          // u8: sub-state step
constexpr uint32_t kMenuOpenOff       = 14u;         // u8: 1 = Select (-) menu open, 0 = closed
constexpr uint32_t kMenuSubMode21Off  = 21u;         // u8: 0 = root normal menu
constexpr uint32_t kMenuTabCountOff   = 22u;         // u8: 2 offline (Cazador/Info), 3 online (+Ciudad)
constexpr uint32_t kMenuRowCountOff   = 23u;         // u8: row count (typically 6)
constexpr uint32_t kMenuActiveTabOff  = 25u;         // u8: 0 = Cazador, 1 = Info, 2 = Ciudad
constexpr uint32_t kMenuCursorRowOff  = 27u;         // u8: active row cursor
constexpr uint32_t kMenuSlideOff      = 570u;        // u8: slide-in counter (0..4, offset = val * 100)
constexpr uint32_t kMenuClosingOff    = 813u;        // u8: 0 = active, 2 = closing transition

// Resident UI sprite-group pointer table (func_8029F810: 0x806B0000 - 3160 + idx*4):
constexpr uint32_t kUiObjTableBase    = 0x806B0000u - 3160u;

// Overlay / modal dialog suppression flags checked in func_802A0804 before queuing func_802A1778:
constexpr uint32_t kOverlayBlockA     = 0x806C0000u + 5024u;        // func_8033A8B4
constexpr uint32_t kOverlayBlockB     = (0x806C0000u - 296u) + 4u;  // func_802DE6D4(0)

// Native MH3 UI & GX functions:
constexpr uint32_t kSetZModeFn        = 0x800E46ECu; // (compare, func, update)
constexpr uint32_t kSetBlendModeFn    = 0x800E45D8u; // (src, dst, op)
constexpr uint32_t kHudScaleXFn       = 0x802D9FD4u; // () -> f1
constexpr uint32_t kHudLayoutFn       = 0x802E05B4u; // (spriteId, s16* outXY) -> descriptor*
constexpr uint32_t kDrawSpriteArrFn   = 0x802E09A8u; // (u16* spriteIds, s16* posXY)
constexpr uint32_t kDrawSpriteAnimFn  = 0x802E0E70u; // (u16* spriteIds, u16 frame, s16* posXY)
constexpr uint32_t kDrawCursorAnimFn  = 0x802A25C8u; // (u16* spriteIds, u16 frame, s16* posXY)
constexpr uint32_t kDrawPageWidgetFn  = 0x802DAFACu; // (obj217, curPage, maxPage, anim, posXY, flags)
constexpr uint32_t kDrawDescBoxFn     = 0x802E488Cu; // (s16 x, s16 y, u32 style)
constexpr uint32_t kDrawTextDescFn    = 0x802E2344u; // (desc36*, utf8Str*, u32 flags, s16* posXY)
constexpr uint32_t kSetFontSizeFn     = 0x8005C868u; // (w, h)
constexpr uint32_t kDrawDescTextFn    = 0x8005C874u; // (s16 x, s16 y, u32 colorIdx, utf8Str*)
constexpr uint32_t kPlayMenuSeFn      = 0x800DBC94u; // (seId): 0=Confirm, 1=Cancel, 3=Cursor, 6=Tab
constexpr uint32_t kSetMenuTabFn      = 0x802A001Cu; // (menuWork, tab) -> refreshes tab & rows
constexpr uint32_t kSetMenuCursorFn   = 0x802A0060u; // (menuWork, row) -> refreshes row cursor

// Native MH3 language text table reload & Capcom relocators (from func_808C7ED8):
constexpr uint32_t kSystemWork           = 0x8065AA60u;
constexpr uint32_t kData00BufPtrAddr     = kSystemWork + 2636u;       // 0x8065B4AC (resident data00 buffer)
constexpr uint32_t kOnlineModeByteAddr   = kSystemWork + 2003u;       // 0x8065B233 (1 = online variant)
constexpr uint32_t kData00MaxBytes       = 327680u + 18944u;          // 346624 bytes
constexpr uint32_t kTextTableArrayPtr    = 0x80796FACu;
constexpr uint32_t kRelTextTableSentinel = 0x80970000u - 17648u;      // 0x8096BB10 (proves game REL loaded)
constexpr uint32_t kFormatLangPathFn     = 0x800413D0u;               // (dst, src) appends _spa/_eng/_fre/_ger/_ita
constexpr uint32_t kReloc0Fn             = 0x808C785Cu;
constexpr uint32_t kReloc1Fn             = 0x808C7A48u;
constexpr uint32_t kReloc2Fn             = 0x808C7B0Cu;
constexpr uint32_t kReloc3Fn             = 0x808C7DCCu;

// Exact Capcom MH3 RGBA colors extracted from func_802A1778, func_80438BA0, func_804399C8, & tbl0:
constexpr uint32_t kColTabActiveGold    = 0xF6E588FFu; // sid 504/505/506 active tab text
constexpr uint32_t kColTabInactive      = 0xA49D73FFu; // sid 507/508/509 inactive tab text
constexpr uint32_t kColOptTitleGold     = 0xF0D782FFu; // sid 1880 "Opciones" header title gold
constexpr uint32_t kColOptLabelCyan     = 0x7DE7BEFFu; // func_804399C8 active option label mint-cyan
constexpr uint32_t kColOptLabelInactive = 0x6E8C7EFFu; // func_804399C8 inactive option label muted teal
constexpr uint32_t kColRowActiveWhite   = 0xF0F0F0FFu; // func_802AA450 active row/value white
constexpr uint32_t kColRowInactiveGrey  = 0xC3C3C3FFu; // func_802AA450 inactive value grey

// Guest scratch layout (requires >= 0x200 bytes at scratchBuf):
constexpr uint32_t kOffPosA           = 0x000u; // 4 bytes: s16 x, s16 y
constexpr uint32_t kOffPosB           = 0x004u; // 4 bytes: s16 x, s16 y
constexpr uint32_t kOffDesc36         = 0x008u; // 36 bytes: copied sprite/text descriptor
constexpr uint32_t kOffSpriteArr      = 0x030u; // 48 bytes: u16[24] 65535-terminated sprite list
constexpr uint32_t kOffStrBuf         = 0x060u; // 384 bytes: UTF-8 null-terminated string

bool InRam(uint32_t addr) {
    return (addr >= 0x80000000u && addr < 0x81800000u) ||
           (addr >= 0x90000000u && addr < 0x94000000u);
}

uint32_t GetUiObj(uint32_t idx) {
    const uint32_t addr = kUiObjTableBase + idx * 4u;
    if (!Memory::Contains(addr, 4u)) return 0u;
    const uint32_t ptr = Memory::Read32(addr);
    return InRam(ptr) ? ptr : 0u;
}

void WritePos(uint32_t addr, int16_t x, int16_t y) {
    Memory::Write16(addr + 0u, uint16_t(x));
    Memory::Write16(addr + 2u, uint16_t(y));
}

void WriteGuestString(uint32_t dst, const char* str, size_t maxBytes) {
    if (!str || maxBytes == 0) return;
    size_t i = 0;
    while (i + 1 < maxBytes && str[i] != '\0') {
        Memory::Write8(dst + uint32_t(i), uint8_t(str[i]));
        ++i;
    }
    Memory::Write8(dst + uint32_t(i), 0u);
}

void DrawSpriteList(GuestCall& call, uint32_t scratchBuf,
                    std::initializer_list<uint16_t> ids,
                    uint32_t posBufAddr, bool useAnimFn = false) {
    const uint32_t arrAddr = scratchBuf + kOffSpriteArr;
    uint32_t off = 0;
    for (uint16_t sid : ids) {
        if (off >= 44u) break;
        Memory::Write16(arrAddr + off, sid);
        off += 2u;
    }
    Memory::Write16(arrAddr + off, 0xFFFFu);
    if (useAnimFn) {
        call(kDrawSpriteAnimFn, {arrAddr, 0u, posBufAddr});
    } else {
        call(kDrawSpriteArrFn, {arrAddr, posBufAddr});
    }
}

void DrawNativeText(GuestCall& call, uint32_t scratchBuf,
                    uint32_t templateSpriteId,
                    int16_t relX, int16_t relY,
                    int16_t fontW, int16_t fontH,
                    uint32_t rgba, uint32_t flags,
                    uint32_t posBufAddr, const char* utf8Text) {
    const uint32_t tplDesc = call(kHudLayoutFn, {templateSpriteId, 0u});
    if (!InRam(tplDesc)) return;

    const uint32_t dstDesc = scratchBuf + kOffDesc36;
    for (uint32_t off = 0; off < 36u; off += 4u) {
        Memory::Write32(dstDesc + off, Memory::Read32(tplDesc + off));
    }
    Memory::Write16(dstDesc + 0u, uint16_t(relX));
    Memory::Write16(dstDesc + 2u, uint16_t(relY));
    Memory::Write16(dstDesc + 8u, uint16_t(fontW));
    Memory::Write16(dstDesc + 10u, uint16_t(fontH));
    Memory::Write32(dstDesc + 28u, rgba);

    const uint32_t strAddr = scratchBuf + kOffStrBuf;
    WriteGuestString(strAddr, utf8Text, 380u);
    call(kDrawTextDescFn, {dstDesc, strAddr, flags, posBufAddr});
}

void DrawNativeDescBox(GuestCall& call, uint32_t scratchBuf,
                       int16_t descX, int16_t descY, const char* utf8Text) {
    call(kDrawDescBoxFn, {uint32_t(int32_t(descX)), uint32_t(int32_t(descY)), 0u});
    call(kSetFontSizeFn, {16u, 16u});
    const uint32_t strAddr = scratchBuf + kOffStrBuf;
    WriteGuestString(strAddr, utf8Text, 380u);
    // Clear CR1 bit 6 (PPC SysV variadic float-arg flag) just like func_80438BA0 / func_8036C74C
    call.cpu->cr &= ~(1u << 25);
    call(kDrawDescTextFn, {uint32_t(int32_t(descX + 24)), uint32_t(int32_t(descY + 16)), 0u, strAddr});
}

bool IsSelectMenuRootOpen() {
    if (!Memory::Contains(kSelectMenuWork, 816u)) return false;
    const uint8_t openFlag  = Memory::Read8(kSelectMenuWork + kMenuOpenOff);
    const uint8_t layerMode = Memory::Read8(kSelectMenuWork + kMenuLayerOff);
    const uint8_t subMode21 = Memory::Read8(kSelectMenuWork + kMenuSubMode21Off);
    const uint8_t closing   = Memory::Read8(kSelectMenuWork + kMenuClosingOff);
    const uint8_t blockedA  = Memory::Contains(kOverlayBlockA, 1u) ? Memory::Read8(kOverlayBlockA) : 0u;
    const uint8_t blockedB  = Memory::Contains(kOverlayBlockB, 1u) ? Memory::Read8(kOverlayBlockB) : 0u;
    return (openFlag != 0u) && (layerMode == 0u) && (subMode21 == 0u) &&
           (closing == 0u) && (blockedA == 0u) && (blockedB == 0u);
}

using Clock = std::chrono::steady_clock;

std::mutex g_mutex;
StartPortMenu::State g_state{};
Clock::time_point g_lastUpdate{};
std::atomic<int> g_pendingSe{-1};
std::atomic<int> g_pendingNativeTab{-1};
std::atomic<bool> g_pendingCloseMenu{false};
std::atomic<int> g_pendingLangHotSwap{-1};

size_t Utf8Len(const char* s) {
    if (!s) return 0;
    size_t count = 0;
    for (const unsigned char* p = reinterpret_cast<const unsigned char*>(s); *p; ++p) {
        if ((*p & 0xC0u) != 0x80u) ++count;
    }
    return count;
}

void PerformLanguageHotSwapOnGameThread(GuestCall& call, uint32_t scratchBuf, int choice) {
    if (choice < 0 || choice > 4) return;
    if (!Memory::Contains(kSystemWork, 2640u)) return;
    if (!Memory::Contains(kTextTableArrayPtr, 4u)) return;
    // Only hot-swap data00 when MH3's in-game REL (func_808C7ED8) is resident & active!
    if (Memory::Read32(kTextTableArrayPtr) != kRelTextTableSentinel) return;

    const uint32_t bufAddr = Memory::Read32(kData00BufPtrAddr);
    if (!InRam(bufAddr) || !Memory::Contains(bufAddr, kData00MaxBytes)) return;

    static constexpr const char* kSuffixes[5] = { "spa", "eng", "fre", "ger", "ita" };
    std::string relPath;

    // Ask MH3's own func_800413D0 to build the exact offline/online localized filename
    const bool onlineFlag = (Memory::Read8(kOnlineModeByteAddr) == 1u);
    const uint32_t basePathPtr = onlineFlag ? (0x80920000u + 10184u) : (0x80920000u + 10200u);
    const uint32_t pathOutAddr = scratchBuf + kOffStrBuf;
    if (Memory::Contains(basePathPtr, 16u)) {
        Memory::Write8(pathOutAddr, 0u);
        call(kFormatLangPathFn, {pathOutAddr, basePathPtr});
        for (uint32_t i = 0; i < 128u; ++i) {
            const char ch = char(Memory::Read8(pathOutAddr + i));
            if (ch == '\0') break;
            relPath.push_back(ch);
        }
        while (!relPath.empty() && relPath.front() == '/') {
            relPath.erase(relPath.begin());
        }
    }
    if (relPath.empty()) {
        relPath = std::string("00/data00_") + kSuffixes[choice] + ".bin";
    }

    try {
        const auto bytes = GameDiscImage().ReadFile(relPath);
        if (bytes.size() < 40u || bytes.size() > kData00MaxBytes) return;

        std::memcpy(Memory::GetPointer(bufAddr, bytes.size()), bytes.data(), bytes.size());

        const uint32_t off0 = Memory::Read32(bufAddr + 8u);
        const uint32_t off1 = Memory::Read32(bufAddr + 16u);
        const uint32_t off2 = Memory::Read32(bufAddr + 24u);
        const uint32_t off3 = Memory::Read32(bufAddr + 32u);
        if (off0 >= bytes.size() || off1 >= bytes.size() || off2 >= bytes.size() || off3 >= bytes.size()) {
            return;
        }

        // Run all 4 exact Capcom relocators (from func_808C7ED8) so every string pointer is valid!
        call(kReloc0Fn, {bufAddr + off0});
        call(kReloc1Fn, {bufAddr + off1});
        call(kReloc2Fn, {bufAddr + off2});
        call(kReloc3Fn, {bufAddr + off3});

        // Refresh the 7 secondary global string table pointers (func_808C7ED8 lines 549-576)
        if (Memory::Contains(0x8096BB24u, 28u) && Memory::Contains(0x80796FB8u, 28u)) {
            Memory::Write32(0x80796FB8u, Memory::Read32(0x8096BB30u));
            Memory::Write32(0x80796FBCu, Memory::Read32(0x8096BB2Cu));
            Memory::Write32(0x80796FC0u, Memory::Read32(0x8096BB28u));
            Memory::Write32(0x80796FC4u, Memory::Read32(0x8096BB24u));
            Memory::Write32(0x80796FC8u, Memory::Read32(0x8096BB34u));
            Memory::Write32(0x80796FCCu, Memory::Read32(0x8096BB38u));
            Memory::Write32(0x80796FD0u, Memory::Read32(0x8096BB3Cu));
        }

        // If Select (-) Menu is open right now, refresh its cached native row/desc strings immediately
        if (IsSelectMenuRootOpen()) {
            const int tabCount = std::clamp(int(int8_t(Memory::Read8(kSelectMenuWork + kMenuTabCountOff))), 2, 3);
            const int rowCount = std::clamp(int(int8_t(Memory::Read8(kSelectMenuWork + kMenuRowCountOff))), 1, 8);
            const int curTab = std::clamp(int(int8_t(Memory::Read8(kSelectMenuWork + kMenuActiveTabOff))), 0, tabCount - 1);
            const int curRow = std::clamp(int(int8_t(Memory::Read8(kSelectMenuWork + kMenuCursorRowOff))), 0, rowCount - 1);
            call(kSetMenuTabFn, {kSelectMenuWork, uint32_t(curTab)});
            call(kSetMenuCursorFn, {kSelectMenuWork, uint32_t(curRow)});
        }
    } catch (...) {
    }
}

// Thread-safe render context written by touch_controls.cpp, consumed on game thread inside DrawFrame:
std::mutex g_ctxMutex;
StartPortMenu::RenderContext g_renderCtx{};
std::atomic<int> g_renderModeFast{0};

StartPortMenu::RectNorm QueryAbsoluteSprite(GuestCall& call, uint32_t spriteId,
                                            uint32_t posAddr, int16_t slideX,
                                            float denomX, float denomY,
                                            int16_t* outBaseX = nullptr,
                                            int16_t* outBaseY = nullptr) {
    StartPortMenu::RectNorm r{};
    Memory::Write32(posAddr, 0u);
    const uint32_t desc = call(kHudLayoutFn, {spriteId, posAddr});
    if (!InRam(desc)) return r;

    const int16_t bx = int16_t(int16_t(Memory::Read16(posAddr + 0u)) + slideX);
    const int16_t by = int16_t(Memory::Read16(posAddr + 2u));
    const int16_t rw = int16_t(Memory::Read16(desc + 8u));
    const int16_t rh = int16_t(Memory::Read16(desc + 10u));

    if (outBaseX) *outBaseX = bx;
    if (outBaseY) *outBaseY = by;

    if (rw <= 0 || rh <= 0) return r;
    r.x = float(bx) / denomX;
    r.y = float(by) / denomY;
    r.w = float(rw) / denomX;
    r.h = float(rh) / denomY;
    r.valid = (r.w > 0.01f && r.h > 0.01f);
    return r;
}

StartPortMenu::RectNorm QueryChildSprite(GuestCall& call, uint32_t spriteId,
                                         int16_t baseX, int16_t baseY,
                                         float denomX, float denomY) {
    StartPortMenu::RectNorm r{};
    const uint32_t desc = call(kHudLayoutFn, {spriteId, 0u});
    if (!InRam(desc)) return r;

    const int16_t rx = int16_t(Memory::Read16(desc + 0u));
    const int16_t ry = int16_t(Memory::Read16(desc + 2u));
    int16_t rw = int16_t(Memory::Read16(desc + 8u));
    int16_t rh = int16_t(Memory::Read16(desc + 10u));
    if (rw < 0) rw = int16_t(-rw);
    if (rh < 0) rh = int16_t(-rh);

    if (rw <= 0 || rh <= 0) return r;
    r.x = float(baseX + rx) / denomX;
    r.y = float(baseY + ry) / denomY;
    r.w = float(rw) / denomX;
    r.h = float(rh) / denomY;
    r.valid = (r.w > 0.01f && r.h > 0.01f);
    return r;
}

void DrawOptionsWindow(GuestCall& call, uint32_t scratchBuf,
                       const char* headerTitle,
                       const char* const* labels,
                       const char* const* values,
                       int rowCount, int sel, const char* descTxt,
                       int curPage = 0, int totalPages = 1,
                       bool editingValue = false) {
    const uint32_t posA = scratchBuf + kOffPosA;
    const uint32_t posB = scratchBuf + kOffPosB;
    const int nRows = std::clamp(rowCount, 1, 7);

    Memory::Write32(posA, 0u);
    call(kHudLayoutFn, {1868u, posA});
    const int16_t bx = int16_t(Memory::Read16(posA + 0u));
    const int16_t by = int16_t(Memory::Read16(posA + 2u));
    WritePos(posA, bx, by);

    // 1. Exact Capcom Opciones frame + brown stepped header + tan inner scrollwork trim
    //    (all sprites of obj[215] EXCEPT 1880 which is the baked "Opciones" word!)
    DrawSpriteList(call, scratchBuf,
                   {1876u, 1869u, 1870u, 1871u, 1872u, 1873u, 1874u, 1875u,
                    1877u, 1878u, 1879u, 1881u, 1882u, 1883u},
                   posA, /*useAnimFn=*/false);

    // 2. Exact golden title in MH3's native serif font at sprite 1880's exact slot
    const size_t titleChars = Utf8Len(headerTitle);
    const int16_t titleW = (titleChars >= 16) ? 13 : ((titleChars >= 12) ? 15 : 18);
    const int16_t titleX = (titleChars >= 16) ? 20 : 34;
    DrawNativeText(call, scratchBuf, 1884u, titleX, -10, titleW, 20,
                   kColOptTitleGold, 4u, posA, headerTitle);

    // 3. Exact Capcom "< [curPage+1 / totalPages] >" page indicator widget (obj[217])
    if (const uint32_t obj217 = GetUiObj(217u)) {
        const uint32_t pageIdx = uint32_t(std::max(0, curPage));
        const uint32_t pageTot = uint32_t(std::max(1, totalPages));
        call(kDrawPageWidgetFn, {obj217, pageIdx, pageTot, 0u, posA, 0u});
    }

    // 4. Rows using Capcom's exact native row layout sprites (1884..1890 & 1891..1897)
    const uint32_t obj220 = GetUiObj(220u); // Right value box frame
    const uint32_t obj221 = GetUiObj(221u); // Animated orange selection cursor

    for (int i = 0; i < nRows; ++i) {
        const bool active = (i == sel);
        const uint32_t lblSid = 1884u + uint32_t(i);
        const uint32_t valSid = 1891u + uint32_t(i);

        // Read exact label offset & size directly from Capcom's sprite descriptor (1884 + i)
        const uint32_t lblDesc = call(kHudLayoutFn, {lblSid, 0u});
        if (InRam(lblDesc)) {
            const int16_t lx = int16_t(Memory::Read16(lblDesc + 0u));
            const int16_t ly = int16_t(Memory::Read16(lblDesc + 2u));
            int16_t lw = int16_t(Memory::Read16(lblDesc + 8u));
            const int16_t lh = int16_t(Memory::Read16(lblDesc + 10u));
            if (lw <= 0) lw = 16;
            const size_t lChars = Utf8Len(labels[i]);
            if (lChars >= 19 && lw > 11) lw = 11;
            else if (lChars >= 16 && lw > 12) lw = 12;
            else if (lChars >= 14 && lw > 14) lw = 14;
            DrawNativeText(call, scratchBuf, lblSid, lx, ly,
                           lw, lh > 0 ? lh : 17,
                           active ? kColOptLabelCyan : kColOptLabelInactive,
                           4u, posA, labels[i]);
        }

        // Read exact value box offset directly from Capcom's sprite descriptor (1891 + i)
        Memory::Write32(posB, 0u);
        call(kHudLayoutFn, {valSid, posB});
        const int16_t vx = int16_t(bx + int16_t(Memory::Read16(posB + 0u)));
        const int16_t vy = int16_t(by + int16_t(Memory::Read16(posB + 2u)));
        WritePos(posB, vx, vy);

        if (obj220) {
            call(kDrawSpriteArrFn, {obj220, posB});
        }
        if (active && obj221) {
            call(kDrawCursorAnimFn, {obj221, 0u, posB});
        }

        char valBuf[48];
        const char* valStr = values[i];
        uint32_t valCol = active ? kColRowActiveWhite : kColRowInactiveGrey;
        if (active && editingValue) {
            std::snprintf(valBuf, sizeof(valBuf), "< %s >", values[i]);
            valStr = valBuf;
            valCol = kColTabActiveGold;
        }
        const size_t vChars = Utf8Len(valStr);
        const int16_t vFontW = (vChars >= 11) ? 10 : ((vChars >= 9) ? 11 : ((vChars == 8) ? 12 : ((vChars == 7) ? 13 : 14)));
        DrawNativeText(call, scratchBuf, 1884u, 40, 6, vFontW, 16,
                       valCol, 5u, posB, valStr);
    }

    // 5. Exact Capcom bottom dark-green scrollwork description box (1940)
    Memory::Write32(posB, 0u);
    call(kHudLayoutFn, {1940u, posB});
    const int16_t dx = int16_t(Memory::Read16(posB + 0u));
    const int16_t dy = int16_t(Memory::Read16(posB + 2u));
    DrawNativeDescBox(call, scratchBuf, dx, dy, descTxt);
}

void RenderNativeOverlay(GuestCall& call, uint32_t scratchBuf,
                         const StartPortMenu::RenderContext& rctx,
                         int nativeTab, int tabCount, int16_t slideX) {
    // 0=ES, 1=EN, 2=FR, 3=DE, 4=IT
    const int L = std::clamp(rctx.langChoice, 0, 4);

    static constexpr const char* kTabInfo[5]  = { "Info", "Info", "Infos", "Info", "Info" };
    static constexpr const char* kTabOnline[5]= { "Online", "Online", "En ligne", "Online", "Online" };
    static constexpr const char* kTabOpcs[5]  = { "Opcs.", "Port", "Opt.", "Port", "Opz." };
    static constexpr const char* kCatGfx[5]   = { "Gráficos", "Graphics", "Graphismes", "Grafik", "Grafica" };
    static constexpr const char* kCatSys[5]   = { "Sistemas", "System", "Système", "System", "Sistema" };
    static constexpr const char* kCatCtrl[5]  = { "Controles", "Controls", "Commandes", "Steuerung", "Comandi" };
    static constexpr const char* kCatAch[5]   = { "Logros", "Trophies", "Succès", "Erfolge", "Trofei" };
    static constexpr const char* kCatSave[5]  = { "Guardado", "Saves", "Sauvegardes", "Spielstände", "Salvataggi" };
    static constexpr const char* kYes[5]      = { "Sí", "Yes", "Oui", "Ja", "Sì" };
    static constexpr const char* kNo[5]       = { "No", "No", "Non", "Nein", "No" };
    static constexpr const char* kEdit[5]     = { "Editar", "Edit", "Modifier", "Ändern", "Modifica" };
    static constexpr const char* kReset[5]    = { "Reiniciar", "Reset", "Défaut", "Reset", "Riprist." };
    static constexpr const char* kPick[5]     = { "Elegir", "Pick", "Choisir", "Wählen", "Scegli" };

    // Match func_802A1778 GX UI state
    call(kSetZModeFn, {0u, 0u, 0u});
    call(kSetBlendModeFn, {4u, 5u, 1u});

    const uint32_t posA = scratchBuf + kOffPosA;
    const uint32_t posB = scratchBuf + kOffPosB;

    // --- MODE 0: Native Cazador / Info (/ Online) active ---
    if (rctx.mode == 0) {
        Memory::Write32(posA, 0u);
        call(kHudLayoutFn, {488u, posA});
        const int16_t bx = int16_t(int16_t(Memory::Read16(posA + 0u)) + slideX);
        const int16_t by = int16_t(Memory::Read16(posA + 2u));
        WritePos(posA, bx, by);

        if (tabCount == 2) {
            // Offline / Quests: dock Capcom's exact 3rd inactive tab (503) in slot 2
            if (nativeTab == 1) {
                // Draw inactive tab 503 tucked cleanly BEHIND Info's raised clay tab (499 + 505),
                // matching Capcom's exact obj[24] layer order!
                DrawSpriteList(call, scratchBuf, {503u, 499u, 505u}, posA, /*useAnimFn=*/true);
            } else {
                DrawSpriteList(call, scratchBuf, {503u}, posA, /*useAnimFn=*/true);
            }

            // Draw "Opcs." in MH3's native serif font centered on sprite 503 (x=162..232, y=-16..+16)
            DrawNativeText(call, scratchBuf, 545u, 197, -11, 15, 17,
                           kColTabInactive, 5u, posA, kTabOpcs[L]);
        } else {
            // Online Loc Lac City (3 native tabs: Cazador | Info | Online):
            // 1. Golden carousel arrow ">" right of the 3rd tab hinting Opcs. to the right
            DrawNativeText(call, scratchBuf, 545u, 241, -12, 13, 17,
                           kColTabActiveGold, 5u, posA, ">");

            // 2. Capcom-native "[L] Opcs." quick-access button right below the left corner of
            //    the description box (581), aligned across from "[R] Notas de cazador"
            Memory::Write32(posB, 0u);
            call(kHudLayoutFn, {581u, posB});
            const int16_t dx = int16_t(int16_t(Memory::Read16(posB + 0u)) + slideX);
            const int16_t dy = int16_t(Memory::Read16(posB + 2u));
            WritePos(posB, int16_t(dx + 4), int16_t(dy + 79));
            if (const uint32_t obj220 = GetUiObj(220u)) {
                call(kDrawSpriteArrFn, {obj220, posB});
            }
            DrawNativeText(call, scratchBuf, 1884u, 19, 5, 10, 15,
                           kColTabActiveGold, 5u, posB, "[L]");
            DrawNativeText(call, scratchBuf, 1884u, 54, 5, 10, 15,
                           kColRowActiveWhite, 5u, posB, kTabOpcs[L]);
        }
        return;
    }

    // --- MODE 1: "Opcs." Tab Active (100% Capcom native sprites: obj20 + 501/502/500 + obj26/27 + 581) ---
    if (rctx.mode == 1) {
        Memory::Write32(posA, 0u);
        call(kHudLayoutFn, {488u, posA});
        const int16_t bx = int16_t(int16_t(Memory::Read16(posA + 0u)) + slideX);
        const int16_t by = int16_t(Memory::Read16(posA + 2u));
        WritePos(posA, bx, by);

        // 1. Exact Capcom main panel (obj[20])
        if (const uint32_t obj20 = GetUiObj(20u)) {
            call(kDrawSpriteAnimFn, {obj20, 0u, posA});
        }

        // 2. Exact Capcom 3-tab artwork:
        //    - Offline (2 native tabs): [ Cazador ] [ Info ] [ Opcs. ]
        //    - Online  (3 native tabs): carousel [ < Info ] [ Online ] [ Opcs. ]
        if (tabCount == 2) {
            DrawSpriteList(call, scratchBuf, {501u, 502u, 500u, 508u, 507u}, posA, /*useAnimFn=*/true);
        } else {
            DrawSpriteList(call, scratchBuf, {501u, 502u, 500u}, posA, /*useAnimFn=*/true);
            auto tabCenterX = [&](uint32_t sid, int16_t fallback) -> int16_t {
                const uint32_t d = call(kHudLayoutFn, {sid, 0u});
                if (!InRam(d)) return fallback;
                const int16_t rx = int16_t(Memory::Read16(d + 0u));
                int16_t rw = int16_t(Memory::Read16(d + 8u));
                if (rw < 0) rw = int16_t(-rw);
                return (rw > 8) ? int16_t(rx + rw / 2) : fallback;
            };
            const int16_t tab0Cx = tabCenterX(501u, 53);
            const int16_t tab1Cx = tabCenterX(502u, 125);
            const int16_t onlineFontW = (L == 2) ? 10 : 12; // "En ligne" fits cleanly in tab 1
            DrawNativeText(call, scratchBuf, 545u, 12, -12, 13, 17,
                           kColTabActiveGold, 5u, posA, "<");
            DrawNativeText(call, scratchBuf, 545u, tab0Cx, -11, 14, 17,
                           kColTabInactive, 5u, posA, kTabInfo[L]);
            DrawNativeText(call, scratchBuf, 545u, tab1Cx, -11, onlineFontW, 17,
                           kColTabInactive, 5u, posA, kTabOnline[L]);
        }

        // 3. Active golden "Opcs." label centered on raised tab 500
        DrawNativeText(call, scratchBuf, 545u, 198, -11, 16, 18,
                       kColTabActiveGold, 5u, posA, kTabOpcs[L]);

        // 4. 6 native diagonal-striped menu rows (obj[26]): Gráficos, Sistemas, Controles, Logros, Guardado
        const int cur = std::clamp(rctx.opcsCursor, 0, StartPortMenu::kOpcsRowCount - 1);
        const char* rowLabels[StartPortMenu::kOpcsRowCount] = {
            kCatGfx[L], kCatSys[L], kCatCtrl[L], kCatAch[L], kCatSave[L]
        };

        Memory::Write32(posB, 0u);
        call(kHudLayoutFn, {540u, posB});
        const int16_t rx = int16_t(int16_t(Memory::Read16(posB + 0u)) + slideX);
        int16_t ry = int16_t(Memory::Read16(posB + 2u));
        const uint32_t obj26 = GetUiObj(26u);
        const uint32_t obj27 = GetUiObj(27u);

        for (int r = 0; r < 6; ++r) {
            WritePos(posB, rx, ry);
            if (obj26) {
                call(kDrawSpriteArrFn, {obj26, posB});
            }
            if (r < StartPortMenu::kOpcsRowCount) {
                const bool active = (r == cur);
                DrawNativeText(call, scratchBuf, 545u, 13, 4, 18, 18,
                               active ? kColRowActiveWhite : kColRowInactiveGrey,
                               4u, posB, rowLabels[r]);
                if (active && obj27) {
                    call(kDrawCursorAnimFn, {obj27, 0u, posB});
                }
            }
            ry = int16_t(ry + 26);
        }

        // 5. Exact Capcom dark-green scrollwork description box (581) + native font (<= 24 chars/line)
        static constexpr const char* kOpcsDesc[5][5] = {
            {
                "Ajustar opciones\ngráficas del port.",
                "Adjust port graphics\nsettings.",
                "Régler les options\ngraphiques du port.",
                "Grafikeinstellungen\ndes Ports anpassen.",
                "Regola le opzioni\ngrafiche del port."
            },
            {
                "Ajustar idioma y\nopciones del sistema.",
                "Adjust language and\nsystem options.",
                "Régler la langue et\nles options système.",
                "Sprache und System-\noptionen anpassen.",
                "Regola lingua e\nopzioni di sistema."
            },
            {
                "Configurar botones,\nmando y teclado.",
                "Configure touch,\ngamepad & keyboard.",
                "Configurer tactile,\nmanette et clavier.",
                "Touch, Controller und\nTastatur anpassen.",
                "Configura touch,\npad e tastiera."
            },
            {
                "Ver trofeos y logros\ndesbloqueados.",
                "View unlocked trophies\nand achievements.",
                "Voir les trophées et\nsuccès débloqués.",
                "Freigeschaltete Erfolge\nund Trophäen ansehen.",
                "Vedi trofei e obiettivi\nsbloccati."
            },
            {
                "Exportar, importar o\nrespaldar tus partidas.",
                "Export, import or back\nup your save files.",
                "Exporter, importer ou\nsauvegarder vos parties.",
                "Spielstände exportieren,\nimportieren & sichern.",
                "Esporta, importa o crea\nbackup dei salvataggi."
            }
        };
        Memory::Write32(posB, 0u);
        call(kHudLayoutFn, {581u, posB});
        const int16_t dx = int16_t(int16_t(Memory::Read16(posB + 0u)) + slideX);
        const int16_t dy = int16_t(Memory::Read16(posB + 2u));
        DrawNativeDescBox(call, scratchBuf, dx, dy, kOpcsDesc[cur][L]);
        return;
    }

    // --- MODE 2: "Gráficos" Submenu — all 7 Graphics options in Capcom's exact 7-row Opciones window ---
    if (rctx.mode == 2) {
        const int sel  = std::clamp(rctx.gfxCursor, 0, StartPortMenu::kGfxOptionCount - 1);
        const int rIdx = std::clamp(rctx.resolutionIndex, 0, 5);
        const int aIdx = std::clamp(rctx.aspectIndex, 0, 2);
        const int fIdx = std::clamp(rctx.fpsIndex, 0, 3);
        const int bIdx = std::clamp(rctx.bloomLevel, 0, 3);

        static constexpr const char* kGfxLabels[5][7] = {
            { "Resolución", "Aspecto", "Límite FPS", "V-Sync", "Contador FPS", "Texturas HD", "Bloom" },
            { "Resolution", "Aspect", "FPS Limit", "V-Sync", "FPS Counter", "HD Textures", "Bloom" },
            { "Résolution", "Format", "Limite FPS", "V-Sync", "Compteur FPS", "Textures HD", "Bloom" },
            { "Auflösung", "Bildformat", "FPS-Limit", "V-Sync", "FPS-Anzeige", "HD-Texturen", "Bloom" },
            { "Risoluzione", "Formato", "Limite FPS", "V-Sync", "Contatore FPS", "Texture HD", "Bloom" }
        };
        static constexpr const char* kResNative[5]  = { "Nativa", "Native", "Native", "Nativ", "Nativa" };
        static constexpr const char* kResBase[6]    = { "Wii 1x", "720p", "1080p", "1440p", "4K", "Nativa" };
        static constexpr const char* kAspFull[5]    = { "Completa", "Full", "Plein", "Vollbild", "Pieno" };
        static constexpr const char* kFpsVals[4]    = { "30 FPS", "60 FPS", "90 FPS", "120 FPS" };
        static constexpr const char* kBloomVals[5][4] = {
            { "No",  "Suave",  "Wii", "Intenso" },
            { "Off", "Soft",   "Wii", "High"    },
            { "Non", "Doux",   "Wii", "Fort"    },
            { "Aus", "Sanft",  "Wii", "Stark"   },
            { "No",  "Lieve",  "Wii", "Forte"   }
        };

        const char* resVal = (rIdx == 5) ? kResNative[L] : kResBase[rIdx];
        const char* aspVal = (aIdx == 0) ? "16:9" : ((aIdx == 1) ? kAspFull[L] : "4:3");

        const char* values[7] = {
            resVal,
            aspVal,
            kFpsVals[fIdx],
            rctx.vsync ? kYes[L] : kNo[L],
            rctx.showFps ? kYes[L] : kNo[L],
            rctx.hdTextures ? kYes[L] : kNo[L],
            kBloomVals[L][bIdx]
        };

        // Concise descriptions (every single line <= 24 chars!)
        static constexpr const char* kGfxDesc[5][7] = {
            { // ES
                "Cambia la resolución\ninterna del port.",
                "Relación de aspecto de\nla pantalla.",
                "Límite máximo de FPS\n(30, 60, 90 o 120).",
                "Sincronización vertical\npara evitar cortes.",
                "Muestra el contador de\nFPS en pantalla.",
                "Activa o desactiva las\ntexturas HD del pack.",
                "Intensidad del brillo\nsolar y atmósfera Wii."
            },
            { // EN
                "Change internal render\nresolution of the port.",
                "Screen aspect ratio\n(16:9, Full or 4:3).",
                "Maximum framerate limit\n(30, 60, 90 or 120).",
                "Vertical sync to\nprevent screen tearing.",
                "Show the live FPS\ncounter on screen.",
                "Enable or disable\ncustom HD textures.",
                "Wii-style sunlight\nbloom intensity."
            },
            { // FR
                "Change la résolution\ninterne du port.",
                "Format d'image\n(16:9, Plein ou 4:3).",
                "Limite maximale de FPS\n(30, 60, 90 ou 120).",
                "Synchro verticale pour\néviter les coupures.",
                "Affiche le compteur de\nFPS à l'écran.",
                "Active ou désactive les\ntextures HD du pack.",
                "Intensité du bloom et\natmosphère Wii."
            },
            { // DE
                "Ändert die interne\nAuflösung des Ports.",
                "Bildformat wählen\n(16:9, Voll oder 4:3).",
                "Maximale Bildrate\n(30, 60, 90 oder 120).",
                "Vertikale Sync gegen\nBildreißen (Tearing).",
                "Zeigt den FPS-Zähler\nauf dem Bildschirm.",
                "HD-Texturpaket aktiv.\noder deaktivieren.",
                "Intensität des Wii-\nLicht-Blooms."
            },
            { // IT
                "Cambia la risoluzione\ninterna del port.",
                "Formato schermo\n(16:9, Pieno o 4:3).",
                "Limite massimo di FPS\n(30, 60, 90 o 120).",
                "Sincronia verticale per\nevitare tagli video.",
                "Mostra il contatore di\nFPS su schermo.",
                "Attiva o disattiva le\ntexture HD del pack.",
                "Intensità del bloom\nsolare stile Wii."
            }
        };

        if (sel < 7) {
            DrawOptionsWindow(call, scratchBuf, kCatGfx[L], kGfxLabels[L], values, 7, sel,
                              kGfxDesc[L][sel], /*curPage=*/0, /*totalPages=*/2);
        } else {
            static constexpr const char* kFxLabels[5] = { "SSSR", "SSGR", "SSDL", "SSBloom", "Texture Res" };
            static constexpr const char* kFxVals[4] = { "Off", "Low", "Medium", "High" };
            static constexpr const char* kTexVals[6] = { "Full", "1/2", "1/4", "1/8", "1/16", "1/32" };
            static constexpr const char* kFxDesc[5] = { "Screen-space\nreflections.", "Screen-space\nlight rays.",
                                                        "Screen-space\ndynamic lighting.", "Screen-space\nbloom.",
                                                        "Restart to\napply." };
            const char* fxValues[5] = { kFxVals[std::clamp(rctx.sssrLevel, 0, 3)],
                                        kFxVals[std::clamp(rctx.ssgrLevel, 0, 3)],
                                        kFxVals[std::clamp(rctx.ssdlLevel, 0, 3)],
                                        kFxVals[std::clamp(rctx.ssbloomLevel, 0, 3)],
                                        kTexVals[std::clamp(rctx.textureShift, 0, 5)] };
            DrawOptionsWindow(call, scratchBuf, kCatGfx[L], kFxLabels, fxValues, 5, sel - 7,
                              kFxDesc[sel - 7], /*curPage=*/1, /*totalPages=*/2);
        }
        return;
    }

    // --- MODE 3: "Sistemas" Submenu — 2 pages (Page 1/2: 7 options, Page 2/2: Editar HUD) ---
    if (rctx.mode == 3) {
        const int sel  = std::clamp(rctx.sysCursor, 0, StartPortMenu::kSysOptionCount - 1);
        const int rLvl = std::clamp(rctx.rumbleLevel, 0, 3);
        const int curPage = (sel >= 7) ? 1 : 0;

        static constexpr const char* kSysLabels[5][8] = {
            { "Idioma",   "Daño flotante",  "Cámara objetivo", "Beber al andar", "Ballesta móvil", "Vibración",  "HUD dinámico",  "Editar HUD"    },
            { "Language", "Damage Popups",  "Target Camera",   "Drink & Walk",   "Mobile Bowgun",  "Vibration",  "Dynamic HUD",   "Edit HUD"      },
            { "Langue",   "Dégâts affich.", "Caméra cible",    "Boire en march.", "Fusarbal. mob.", "Vibration", "ATH dynamique", "Éditer l'ATH"  },
            { "Sprache",  "Schadenszahl",   "Zielkamera",      "Trinken+Gehen",  "Mob. Bogengeh.", "Vibration",  "Dynam. HUD",    "HUD anpassen"  },
            { "Lingua",   "Danni visibili", "Cam. bersaglio",  "Bevi in moto",   "Balestra mob.",  "Vibrazione", "HUD dinamico",  "Modifica HUD"  }
        };

        static constexpr const char* kLangVals[5] = {
            "Español", "English", "Français", "Deutsch", "Italiano"
        };
        static constexpr const char* kRumbleVals[5][4] = {
            { "No",  "Suave",  "Normal",  "Fuerte" },
            { "Off", "Soft",   "Normal",  "Strong" },
            { "Non", "Douce",  "Normale", "Forte"  },
            { "Aus", "Leicht", "Normal",  "Stark"  },
            { "No",  "Lieve",  "Normale", "Forte"  }
        };

        const char* values[8] = {
            kLangVals[L],
            rctx.damageNumbers ? kYes[L] : kNo[L],
            rctx.targetCamera  ? kYes[L] : kNo[L],
            rctx.drinkWalk     ? kYes[L] : kNo[L],
            rctx.modernBowgun  ? kYes[L] : kNo[L],
            kRumbleVals[L][rLvl],
            rctx.wildsHud      ? kYes[L] : kNo[L],
            kEdit[L]
        };

        // Concise descriptions (every single line <= 24 chars!)
        static constexpr const char* kSysDesc[5][8] = {
            { // ES
                "Cambia el idioma de los\ntextos al instante.",
                "Muestra números de daño\nsobre los monstruos.",
                "Pulsa L para enfocar al\nmonstruo grande.",
                "Permite caminar o nadar\nal tomar pociones.",
                "Moverte al disparar y\nrecargar con ballesta.",
                "Intensidad de vibración\ndel mando estilo Rise.",
                "Barra de vida, stamina y\nfilo estilo MH Wilds.",
                "Mueve y escala el HUD de\npartida (todo editable)."
            },
            { // EN
                "Change in-game text\nlanguage instantly.",
                "Show floating damage\nnumbers on monsters.",
                "Tap L to lock camera\nonto a large monster.",
                "Walk or swim slowly\nwhile drinking items.",
                "Move while aiming,\nshooting and reloading.",
                "MH Rise-style controller\nvibration intensity.",
                "MH Wilds-style health,\nstamina & blade HUD.",
                "Move and resize every\nin-game HUD element."
            },
            { // FR
                "Change la langue des\ntextes instantanément.",
                "Affiche les dégâts\nflottants sur monstres.",
                "Appuyez sur L pour\ncibler le grand monstre.",
                "Permet de marcher en\nbuvant des potions.",
                "Bouger en visant, tirant\net rechargeant.",
                "Intensité de vibration\nmanette style Rise.",
                "Jauges vie, endurance\net tranchant MH Wilds.",
                "Déplacer et redimens.\ntout l'ATH en jeu."
            },
            { // DE
                "Ändert die Spielsprache\nsofort im Spiel.",
                "Zeigt Schadenszahlen\nüber Monstern an.",
                "Drücke L, um große\nMonster anzuvisieren.",
                "Beim Trinken von\nTränken weiterbewegen.",
                "Beim Zielen, Schießen\nund Nachladen bewegen.",
                "Controller-Vibration\nim MH-Rise-Stil.",
                "MH-Wilds-HUD für Leben,\nAusdauer & Schärfe.",
                "Position und Größe aller\nHUD-Elemente anpassen."
            },
            { // IT
                "Cambia subito la lingua\ndei testi di gioco.",
                "Mostra i numeri di\ndanno sui mostri.",
                "Premi L per puntare\nun mostro grande.",
                "Permette di muoversi\nmentre bevi pozioni.",
                "Muoviti mentre miri,\nspari e ricarichi.",
                "Intensità vibrazione\npad in stile MH Rise.",
                "Barre vita, vigore e\nacutezza stile Wilds.",
                "Sposta e ridimensiona\ntutto l'HUD in gioco."
            }
        };

        if (curPage == 0) {
            DrawOptionsWindow(call, scratchBuf, kCatSys[L],
                              kSysLabels[L], values, 7, sel, kSysDesc[L][sel],
                              /*curPage=*/0, /*totalPages=*/2,
                              /*editingValue=*/rctx.sysEditing);
        } else {
            const char* p2Labels[1] = { kSysLabels[L][7] };
            const char* p2Values[1] = { values[7] };
            DrawOptionsWindow(call, scratchBuf, kCatSys[L],
                              p2Labels, p2Values, 1, 0, kSysDesc[L][7],
                              /*curPage=*/1, /*totalPages=*/2,
                              /*editingValue=*/false);
        }
        return;
    }

    // --- MODE 4: "Controles" Submenu — all 7 Controls options in Capcom's exact 7-row Opciones window ---
    if (rctx.mode == 4) {
        const int sel   = std::clamp(rctx.ctrlCursor, 0, StartPortMenu::kCtrlOptionCount - 1);
        const int opIdx = std::clamp(rctx.opacityIndex, 0, 3);
        const int sIdx  = std::clamp(rctx.touchSensIndex, 0, 3);

        static constexpr const char* kCtrlLabels[5][7] = {
            { "Diseño", "Visibilidad", "Opacidad", "Sensib. táctil", "Botones especiales", "Distribución mando", "Distribución teclado" },
            { "Layout", "Visibility",  "Opacity",  "Touch Sens.",    "Special Buttons",    "Gamepad Layout",     "Keyboard Layout"      },
            { "Disposition", "Visibilité", "Opacité", "Sens. tactile", "Boutons spéciaux", "Config. manette",    "Config. clavier"      },
            { "Layout", "Sichtbarkeit", "Deckkraft", "Touch-Empf.",  "Spezialtasten",      "Controller-Beleg.",  "Tastatur-Belegung"    },
            { "Aspetto", "Visibilità", "Opacità",  "Sens. touch",    "Tasti speciali",     "Layout gamepad",     "Layout tastiera"      }
        };
        static constexpr const char* kOpVals[4]   = { "25%", "50%", "75%", "100%" };
        static constexpr const char* kSensVals[4] = { "0.5x", "1.0x", "1.5x", "2.0x" };

        const char* values[7] = {
            kEdit[L],
            rctx.touchVisible ? kYes[L] : kNo[L],
            kOpVals[opIdx],
            kSensVals[sIdx],
            "...",
            kEdit[L],
            kEdit[L]
        };

        // Concise descriptions (every single line <= 24 chars!)
        static constexpr const char* kCtrlDesc[5][7] = {
            { // ES
                "Cambia diseño (.PNG) y\nposición táctil.",
                "Muestra u oculta los\nbotones en pantalla.",
                "Ajusta la transparencia\nde controles táctiles.",
                "Velocidad de cámara al\ndeslizar en pantalla.",
                "Abre el menú para elegir\nmacros (M1 a M4).",
                "Abre el editor de\nbotones del mando.",
                "Abre el editor de\nteclas del teclado."
            },
            { // EN
                "Customize .PNG skins and\ntouch button positions.",
                "Show or hide on-screen\ntouch buttons.",
                "Adjust opacity of the\non-screen touch buttons.",
                "Free camera swipe speed\non touchscreen.",
                "Open menu to toggle\nweapon macros (M1-M4).",
                "Open physical gamepad\nbutton mapping editor.",
                "Open PC keyboard key\nbinding editor."
            },
            { // FR
                "Modifier les icônes PNG\net positions tactiles.",
                "Afficher ou masquer les\nboutons tactiles.",
                "Régler l'opacité des\nboutons tactiles.",
                "Vitesse caméra libre en\nglissant sur l'écran.",
                "Ouvrir le menu des\nmacros (M1 à M4).",
                "Ouvrir l'éditeur de\nboutons de la manette.",
                "Ouvrir l'éditeur de\ntouches du clavier."
            },
            { // DE
                "PNG-Design und Touch-\nPositionen anpassen.",
                "Touch-Tasten auf dem\nBildschirm zeigen.",
                "Transparenz der Touch-\nTasten anpassen.",
                "Kamerageschwindigkeit\nbeim Wischen.",
                "Menü für Waffen-Makros\n(M1 bis M4) öffnen.",
                "Editor für Controller-\nTastenbelegung öffnen.",
                "Editor für Tastatur-\nTastenbelegung öffnen."
            },
            { // IT
                "Modifica icone .PNG e\nposizione tasti touch.",
                "Mostra o nascondi i\ntasti su schermo.",
                "Regola la trasparenza\ndei tasti su schermo.",
                "Velocità telecamera al\ntocco sullo schermo.",
                "Apri il menu per le\nmacro (da M1 a M4).",
                "Apri l'editor pulsanti\ndel gamepad.",
                "Apri l'editor tasti\ndella tastiera."
            }
        };

        DrawOptionsWindow(call, scratchBuf, kCatCtrl[L],
                          kCtrlLabels[L], values, 7, sel, kCtrlDesc[L][sel]);
        return;
    }

    // --- MODE 5: "Botones especiales" (Macros M1..M4 submenu) ---
    if (rctx.mode == 5) {
        const int sel = std::clamp(rctx.macroCursor, 0, StartPortMenu::kMacroOptionCount - 1);
        static constexpr const char* kMacroTitle[5] = {
            "Botones especiales", "Special Buttons", "Boutons spéciaux", "Spezialtasten", "Tasti speciali"
        };
        static constexpr const char* kMacroLabels[4] = {
            "M1 (A+X)", "M2 (B+Y)", "M3 (L+R)", "M4 (A+B)"
        };
        const char* values[4] = {
            rctx.macro1 ? kYes[L] : kNo[L],
            rctx.macro2 ? kYes[L] : kNo[L],
            rctx.macro3 ? kYes[L] : kNo[L],
            rctx.macro4 ? kYes[L] : kNo[L]
        };
        static constexpr const char* kMacroDesc[5][4] = {
            {
                "Botón macro M1:\npulsa A+X a la vez.",
                "Botón macro M2:\npulsa B+Y a la vez.",
                "Botón macro M3:\npulsa L+R a la vez.",
                "Botón macro M4:\npulsa A+B a la vez."
            },
            {
                "Macro button M1:\npresses A+X together.",
                "Macro button M2:\npresses B+Y together.",
                "Macro button M3:\npresses L+R together.",
                "Macro button M4:\npresses A+B together."
            },
            {
                "Bouton macro M1 :\nappuie sur A+X.",
                "Bouton macro M2 :\nappuie sur B+Y.",
                "Bouton macro M3 :\nappuie sur L+R.",
                "Bouton macro M4 :\nappuie sur A+B."
            },
            {
                "Makro-Taste M1:\ndrückt A+X gleichzeitig.",
                "Makro-Taste M2:\ndrückt B+Y gleichzeitig.",
                "Makro-Taste M3:\ndrückt L+R gleichzeitig.",
                "Makro-Taste M4:\ndrückt A+B gleichzeitig."
            },
            {
                "Tasto macro M1:\npreme A+X insieme.",
                "Tasto macro M2:\npreme B+Y insieme.",
                "Tasto macro M3:\npreme L+R insieme.",
                "Tasto macro M4:\npreme A+B insieme."
            }
        };

        DrawOptionsWindow(call, scratchBuf, kMacroTitle[L],
                          kMacroLabels, values, 4, sel, kMacroDesc[L][sel]);
        return;
    }

    // --- MODE 6: "Diseño" (Button Skins .PNG / Touch Layout / Reset submenu) ---
    if (rctx.mode == 6) {
        const int sel = std::clamp(rctx.designCursor, 0, StartPortMenu::kDesignOptionCount - 1);
        static constexpr const char* kDesTitle[5] = {
            "Diseño", "Layout", "Disposition", "Layout", "Aspetto"
        };
        static constexpr const char* kDesLabels[5][3] = {
            { "Aspecto (.PNG)", "Posición táctil", "Restablecer" },
            { "Button Skins",   "Touch Position",  "Reset Layout" },
            { "Icônes (.PNG)",  "Posit. tactile",  "Réinitialiser" },
            { "Tasten (.PNG)",  "Touch-Position",  "Zurücksetzen" },
            { "Icone (.PNG)",   "Posizione touch", "Ripristina" }
        };
        const char* values[3] = { kEdit[L], kEdit[L], kReset[L] };
        static constexpr const char* kDesDesc[5][3] = {
            {
                "Cambia la imagen .PNG\nde cada botón táctil.",
                "Mueve y redimensiona\nlos botones en pantalla.",
                "Restaura la posición\noriginal de los botones."
            },
            {
                "Pick a custom .PNG image\nfor each touch button.",
                "Move and resize touch\nbuttons on screen.",
                "Restore default touch\nbutton positions."
            },
            {
                "Choisir une image .PNG\npour chaque bouton.",
                "Déplacer et ajuster les\nboutons à l'écran.",
                "Rétablir les positions\npar défaut des boutons."
            },
            {
                "Eigenes .PNG-Bild pro\nTouch-Taste wählen.",
                "Touch-Tasten bewegen\nund Größe ändern.",
                "Standard-Positionen der\nTasten wiederherstellen."
            },
            {
                "Scegli un'immagine .PNG\nper ogni tasto touch.",
                "Sposta e ridimensiona\ni tasti su schermo.",
                "Ripristina le posizioni\npredefinite dei tasti."
            }
        };

        DrawOptionsWindow(call, scratchBuf, kDesTitle[L],
                          kDesLabels[L], values, 3, sel, kDesDesc[L][sel]);
        return;
    }

    // --- MODE 7: "Guardado" (Export / Import / Backup with folder location picker) ---
    if (rctx.mode == 7) {
        const int sel = std::clamp(rctx.saveCursor, 0, StartPortMenu::kSaveOptionCount - 1);
        static constexpr const char* kSaveLabels[5][3] = {
            { "Exportar",    "Importar",    "Crear respaldo" },
            { "Export",      "Import",      "Create Backup"  },
            { "Exporter",    "Importer",    "Créer backup"   },
            { "Exportieren", "Importieren", "Backup erst."   },
            { "Esporta",     "Importa",     "Crea backup"    }
        };
        const char* values[3] = { kPick[L], kPick[L], kPick[L] };
        static constexpr const char* kSaveDesc[5][3] = {
            {
                "Elige carpeta donde\nexportar tu partida.",
                "Elige carpeta desde\ndonde importar partida.",
                "Elige carpeta donde\ncrear copia de respaldo."
            },
            {
                "Choose folder to export\nyour save files to.",
                "Choose folder to import\na Dolphin save from.",
                "Choose folder to create\na save backup in."
            },
            {
                "Choisir le dossier où\nexporter la sauvegarde.",
                "Choisir le dossier d'où\nimporter la sauvegarde.",
                "Choisir le dossier où\ncréer la sauvegarde."
            },
            {
                "Zielordner für den\nSpielstand-Export.",
                "Quellordner für den\nDolphin-Import wählen.",
                "Zielordner für die\nSicherung wählen."
            },
            {
                "Scegli la cartella dove\nesportare i salvataggi.",
                "Scegli la cartella da\ncui importare i dati.",
                "Scegli la cartella dove\ncreare il backup."
            }
        };

        DrawOptionsWindow(call, scratchBuf, kCatSave[L],
                          kSaveLabels[L], values, 3, sel, kSaveDesc[L][sel]);
        return;
    }
}

} // namespace

namespace StartPortMenu {

void SetRenderContext(const RenderContext& ctx) {
    g_renderModeFast.store(ctx.mode, std::memory_order_release);
    std::lock_guard<std::mutex> lock(g_ctxMutex);
    g_renderCtx = ctx;
}

uint8_t BeginUiSuppressIfNeeded() {
    const int mode = g_renderModeFast.load(std::memory_order_acquire);
    if (mode < 1 || mode > 7) return 0xFFu;
    if (!IsSelectMenuRootOpen()) return 0xFFu;
    const uint8_t saved = Memory::Read8(kSelectMenuWork + kMenuLayerOff);
    // Setting layer byte to 99 makes func_802A1778 return immediately without drawing
    // Cazador/Info underneath our Opcs. or submenus native UI!
    Memory::Write8(kSelectMenuWork + kMenuLayerOff, 99u);
    return saved;
}

void EndUiSuppress(uint8_t savedLayer) {
    if (savedLayer != 0xFFu && Memory::Contains(kSelectMenuWork, 4u)) {
        Memory::Write8(kSelectMenuWork + kMenuLayerOff, savedLayer);
    }
}

void UpdateFromGameHud(GuestCall& call, uint32_t scratchBuf) {
    // Drain any queued live language hot-swap on the game thread (works both in Select menu and F10 menu!)
    const int langReq = g_pendingLangHotSwap.exchange(-1, std::memory_order_acq_rel);
    if (langReq >= 0) {
        PerformLanguageHotSwapOnGameThread(call, scratchBuf, langReq);
    }

    if (!Memory::Contains(kSelectMenuWork, 816u))
        return;

    // Drain any queued native menu sound effect on the game thread
    const int se = g_pendingSe.exchange(-1, std::memory_order_acq_rel);
    if (se >= 0) {
        call(kPlayMenuSeFn, {uint32_t(se)});
    }

    if (!IsSelectMenuRootOpen()) {
        g_pendingNativeTab.store(-1, std::memory_order_relaxed);
        g_pendingCloseMenu.store(false, std::memory_order_relaxed);
        std::lock_guard<std::mutex> lock(g_mutex);
        g_state.rootActive = false;
        g_lastUpdate = Clock::now();
        return;
    }

    // Handle native close-menu request (matches loc_802A09F8 in func_802A0804)
    if (g_pendingCloseMenu.exchange(false, std::memory_order_acq_rel)) {
        Memory::Write8(kSelectMenuWork + kMenuLayerOff, 2u);
        Memory::Write8(kSelectMenuWork + kMenuSubStepOff, 0u);
        Memory::Write8(kSelectMenuWork + kMenuClosingOff, 2u);
        g_renderModeFast.store(0, std::memory_order_release);
        {
            std::lock_guard<std::mutex> ctxLock(g_ctxMutex);
            g_renderCtx.mode = 0;
        }
        std::lock_guard<std::mutex> lock(g_mutex);
        g_state.rootActive = false;
        g_lastUpdate = Clock::now();
        return;
    }

    const int tabCount = std::clamp(int(int8_t(Memory::Read8(kSelectMenuWork + kMenuTabCountOff))), 2, 3);
    const int rowCount = std::clamp(int(int8_t(Memory::Read8(kSelectMenuWork + kMenuRowCountOff))), 1, 8);

    // Apply any requested native tab switch (0=Cazador, 1=Info, 2=Ciudad)
    const int reqTab = g_pendingNativeTab.exchange(-1, std::memory_order_acq_rel);
    if (reqTab >= 0 && reqTab < tabCount) {
        Memory::Write8(kSelectMenuWork + kMenuActiveTabOff, uint8_t(reqTab));
        call(kSetMenuTabFn, {kSelectMenuWork, uint32_t(reqTab)});
        const int curRow = std::clamp(int(int8_t(Memory::Read8(kSelectMenuWork + kMenuCursorRowOff))), 0, rowCount - 1);
        call(kSetMenuCursorFn, {kSelectMenuWork, uint32_t(curRow)});
    }

    const int nativeTab = std::clamp(int(int8_t(Memory::Read8(kSelectMenuWork + kMenuActiveTabOff))), 0, tabCount - 1);
    const int16_t slideX = int16_t(int(Memory::Read8(kSelectMenuWork + kMenuSlideOff)) * 100);

    // Draw our 100% Capcom-native UI right into MH3's active GX UI pass!
    RenderContext rctx{};
    {
        std::lock_guard<std::mutex> ctxLock(g_ctxMutex);
        rctx = g_renderCtx;
    }
    RenderNativeOverlay(call, scratchBuf, rctx, nativeTab, tabCount, slideX);

    // Query MH3's live widescreen HUD scale and exact Select (-) Menu layout rects for hit-testing
    call(kHudScaleXFn);
    float hudScaleX = float(call.F1());
    if (hudScaleX < 0.75f || hudScaleX > 2.5f) {
        hudScaleX = 4.0f / 3.0f;
    }
    const float denomX = 640.0f * hudScaleX;
    const float denomY = 480.0f;

    const uint32_t posA = scratchBuf + kOffPosA;
    const uint32_t posB = scratchBuf + kOffPosB;
    int16_t baseX = 0, baseY = 0;
    State next{};
    next.rootActive = true;
    next.nativeTab  = nativeTab;
    next.tabCount   = tabCount;
    next.rowCount   = rowCount;
    next.hudScaleX  = hudScaleX;

    int16_t descX = 0, descY = 0;
    next.frameBox = QueryAbsoluteSprite(call, 488u, posA, slideX, denomX, denomY, &baseX, &baseY);
    next.descBox  = QueryAbsoluteSprite(call, 581u, posA, slideX, denomX, denomY, &descX, &descY);
    next.cazTab   = QueryChildSprite(call, 501u, baseX, baseY, denomX, denomY);
    next.infoTab  = QueryChildSprite(call, 502u, baseX, baseY, denomX, denomY);
    next.opcsTab  = QueryChildSprite(call, 503u, baseX, baseY, denomX, denomY);
    if (tabCount >= 3 && next.descBox.valid) {
        next.onlineOpcsBtn.x = float(descX + 4) / denomX;
        next.onlineOpcsBtn.y = float(descY + 79) / denomY;
        next.onlineOpcsBtn.w = 80.0f / denomX;
        next.onlineOpcsBtn.h = 27.0f / denomY;
        next.onlineOpcsBtn.valid = true;
    }

    int16_t row0X = 0, row0Y = 0;
    QueryAbsoluteSprite(call, 540u, posA, slideX, denomX, denomY, &row0X, &row0Y);
    if (next.frameBox.valid) {
        next.row0.x = float(row0X) / denomX;
        next.row0.y = float(row0Y) / denomY;
        next.row0.w = 208.0f / denomX;
        next.row0.h = 22.0f / denomY;
        next.row0.valid = true;
        next.rowStrideNorm = 26.0f / denomY;
    }

    // Exact hit rects for all 7 right value boxes inside "Gráficos" (1868 + 1891..1897, each 80x27)
    int16_t optX = 0, optY = 0;
    QueryAbsoluteSprite(call, 1868u, posA, 0, denomX, denomY, &optX, &optY);
    if (optX != 0 || optY != 0) {
        // Page 2 reuses the first rows' boxes, so only 7 layout sprites exist.
        for (int i = 0; i < 7; ++i) {
            Memory::Write32(posB, 0u);
            call(kHudLayoutFn, {1891u + uint32_t(i), posB});
            const int16_t rx = int16_t(Memory::Read16(posB + 0u));
            const int16_t ry = int16_t(Memory::Read16(posB + 2u));
            next.optValBoxes[i].x = float(optX + rx) / denomX;
            next.optValBoxes[i].y = float(optY + ry) / denomY;
            next.optValBoxes[i].w = 80.0f / denomX;
            next.optValBoxes[i].h = 27.0f / denomY;
            next.optValBoxes[i].valid = true;
        }
    }

    std::lock_guard<std::mutex> lock(g_mutex);
    g_state = next;
    g_lastUpdate = Clock::now();
}

void Clear() {
    g_renderModeFast.store(0, std::memory_order_release);
    {
        std::lock_guard<std::mutex> ctxLock(g_ctxMutex);
        g_renderCtx.mode = 0;
    }
    std::lock_guard<std::mutex> lock(g_mutex);
    g_state.rootActive = false;
    g_lastUpdate = Clock::now();
}

State GetState() {
    std::lock_guard<std::mutex> lock(g_mutex);
    if (!g_state.rootActive) {
        return State{};
    }
    const double staleSec = std::chrono::duration<double>(Clock::now() - g_lastUpdate).count();
    if (staleSec > 0.25) {
        g_state.rootActive = false;
        return State{};
    }
    return g_state;
}

void QueueSound(int seId) {
    if (seId >= 0) {
        g_pendingSe.store(seId, std::memory_order_release);
    }
}

void RequestNativeTab(int tab) {
    if (tab >= 0 && tab <= 2) {
        g_pendingNativeTab.store(tab, std::memory_order_release);
    }
}

void RequestCloseMenu() {
    g_pendingCloseMenu.store(true, std::memory_order_release);
}

void RequestLanguageHotSwap(int choice) {
    if (choice >= 0 && choice <= 4) {
        g_pendingLangHotSwap.store(choice, std::memory_order_release);
    }
}

} // namespace StartPortMenu
