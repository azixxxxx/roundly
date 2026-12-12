#pragma once

#include <cstddef>
#include <cstdint>

namespace roundly {

inline constexpr uint32_t kProtocolVersion = 1;
inline constexpr uint32_t kMaxShapes = 64;
inline constexpr uint32_t kMaxStates = 8;

enum class MaterialKind : uint32_t {
    Clear = 0,
    Solid = 1,
    Acrylic = 2,
    WindowsBlur = 3,
    MicaEmulated = 4,
    MicaAltEmulated = 5,
    LiquidGlassIos26 = 6,
    LiquidGlassIos27 = 7,       // ABI v1 Liquid Glass frosted variant (shares continuous optical path with LiquidGlassIos26)
    Aero7 = 8                   // Reserved/deprecated (ABI v1); migrated to Acrylic
};

enum class LayoutMode : uint32_t {
    Docked = 0,
    ChromebookPill = 1,
    Islands = 2,
    IndividualElements = 3
};

enum class ElementShapeKind : uint32_t {
    Default = 0,
    Circle = 1,
    Square = 2,
    Squircle = 3,
    Capsule = 4
};

enum class RenderTier : uint32_t {
    Auto = 0,
    T0_Static = 1,
    T1_CompositionLive = 2,
    T2_BakedExact = 3,
    T3_LiveExact = 4
};

enum class DynamicStateId : uint32_t {
    Desktop = 0,
    VisibleWindow = 1,
    MaximizedWindow = 2,
    StartOpen = 3,
    SearchOpen = 4,
    BatterySaver = 5,
    FullscreenApp = 6,
    Count = 7
};

enum class TaskbarEdge : uint32_t {
    Left = 0,
    Top = 1,
    Right = 2,
    Bottom = 3
};

enum class TaskbarSizeMode : uint32_t {
    Compact = 0,
    Standard = 1,
    Spacious = 2,
    Custom = 3
};

enum class TaskbarNodeRole : uint32_t {
    Unknown = 0,
    TaskbarFrame = 1,
    RootGrid = 2,
    BackgroundControl = 3,
    BackgroundFill = 4,
    BackgroundStroke = 5,
    ScreenEdgeStroke = 6,
    Gripper = 7,
    ItemsRepeater = 8,
    StartButton = 9,
    SearchOrSystemButton = 10,
    WidgetsButton = 11,
    AppButton = 12,
    AppButtonBackground = 13,
    SystemTrayExtension = 14,
    SystemTrayFrame = 15,
    ControlCenterButton = 16,
    NotificationCenterButton = 17,
    TrayChevronButton = 18,
    TrayIcon = 19,
    ShowDesktopButton = 20,
    OverflowRoot = 21,
    OverflowBackgroundBorder = 22,
    TrayButtonBackground = 23,
    RunningIndicator = 24,
    InputIndicator = 25,
    TextContent = 26
};

#pragma pack(push, 4)

struct GlassMaterialParams {
    uint32_t material;          // MaterialKind
    uint32_t preferredTier;     // RenderTier
    float refraction;
    float edgeWidth;
    float dispersion;
    float blur;
    float saturation;
    float smoothK;
    float tintR;
    float tintG;
    float tintB;
    float tintOpacity;
    float rimDarkening;
    float specularIntensity;
    float specularSharpness;
    float fresnel;
    float lightDirX;
    float lightDirY;
    uint32_t aeroReflections;   // Legacy ABI v1 field (bit 0 = deprecated Aero reflections; NEVER pack new optical models here)
};
static_assert(sizeof(GlassMaterialParams) == 76, "GlassMaterialParams size mismatch");

struct ElementStyleParams {
    uint32_t shape;             // ElementShapeKind
    float cornerRadius;
    float squircleExp;
    float padding;
    float margin;
    uint32_t showOwnBackdrop;
};
static_assert(sizeof(ElementStyleParams) == 24, "ElementStyleParams size mismatch");

struct LayoutGeometryParams {
    uint32_t mode;              // LayoutMode
    uint32_t sizeMode;          // TaskbarSizeMode
    float customThicknessPx;
    float outerMarginEdge;
    float outerMarginEnds;
    float islandGap;
    float capsuleCornerRadius;
    float squircleExp;
    uint32_t clickThroughBetweenIslands;
    uint32_t clickThroughBetweenIcons;
    uint32_t fittsEdgeExtend;
    uint32_t styleTrayOverflow; // Legacy ABI v1 field; keep 0 for native Win11 flyout transparency
    ElementStyleParams startButton;
    ElementStyleParams appButtons;
    ElementStyleParams trayArea;
    ElementStyleParams notificationArea;
};
static_assert(sizeof(LayoutGeometryParams) == 144, "LayoutGeometryParams size mismatch");

struct StateRuleOverride {
    uint32_t enabled;
    GlassMaterialParams material;
    LayoutGeometryParams layout;
};
static_assert(sizeof(StateRuleOverride) == 224, "StateRuleOverride size mismatch");

struct RoundlyConfigSnapshot {
    uint32_t protocolVersion;
    uint32_t revision;
    uint32_t enabled;
    uint32_t activePresetIndex;
    GlassMaterialParams baseMaterial;
    LayoutGeometryParams baseLayout;
    StateRuleOverride states[7]; // Indexed by DynamicStateId (0..6)
};
static_assert(sizeof(RoundlyConfigSnapshot) == 1804, "RoundlyConfigSnapshot size mismatch");

struct RoundlyShapeRect {
    float x;
    float y;
    float w;
    float h;
    float cornerRadius;
    float squircleExp;
    uint32_t groupId;
    uint32_t flags;
};
static_assert(sizeof(RoundlyShapeRect) == 32, "RoundlyShapeRect size mismatch");

struct RoundlyLayoutFrame {
    uint32_t protocolVersion;
    uint32_t monitorIndex;
    uint32_t edge;              // TaskbarEdge
    uint32_t dpi;
    uint32_t widthPx;
    uint32_t heightPx;
    float cursorX;
    float cursorY;
    uint32_t shapeCount;
    RoundlyShapeRect shapes[64];
};
static_assert(sizeof(RoundlyLayoutFrame) == 2084, "RoundlyLayoutFrame size mismatch");

struct RoundlyStatusSnapshot {
    uint32_t protocolVersion;
    uint32_t daemonPid;
    uint32_t explorerPid;
    uint32_t tapAttached;
    uint32_t safeModeActive;
    uint32_t conflictDetected;
    uint32_t activeState;       // DynamicStateId
    uint32_t activeRenderTier;  // RenderTier
    uint32_t taskbarEdge;       // TaskbarEdge
    uint32_t liveWallpaperDetected;
    float lastRenderGpuMs;
    uint32_t appliedRevision;
    char conflictName[64];
    char osBuild[32];
};
static_assert(sizeof(RoundlyStatusSnapshot) == 144, "RoundlyStatusSnapshot size mismatch");

#pragma pack(pop)

} // namespace roundly
