using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using System.Text;

namespace Roundly.Settings.Interop;

public static class RoundlyProtocol
{
    public const uint ProtocolVersion = 1;
    public const uint MaxShapes = 64;
    public const uint MaxStates = 8;
    public const int DynamicStateCount = 7;
    public const uint MaxProfileSelectorRules = 32;
    public const uint AppearancePayloadVersion = 1;
    public const uint MotionCapsVersion = 1;
    public const uint MotionMaxPlanRecords = 64;
    public const int MotionPlanHeaderBytes = 40;
    public const int MotionPlanRecordBytes = 80;
    public const int MotionPlanMaxWireBytes = MotionPlanHeaderBytes + (int)MotionMaxPlanRecords * MotionPlanRecordBytes;

    public const uint IpcMagic = 0x524E4459u; // "RNDY"
    public const uint MaxIpcPayloadBytes = 1024u * 1024u;

    public const string DaemonPipeName = "RoundlyDaemonIpc";
    public const string DaemonPipeFullPath = @"\\.\pipe\RoundlyDaemonIpc";
}

public enum WallpaperColorSource : uint
{
    Unavailable = 0,
    StaticWallpaper = 1,
    SolidDesktop = 2,
    StaticWallpaperFallback = 3,
    SystemAccent = 4,
    NeutralFallback = 5
}

public enum AppearancePhase : uint
{
    PrepareRender = 0,
    ApplyTap = 1,
    Applied = 2
}

public enum AppearanceFallbackReason : uint
{
    None = 0,
    LiveWallpaper = 1,
    BatterySaver = 2,
    SoftwareAdapter = 3,
    GpuBudget = 4,
    NoStaticImage = 5,
    WallpaperBrushUnavailable = 6,
    HostBackdropUnavailable = 7,
    TransparencyDisabled = 8,
    HighContrast = 9,
    SurfaceUnavailable = 10,
    LegacyComponent = 11,
    DeviceLost = 12,
    AnalysisUnavailable = 13
}

public static class WallpaperAnalysisFlags
{
    public const uint Valid = 1u << 0;
    public const uint HasHue = 1u << 1;
    public const uint Live = 1u << 2;
    public const uint Solid = 1u << 3;
    public const uint HasStrip = 1u << 4;
    public const uint HasMica = 1u << 5;
    public const uint Software = 1u << 6;
    public const uint HasLuma = 1u << 7;
}

public static class AppearanceFlags
{
    public const uint Adaptive = 1u << 0;
    public const uint Light = 1u << 1;
    public const uint HighContrast = 1u << 2;
    public const uint TransparencyOff = 1u << 3;
    public const uint Saver = 1u << 4;
    public const uint TintApplied = 1u << 5;
    public const uint NativeMica = 1u << 6;
    public const uint SurfaceReady = 1u << 7;
    public const uint Applied = 1u << 8;
    public const uint Custom = 1u << 9;
    public const uint Disabled = 1u << 10;
    public const uint LumaAdapted = 1u << 11;
    public const uint LumaLightBg = 1u << 12;
    public const uint LumaDarkBg = 1u << 13;
}

public static class WallpaperChangeFlags
{
    public const uint ImageChanged = 1u << 0;
    public const uint LayoutChanged = 1u << 1;
    public const uint LiveChanged = 1u << 2;
    public const uint DeviceChanged = 1u << 3;
    public const uint MonitorRemoved = 1u << 4;
}

public enum MaterialKind : uint
{
    Clear = 0,
    Solid = 1,
    Acrylic = 2,
    WindowsBlur = 3,
    MicaEmulated = 4,
    MicaAltEmulated = 5,
    LiquidGlassIos26 = 6,
    LiquidGlassIos27 = 7,       // ABI v1 Liquid Glass frosted variant
    Aero7 = 8                   // Reserved/deprecated (ABI v1); migrated to Acrylic
}

public enum LayoutMode : uint
{
    Docked = 0,
    ChromebookPill = 1,
    Islands = 2,
    IndividualElements = 3
}

public enum ElementShapeKind : uint
{
    Default = 0,
    Circle = 1,
    Square = 2,
    Squircle = 3,
    Capsule = 4
}

public enum RenderTier : uint
{
    Auto = 0,
    T0_Static = 1,
    T1_CompositionLive = 2,
    T2_BakedExact = 3,
    T3_LiveExact = 4
}

public enum DynamicStateId : uint
{
    Desktop = 0,
    VisibleWindow = 1,
    MaximizedWindow = 2,
    StartOpen = 3,
    SearchOpen = 4,
    BatterySaver = 5,
    FullscreenApp = 6,
    Count = 7
}

public enum TaskbarEdge : uint
{
    Left = 0,
    Top = 1,
    Right = 2,
    Bottom = 3
}

public enum TaskbarSizeMode : uint
{
    Compact = 0,
    Standard = 1,
    Spacious = 2,
    Custom = 3
}

public enum RoundlyIpcMsgType : uint
{
    Ping = 1,
    GetConfig = 2,
    SetConfig = 3,
    GetStatus = 4,
    ResetTaskbar = 5,
    ApplyPreset = 6,
    LayoutUpdate = 7,
    TransferSurfaceHandle = 8,
    TapHeartbeat = 9,
    ExitSafeMode = 10,
    Hello = 11,
    Detach = 12,
    LogBatch = 13,
    SetSelectorProfile = 14,
    RoleHealth = 15,
    WallpaperChanged = 16,
    GetWallpaperAnalysis = 17,
    SetMonitorAppearance = 18,
    WallpaperAnalysisChanged = 19,
    GetMonitorAppearance = 20,
    TransferSurfaceCancel = 21,
    MotionCaps = 25,
    MotionPlan = 26,
    MotionPointer = 27,
    SurfaceState = 28,
    Ack = 100,
    Error = 101
}

[StructLayout(LayoutKind.Sequential, Pack = 4)]
public struct GlassMaterialParams
{
    public uint Material;          // MaterialKind
    public uint PreferredTier;     // RenderTier
    public float Refraction;
    public float EdgeWidth;
    public float Dispersion;
    public float Blur;
    public float Saturation;
    public float SmoothK;
    public float TintR;
    public float TintG;
    public float TintB;
    public float TintOpacity;
    public float RimDarkening;
    public float SpecularIntensity;
    public float SpecularSharpness;
    public float Fresnel;
    public float LightDirX;
    public float LightDirY;
    public uint AeroReflections;   // Legacy ABI v1 field (bit 0 = deprecated Aero reflections)
}

[StructLayout(LayoutKind.Sequential, Pack = 4)]
public struct ElementStyleParams
{
    public uint Shape;             // ElementShapeKind
    public float CornerRadius;
    public float SquircleExp;
    public float Padding;
    public float Margin;
    public uint ShowOwnBackdrop;
}

[StructLayout(LayoutKind.Sequential, Pack = 4)]
public struct LayoutGeometryParams
{
    public uint Mode;              // LayoutMode
    public uint SizeMode;          // TaskbarSizeMode
    public float CustomThicknessPx;
    public float OuterMarginEdge;
    public float OuterMarginEnds;
    public float IslandGap;
    public float CapsuleCornerRadius;
    public float SquircleExp;
    public uint ClickThroughBetweenIslands;
    public uint ClickThroughBetweenIcons;
    public uint FittsEdgeExtend;
    public uint StyleTrayOverflow; // Legacy ABI v1 field; keep 0 for native Win11 flyout transparency
    public ElementStyleParams StartButton;
    public ElementStyleParams AppButtons;
    public ElementStyleParams TrayArea;
    public ElementStyleParams NotificationArea;
}

[StructLayout(LayoutKind.Sequential, Pack = 4)]
public struct StateRuleOverride
{
    public uint Enabled;
    public GlassMaterialParams Material;
    public LayoutGeometryParams Layout;
}

[StructLayout(LayoutKind.Sequential, Pack = 4)]
public struct RoundlyConfigSnapshot
{
    public uint ProtocolVersion;
    public uint Revision;
    public uint Enabled;
    public uint ActivePresetIndex;
    public GlassMaterialParams BaseMaterial;
    public LayoutGeometryParams BaseLayout;
    public StateRuleOverride State0;
    public StateRuleOverride State1;
    public StateRuleOverride State2;
    public StateRuleOverride State3;
    public StateRuleOverride State4;
    public StateRuleOverride State5;
    public StateRuleOverride State6;

    public StateRuleOverride GetState(DynamicStateId id) => id switch
    {
        DynamicStateId.Desktop => State0,
        DynamicStateId.VisibleWindow => State1,
        DynamicStateId.MaximizedWindow => State2,
        DynamicStateId.StartOpen => State3,
        DynamicStateId.SearchOpen => State4,
        DynamicStateId.BatterySaver => State5,
        DynamicStateId.FullscreenApp => State6,
        _ => throw new ArgumentOutOfRangeException(nameof(id))
    };

    public void SetState(DynamicStateId id, in StateRuleOverride value)
    {
        switch (id)
        {
            case DynamicStateId.Desktop: State0 = value; break;
            case DynamicStateId.VisibleWindow: State1 = value; break;
            case DynamicStateId.MaximizedWindow: State2 = value; break;
            case DynamicStateId.StartOpen: State3 = value; break;
            case DynamicStateId.SearchOpen: State4 = value; break;
            case DynamicStateId.BatterySaver: State5 = value; break;
            case DynamicStateId.FullscreenApp: State6 = value; break;
            default: throw new ArgumentOutOfRangeException(nameof(id));
        }
    }
}

[StructLayout(LayoutKind.Sequential, Pack = 4)]
public struct RoundlyShapeRect
{
    public float X;
    public float Y;
    public float W;
    public float H;
    public float CornerRadius;
    public float SquircleExp;
    public uint GroupId;
    public uint Flags;
}

[StructLayout(LayoutKind.Sequential, Pack = 4)]
public struct RoundlyShapeRectRow8
{
    public RoundlyShapeRect S0;
    public RoundlyShapeRect S1;
    public RoundlyShapeRect S2;
    public RoundlyShapeRect S3;
    public RoundlyShapeRect S4;
    public RoundlyShapeRect S5;
    public RoundlyShapeRect S6;
    public RoundlyShapeRect S7;
}

[StructLayout(LayoutKind.Sequential, Pack = 4)]
public struct RoundlyShapeRectBlock64
{
    public RoundlyShapeRectRow8 R0;
    public RoundlyShapeRectRow8 R1;
    public RoundlyShapeRectRow8 R2;
    public RoundlyShapeRectRow8 R3;
    public RoundlyShapeRectRow8 R4;
    public RoundlyShapeRectRow8 R5;
    public RoundlyShapeRectRow8 R6;
    public RoundlyShapeRectRow8 R7;

    public unsafe RoundlyShapeRect GetAt(int index)
    {
        if ((uint)index >= RoundlyProtocol.MaxShapes)
        {
            throw new ArgumentOutOfRangeException(nameof(index));
        }
        fixed (RoundlyShapeRectRow8* ptr = &R0)
        {
            return ((RoundlyShapeRect*)ptr)[index];
        }
    }

    public unsafe void SetAt(int index, in RoundlyShapeRect value)
    {
        if ((uint)index >= RoundlyProtocol.MaxShapes)
        {
            throw new ArgumentOutOfRangeException(nameof(index));
        }
        fixed (RoundlyShapeRectRow8* ptr = &R0)
        {
            ((RoundlyShapeRect*)ptr)[index] = value;
        }
    }
}

[StructLayout(LayoutKind.Sequential, Pack = 4)]
public struct RoundlyLayoutFrame
{
    public uint ProtocolVersion;
    public uint MonitorIndex;
    public uint Edge;              // TaskbarEdge
    public uint Dpi;
    public uint WidthPx;
    public uint HeightPx;
    public float CursorX;
    public float CursorY;
    public uint ShapeCount;
    public RoundlyShapeRectBlock64 Shapes;
}

[StructLayout(LayoutKind.Sequential, Pack = 4)]
public unsafe struct RoundlyStatusSnapshot
{
    public uint ProtocolVersion;
    public uint DaemonPid;
    public uint ExplorerPid;
    public uint TapAttached;
    public uint SafeModeActive;
    public uint ConflictDetected;
    public uint ActiveState;       // DynamicStateId
    public uint ActiveRenderTier;  // RenderTier
    public uint TaskbarEdge;       // TaskbarEdge
    public uint LiveWallpaperDetected;
    public float LastRenderGpuMs;
    public uint AppliedRevision;
    public fixed byte ConflictName[64];
    public fixed byte OsBuild[32];

    public readonly string GetConflictNameString()
    {
        fixed (byte* ptr = ConflictName)
        {
            return ReadNullTerminatedUtf8(ptr, 64);
        }
    }

    public readonly string GetOsBuildString()
    {
        fixed (byte* ptr = OsBuild)
        {
            return ReadNullTerminatedUtf8(ptr, 32);
        }
    }

    private static string ReadNullTerminatedUtf8(byte* ptr, int maxLen)
    {
        int len = 0;
        while (len < maxLen && ptr[len] != 0)
        {
            len++;
        }
        return len == 0 ? string.Empty : Encoding.UTF8.GetString(ptr, len);
    }
}

[StructLayout(LayoutKind.Sequential, Pack = 4)]
public struct RoundlyIpcHeader
{
    public uint Magic;
    public uint Version;
    public uint Type;
    public uint PayloadSize;
}

[StructLayout(LayoutKind.Sequential, Pack = 4)]
public struct RoundlySurfaceTransferPayload
{
    public ulong SurfaceHandleValue;
    public uint WidthPx;
    public uint HeightPx;
    public uint MonitorIndex;
    public uint Reserved;
}

[StructLayout(LayoutKind.Sequential, Pack = 4)]
public unsafe struct RoundlyTapHelloPayload
{
    public uint ProtocolVersion;
    public uint TapPid;
    public fixed byte TapVersion[32];
}

[StructLayout(LayoutKind.Sequential, Pack = 4)]
public unsafe struct RoundlySelectorRule
{
    public uint Role;
    public uint Flags;
    public fixed byte TypePattern[96];
    public fixed byte NamePattern[64];
    public fixed byte AutomationId[64];
    public fixed byte AncestorType[64];
    public fixed byte AncestorName[64];
}

[StructLayout(LayoutKind.Sequential, Pack = 4)]
public struct RoundlySelectorRuleRow8
{
    public RoundlySelectorRule R0;
    public RoundlySelectorRule R1;
    public RoundlySelectorRule R2;
    public RoundlySelectorRule R3;
    public RoundlySelectorRule R4;
    public RoundlySelectorRule R5;
    public RoundlySelectorRule R6;
    public RoundlySelectorRule R7;
}

[StructLayout(LayoutKind.Sequential, Pack = 4)]
public struct RoundlySelectorRuleBlock32
{
    public RoundlySelectorRuleRow8 B0;
    public RoundlySelectorRuleRow8 B1;
    public RoundlySelectorRuleRow8 B2;
    public RoundlySelectorRuleRow8 B3;

    public unsafe RoundlySelectorRule GetAt(int index)
    {
        if ((uint)index >= RoundlyProtocol.MaxProfileSelectorRules)
        {
            throw new ArgumentOutOfRangeException(nameof(index));
        }
        fixed (RoundlySelectorRuleRow8* ptr = &B0)
        {
            return ((RoundlySelectorRule*)ptr)[index];
        }
    }

    public unsafe void SetAt(int index, in RoundlySelectorRule value)
    {
        if ((uint)index >= RoundlyProtocol.MaxProfileSelectorRules)
        {
            throw new ArgumentOutOfRangeException(nameof(index));
        }
        fixed (RoundlySelectorRuleRow8* ptr = &B0)
        {
            ((RoundlySelectorRule*)ptr)[index] = value;
        }
    }
}

[StructLayout(LayoutKind.Sequential, Pack = 4)]
public unsafe struct RoundlySelectorProfile
{
    public uint ProtocolVersion;
    public uint MinBuild;
    public uint MaxBuild;
    public uint Flags;
    public uint CriticalRoleMask;
    public uint MaxDiagConnection;
    public uint RuleCount;
    public fixed byte ProfileId[32];
    public fixed byte DisplayName[64];
    public RoundlySelectorRuleBlock32 Rules;
}

[StructLayout(LayoutKind.Sequential, Pack = 4)]
public unsafe struct RoundlyRoleHealthPayload
{
    public uint ProtocolVersion;
    public uint FoundRoleMask;
    public uint CriticalRoleMask;
    public uint TotalNodesSeen;
    public uint ObservationOnly;
    public uint StylingAllowed;
    public fixed byte ProfileId[32];
}

[StructLayout(LayoutKind.Sequential, Pack = 4)]
public struct RoundlySurfaceRequestPayload
{
    public uint TargetPid;
    public uint MonitorKey;
    public uint WidthPx;
    public uint HeightPx;
}

[StructLayout(LayoutKind.Sequential, Pack = 4)]
public struct RoundlyMonitorQueryPayload
{
    public uint Version;
    public uint SizeBytes;
    public uint MonitorKey;
}

[StructLayout(LayoutKind.Sequential, Pack = 4)]
public struct RoundlyWallpaperAnalysisPayload
{
    public uint Version;
    public uint SizeBytes;
    public uint MonitorKey;
    public uint Flags;
    public ulong WorkerEpoch;
    public ulong Generation;
    public uint ColorSource;
    public uint Edge;
    public float DominantL;
    public float DominantA;
    public float DominantB;
    public float Confidence;
    public float StripLumaP10;
    public float StripLumaP50;
    public float StripLumaP90;
    public float StartupGpuMs;
}

[StructLayout(LayoutKind.Sequential, Pack = 4)]
public struct RoundlyMonitorAppearancePayload
{
    public uint Version;
    public uint SizeBytes;
    public ulong DaemonEpoch;
    public ulong Serial;
    public uint ConfigRevision;
    public uint ActiveState;
    public uint EffectiveTier;
    public uint Flags;
    public uint FallbackReason;
    public uint Phase;
    public RoundlyWallpaperAnalysisPayload Analysis;
    public GlassMaterialParams Material;
    public float TintR;
    public float TintG;
    public float TintB;
    public float TintOpacity;
    public float LuminosityOpacity;
    public float NoiseOpacity;
    public float StrokeR;
    public float StrokeG;
    public float StrokeB;
    public float StrokeOpacity;
    public float MinBackgroundY;
    public float MaxBackgroundY;
}

[StructLayout(LayoutKind.Sequential, Pack = 4)]
public struct RoundlyWallpaperAnalysisChangedPayload
{
    public uint Version;
    public uint SizeBytes;
    public uint MonitorKey;
    public uint ChangeFlags;
    public ulong WorkerEpoch;
    public ulong Generation;
}

[StructLayout(LayoutKind.Sequential, Pack = 4)]
public struct RoundlyMotionCapsPayload
{
    public uint Version;
    public uint Flags;
}

[StructLayout(LayoutKind.Sequential, Pack = 4)]
public struct RoundlyMotionPlanHeader
{
    public uint MonitorKey;
    public uint Epoch;
    public uint Generation;
    public uint DurationMs;
    public uint Count;
    public uint Flags;
    public ulong TransitionId;
    public ulong StartQpc;
}

[StructLayout(LayoutKind.Sequential, Pack = 4)]
public struct RoundlyMotionPlanRecord
{
    public ulong Token;
    public uint Role;
    public uint Action;
    public RoundlyShapeRect From;
    public RoundlyShapeRect To;
}

[StructLayout(LayoutKind.Sequential, Pack = 4)]
public struct RoundlyMotionPointerPayload
{
    public uint MonitorKey;
    public uint Epoch;
    public uint Generation;
    public uint Phase;
    public float XPx;
    public float YPx;
    public ulong Qpc;
}

[StructLayout(LayoutKind.Sequential, Pack = 4)]
public struct RoundlySurfaceStatePayload
{
    public uint MonitorKey;
    public uint Epoch;
    public uint Generation;
    public uint State;
    public ulong TransitionId;
}

public sealed record StructSizeCheckItem(string Name, int ExpectedBytes, int MarshalSize, int UnsafeSize)
{
    public bool Passed => MarshalSize == ExpectedBytes && UnsafeSize == ExpectedBytes;
}

public sealed record StructVerificationReport(bool AllPassed, IReadOnlyList<StructSizeCheckItem> Items)
{
    public string FormatSummary()
    {
        var sb = new StringBuilder();
        foreach (var item in Items)
        {
            sb.Append(item.Passed ? "[OK]   " : "[FAIL] ");
            sb.Append(item.Name);
            sb.Append(": expected=");
            sb.Append(item.ExpectedBytes);
            sb.Append(" B, Marshal.SizeOf=");
            sb.Append(item.MarshalSize);
            sb.Append(" B, sizeof=");
            sb.Append(item.UnsafeSize);
            sb.AppendLine(" B");
        }
        return sb.ToString();
    }
}

public static class AppearancePayloadValidator
{
    public const uint AnalysisAllFlags = 0xFFu;
    // Bits 0..10 plus v1.2 glass-optics luma flags (1<<11..1<<13).
    public const uint AppearanceAllFlags = 0x3FFFu;

    public static bool IsValidMaterialParams(in GlassMaterialParams m)
    {
        if (m.Material > (uint)MaterialKind.Aero7 ||
            m.PreferredTier > (uint)RenderTier.T3_LiveExact ||
            m.AeroReflections > 1u)
        {
            return false;
        }
        return float.IsFinite(m.Refraction) && float.IsFinite(m.EdgeWidth) && float.IsFinite(m.Dispersion) &&
               float.IsFinite(m.Blur) && float.IsFinite(m.Saturation) && float.IsFinite(m.SmoothK) &&
               float.IsFinite(m.TintR) && float.IsFinite(m.TintG) && float.IsFinite(m.TintB) &&
               float.IsFinite(m.TintOpacity) && float.IsFinite(m.RimDarkening) &&
               float.IsFinite(m.SpecularIntensity) && float.IsFinite(m.SpecularSharpness) &&
               float.IsFinite(m.Fresnel) && float.IsFinite(m.LightDirX) && float.IsFinite(m.LightDirY);
    }

    public static bool IsValidWallpaperAnalysisPayload(in RoundlyWallpaperAnalysisPayload p)
    {
        if (p.Version != RoundlyProtocol.AppearancePayloadVersion ||
            p.SizeBytes != (uint)Unsafe.SizeOf<RoundlyWallpaperAnalysisPayload>() ||
            (p.Flags & ~AnalysisAllFlags) != 0u ||
            p.ColorSource > (uint)WallpaperColorSource.NeutralFallback ||
            p.Edge > (uint)TaskbarEdge.Bottom)
        {
            return false;
        }
        if (!float.IsFinite(p.DominantL) || !float.IsFinite(p.DominantA) || !float.IsFinite(p.DominantB) ||
            !float.IsFinite(p.Confidence) || !float.IsFinite(p.StripLumaP10) || !float.IsFinite(p.StripLumaP50) ||
            !float.IsFinite(p.StripLumaP90) || !float.IsFinite(p.StartupGpuMs))
        {
            return false;
        }
        if (p.Confidence < 0.0f || p.Confidence > 1.0f ||
            p.StripLumaP10 < 0.0f || p.StripLumaP90 > 1.0f ||
            p.StripLumaP10 > p.StripLumaP50 || p.StripLumaP50 > p.StripLumaP90)
        {
            return false;
        }
        return true;
    }

    public static bool IsValidMonitorAppearancePayload(in RoundlyMonitorAppearancePayload p)
    {
        RoundlyWallpaperAnalysisPayload analysis = p.Analysis;
        GlassMaterialParams material = p.Material;
        if (p.Version != RoundlyProtocol.AppearancePayloadVersion ||
            p.SizeBytes != (uint)Unsafe.SizeOf<RoundlyMonitorAppearancePayload>() ||
            (p.Flags & ~AppearanceAllFlags) != 0u ||
            p.ActiveState > (uint)DynamicStateId.FullscreenApp ||
            p.EffectiveTier > (uint)RenderTier.T3_LiveExact ||
            p.FallbackReason > (uint)AppearanceFallbackReason.AnalysisUnavailable ||
            p.Phase > (uint)AppearancePhase.Applied ||
            !IsValidWallpaperAnalysisPayload(in analysis) ||
            !IsValidMaterialParams(in material))
        {
            return false;
        }
        if (!float.IsFinite(p.TintR) || !float.IsFinite(p.TintG) || !float.IsFinite(p.TintB) ||
            !float.IsFinite(p.TintOpacity) || !float.IsFinite(p.LuminosityOpacity) || !float.IsFinite(p.NoiseOpacity) ||
            !float.IsFinite(p.StrokeR) || !float.IsFinite(p.StrokeG) || !float.IsFinite(p.StrokeB) ||
            !float.IsFinite(p.StrokeOpacity) || !float.IsFinite(p.MinBackgroundY) || !float.IsFinite(p.MaxBackgroundY))
        {
            return false;
        }
        if (p.TintR < 0.0f || p.TintR > 1.0f || p.TintG < 0.0f || p.TintG > 1.0f ||
            p.TintB < 0.0f || p.TintB > 1.0f || p.TintOpacity < 0.0f || p.TintOpacity > 1.0f ||
            p.LuminosityOpacity < 0.0f || p.LuminosityOpacity > 1.0f ||
            p.NoiseOpacity < 0.0f || p.NoiseOpacity > 1.0f ||
            p.StrokeR < 0.0f || p.StrokeR > 1.0f || p.StrokeG < 0.0f || p.StrokeG > 1.0f ||
            p.StrokeB < 0.0f || p.StrokeB > 1.0f || p.StrokeOpacity < 0.0f || p.StrokeOpacity > 1.0f ||
            p.MinBackgroundY < 0.0f || p.MaxBackgroundY > 1.0f)
        {
            return false;
        }
        return p.MinBackgroundY <= p.MaxBackgroundY;
    }
}

public static class NativeStructs
{
    public static unsafe StructVerificationReport VerifyStructSizes(bool throwOnMismatch = true)
    {
        var items = new List<StructSizeCheckItem>(19)
        {
            Check<GlassMaterialParams>(nameof(GlassMaterialParams), 76, sizeof(GlassMaterialParams)),
            Check<ElementStyleParams>(nameof(ElementStyleParams), 24, sizeof(ElementStyleParams)),
            Check<LayoutGeometryParams>(nameof(LayoutGeometryParams), 144, sizeof(LayoutGeometryParams)),
            Check<StateRuleOverride>(nameof(StateRuleOverride), 224, sizeof(StateRuleOverride)),
            Check<RoundlyConfigSnapshot>(nameof(RoundlyConfigSnapshot), 1804, sizeof(RoundlyConfigSnapshot)),
            Check<RoundlyShapeRect>(nameof(RoundlyShapeRect), 32, sizeof(RoundlyShapeRect)),
            Check<RoundlyLayoutFrame>(nameof(RoundlyLayoutFrame), 2084, sizeof(RoundlyLayoutFrame)),
            Check<RoundlyStatusSnapshot>(nameof(RoundlyStatusSnapshot), 144, sizeof(RoundlyStatusSnapshot)),
            Check<RoundlyIpcHeader>(nameof(RoundlyIpcHeader), 16, sizeof(RoundlyIpcHeader)),
            Check<RoundlySurfaceTransferPayload>(nameof(RoundlySurfaceTransferPayload), 24, sizeof(RoundlySurfaceTransferPayload)),
            Check<RoundlyTapHelloPayload>(nameof(RoundlyTapHelloPayload), 40, sizeof(RoundlyTapHelloPayload)),
            Check<RoundlySelectorRule>(nameof(RoundlySelectorRule), 360, sizeof(RoundlySelectorRule)),
            Check<RoundlySelectorProfile>(nameof(RoundlySelectorProfile), 11644, sizeof(RoundlySelectorProfile)),
            Check<RoundlyRoleHealthPayload>(nameof(RoundlyRoleHealthPayload), 56, sizeof(RoundlyRoleHealthPayload)),
            Check<RoundlySurfaceRequestPayload>(nameof(RoundlySurfaceRequestPayload), 16, sizeof(RoundlySurfaceRequestPayload)),
            Check<RoundlyMonitorQueryPayload>(nameof(RoundlyMonitorQueryPayload), 12, sizeof(RoundlyMonitorQueryPayload)),
            Check<RoundlyWallpaperAnalysisPayload>(nameof(RoundlyWallpaperAnalysisPayload), 72, sizeof(RoundlyWallpaperAnalysisPayload)),
            Check<RoundlyMonitorAppearancePayload>(nameof(RoundlyMonitorAppearancePayload), 244, sizeof(RoundlyMonitorAppearancePayload)),
            Check<RoundlyWallpaperAnalysisChangedPayload>(nameof(RoundlyWallpaperAnalysisChangedPayload), 32, sizeof(RoundlyWallpaperAnalysisChangedPayload)),
        };

        bool allPassed = true;
        foreach (var item in items)
        {
            if (!item.Passed)
            {
                allPassed = false;
                break;
            }
        }

        var report = new StructVerificationReport(allPassed, items);
        if (!allPassed && throwOnMismatch)
        {
            throw new InvalidOperationException($"Native struct ABI size verification failed:\n{report.FormatSummary()}");
        }
        return report;
    }

    public static unsafe StructVerificationReport VerifyMotionStructSizes(bool throwOnMismatch = false)
    {
        var items = new List<StructSizeCheckItem>(5)
        {
            Check<RoundlyMotionCapsPayload>(nameof(RoundlyMotionCapsPayload), 8, sizeof(RoundlyMotionCapsPayload)),
            Check<RoundlyMotionPlanHeader>(nameof(RoundlyMotionPlanHeader), 40, sizeof(RoundlyMotionPlanHeader)),
            Check<RoundlyMotionPlanRecord>(nameof(RoundlyMotionPlanRecord), 80, sizeof(RoundlyMotionPlanRecord)),
            Check<RoundlyMotionPointerPayload>(nameof(RoundlyMotionPointerPayload), 32, sizeof(RoundlyMotionPointerPayload)),
            Check<RoundlySurfaceStatePayload>(nameof(RoundlySurfaceStatePayload), 24, sizeof(RoundlySurfaceStatePayload)),
        };

        bool allPassed = true;
        foreach (var item in items)
        {
            if (!item.Passed)
            {
                allPassed = false;
                break;
            }
        }

        var report = new StructVerificationReport(allPassed, items);
        if (!allPassed && throwOnMismatch)
        {
            throw new InvalidOperationException($"Motion wire struct verification failed:\n{report.FormatSummary()}");
        }
        return report;
    }

    private static StructSizeCheckItem Check<T>(string name, int expected, int unsafeSize) where T : unmanaged
    {
        int marshalSize = Marshal.SizeOf<T>();
        return new StructSizeCheckItem(name, expected, marshalSize, unsafeSize);
    }

    public static byte[] ToBytes<T>(in T value) where T : unmanaged
    {
        int size = Unsafe.SizeOf<T>();
        var buffer = new byte[size];
        MemoryMarshal.Write(buffer, in value);
        return buffer;
    }

    public static T FromBytes<T>(ReadOnlySpan<byte> bytes) where T : unmanaged
    {
        int size = Unsafe.SizeOf<T>();
        if (bytes.Length < size)
        {
            throw new ArgumentException($"Buffer too small for {typeof(T).Name}: {bytes.Length} < {size}");
        }
        return MemoryMarshal.Read<T>(bytes);
    }
}
