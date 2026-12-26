using System.Reflection;
using System.Runtime.InteropServices;
using Microsoft.UI.Xaml.Controls;
using Roundly.Settings.Services;
using WinRT;

namespace Roundly.Settings.Interop;

internal static partial class RoundlyRenderNative
{
    internal const string DllName = "roundly_render_core.dll";

    [LibraryImport(DllName)]
    [UnmanagedCallConv(CallConvs = [typeof(System.Runtime.CompilerServices.CallConvStdcall)])]
    internal static partial nint RoundlyPreview_Create(uint widthPx, uint heightPx);

    [LibraryImport(DllName)]
    [UnmanagedCallConv(CallConvs = [typeof(System.Runtime.CompilerServices.CallConvStdcall)])]
    internal static partial int RoundlyPreview_BindSwapChainPanel(nint handle, nint swapChainPanelAbi);

    [LibraryImport(DllName)]
    [UnmanagedCallConv(CallConvs = [typeof(System.Runtime.CompilerServices.CallConvStdcall)])]
    internal static unsafe partial int RoundlyPreview_UpdateConfig(nint handle, RoundlyConfigSnapshot* cfg);

    [LibraryImport(DllName)]
    [UnmanagedCallConv(CallConvs = [typeof(System.Runtime.CompilerServices.CallConvStdcall)])]
    internal static partial int RoundlyPreview_UpdateCursor(nint handle, float x, float y);

    [LibraryImport(DllName)]
    [UnmanagedCallConv(CallConvs = [typeof(System.Runtime.CompilerServices.CallConvStdcall)])]
    internal static partial int RoundlyPreview_Resize(nint handle, uint widthPx, uint heightPx);

    [LibraryImport(DllName)]
    [UnmanagedCallConv(CallConvs = [typeof(System.Runtime.CompilerServices.CallConvStdcall)])]
    internal static partial int RoundlyPreview_SetScale(nint handle, float scaleX, float scaleY);

    [LibraryImport(DllName)]
    [UnmanagedCallConv(CallConvs = [typeof(System.Runtime.CompilerServices.CallConvStdcall)])]
    internal static partial int RoundlyPreview_SetEdge(nint handle, uint edge);

    [LibraryImport(DllName)]
    [UnmanagedCallConv(CallConvs = [typeof(System.Runtime.CompilerServices.CallConvStdcall)])]
    internal static partial int RoundlyPreview_RenderFrame(nint handle, out float outGpuMs);

    [LibraryImport(DllName)]
    [UnmanagedCallConv(CallConvs = [typeof(System.Runtime.CompilerServices.CallConvStdcall)])]
    internal static partial void RoundlyPreview_Destroy(nint handle);

    [LibraryImport(DllName)]
    [UnmanagedCallConv(CallConvs = [typeof(System.Runtime.CompilerServices.CallConvStdcall)])]
    internal static partial int RoundlyWallpaper_ComputeCropRect(
        int positionEnum,
        int imgW,
        int imgH,
        int monW,
        int monH,
        out float outU0,
        out float outV0,
        out float outU1,
        out float outV1);
}

public enum PreviewPointerPhase : uint
{
    None = 0,
    Move = 1,
    Down = 2,
    Up = 3,
    Leave = 4,
    Cancel = 5,
    CaptureLost = 6
}

[StructLayout(LayoutKind.Sequential)]
public struct RoundlyMaterialSwatchRequest
{
    public uint MaterialId;    // 0=LiquidGlass, 6=Acrylic, 7=Blur, 8=Mica, 9=MicaAlt, 10=Solid
    public uint Variant;       // Frost 0..100 for LiquidGlass (default 28), 0 otherwise
    public uint AdaptiveColor; // 0 or 1
    public uint SystemLight;   // 0 = dark, 1 = light
}

public sealed class RenderPreviewBridge : IDisposable
{
    private static readonly object ResolverLock = new();
    private static bool _resolverRegistered;
    private static nint _cachedModuleHandle;
    private static string _resolvedDllPath = string.Empty;
    private static nint _fnSetMonitor;
    private static nint _fnSetDpi;
    private static nint _fnSetAppearance;
    private static nint _fnReloadBackdrop;
    private static nint _fnSetBackdropParams;
    private static nint _fnUpdatePointer;
    private static nint _fnTickMotion;
    private static nint _fnRenderMaterialSwatches;

    private nint _previewHandle;
    private bool _isBound;
    private bool _disposed;

    public bool IsNativeLoaded { get; private set; }
    public bool IsBound => _isBound && _previewHandle != nint.Zero;
    public float LastGpuMs { get; private set; }
    public string StatusMessage { get; private set; } = StringsService.Get("Preview_WaitingInit");
    public string ResolvedDllPath => _resolvedDllPath;

    public static bool EnsureNativeLibraryLoaded(out string diagnostic)
    {
        lock (ResolverLock)
        {
            if (!_resolverRegistered)
            {
                NativeLibrary.SetDllImportResolver(typeof(RenderPreviewBridge).Assembly, ResolveRenderCoreDll);
                _resolverRegistered = true;
            }

            if (_cachedModuleHandle != nint.Zero)
            {
                diagnostic = StringsService.Format("Preview_LoadedPathFormat", _resolvedDllPath);
                return true;
            }

            foreach (string candidate in GetCandidateDllPaths())
            {
                if (File.Exists(candidate) && NativeLibrary.TryLoad(candidate, out nint handle))
                {
                    CacheModuleExports(handle, candidate);
                    diagnostic = StringsService.Format("Preview_LoadedPathFormat", candidate);
                    return true;
                }
            }

            if (NativeLibrary.TryLoad(RoundlyRenderNative.DllName, typeof(RenderPreviewBridge).Assembly, DllImportSearchPath.SafeDirectories, out nint defaultHandle))
            {
                CacheModuleExports(defaultHandle, RoundlyRenderNative.DllName);
                diagnostic = StringsService.Format("Preview_LoadedNameFormat", RoundlyRenderNative.DllName);
                return true;
            }

            diagnostic = StringsService.Get("Preview_FallbackNotFound");
            return false;
        }
    }

    private static void CacheModuleExports(nint handle, string path)
    {
        _cachedModuleHandle = handle;
        _resolvedDllPath = path;
        NativeLibrary.TryGetExport(handle, "RoundlyPreview_SetMonitor", out _fnSetMonitor);
        NativeLibrary.TryGetExport(handle, "RoundlyPreview_SetDpi", out _fnSetDpi);
        NativeLibrary.TryGetExport(handle, "RoundlyPreview_SetAppearance", out _fnSetAppearance);
        NativeLibrary.TryGetExport(handle, "RoundlyPreview_ReloadBackdrop", out _fnReloadBackdrop);
        NativeLibrary.TryGetExport(handle, "RoundlyPreview_SetBackdropParams", out _fnSetBackdropParams);
        NativeLibrary.TryGetExport(handle, "RoundlyPreview_UpdatePointer", out _fnUpdatePointer);
        NativeLibrary.TryGetExport(handle, "RoundlyPreview_TickMotion", out _fnTickMotion);
        NativeLibrary.TryGetExport(handle, "RoundlyPreview_RenderMaterialSwatches", out _fnRenderMaterialSwatches);
    }

    public static bool SupportsMaterialSwatchesApi => _fnRenderMaterialSwatches != nint.Zero;

    public bool SupportsMonitorAppearanceApi =>
        _fnSetMonitor != nint.Zero &&
        _fnSetDpi != nint.Zero &&
        _fnSetAppearance != nint.Zero &&
        _fnReloadBackdrop != nint.Zero;

    public bool SupportsCombinedBackdropParamsApi => _fnSetBackdropParams != nint.Zero;
    public bool SupportsPointerMotionApi => _fnUpdatePointer != nint.Zero && _fnTickMotion != nint.Zero;

    private static nint ResolveRenderCoreDll(string libraryName, Assembly assembly, DllImportSearchPath? searchPath)
    {
        if (!string.Equals(libraryName, RoundlyRenderNative.DllName, StringComparison.OrdinalIgnoreCase))
        {
            return nint.Zero;
        }
        return _cachedModuleHandle;
    }

    private static IEnumerable<string> GetCandidateDllPaths()
    {
        string baseDir = AppContext.BaseDirectory;
        yield return Path.Combine(baseDir, RoundlyRenderNative.DllName);

        string archPreset = RuntimeInformation.ProcessArchitecture == Architecture.Arm64
            ? "arm64-release"
            : "x64-release";

        // Dev-mode search upwards for build\<arch>-release\bin\roundly_render_core.dll
        DirectoryInfo? dir = new DirectoryInfo(baseDir);
        for (int depth = 0; depth < 6 && dir != null; depth++)
        {
            yield return Path.Combine(dir.FullName, "build", archPreset, "bin", RoundlyRenderNative.DllName);
            yield return Path.Combine(dir.FullName, "build", archPreset, "src", "render", RoundlyRenderNative.DllName);
            dir = dir.Parent;
        }
    }

    public bool InitializeAndBind(SwapChainPanel panel, uint widthPx, uint heightPx)
    {
        ObjectDisposedException.ThrowIf(_disposed, this);
        DestroyHandle();

        if (!EnsureNativeLibraryLoaded(out string diag))
        {
            IsNativeLoaded = false;
            StatusMessage = diag;
            return false;
        }

        IsNativeLoaded = true;
        uint safeW = Math.Max(64u, widthPx);
        uint safeH = Math.Max(48u, heightPx);

        try
        {
            _previewHandle = RoundlyRenderNative.RoundlyPreview_Create(safeW, safeH);
            if (_previewHandle == nint.Zero)
            {
                StatusMessage = StringsService.Get("Preview_CreateNullFallback");
                return false;
            }

            nint abiPtr = MarshalInspectable<SwapChainPanel>.FromManaged(panel);
            if (abiPtr == nint.Zero)
            {
                DestroyHandle();
                StatusMessage = StringsService.Get("Preview_NoSwapChainPtr");
                return false;
            }

            try
            {
                int hr = RoundlyRenderNative.RoundlyPreview_BindSwapChainPanel(_previewHandle, abiPtr);
                if (hr < 0)
                {
                    DestroyHandle();
                    StatusMessage = StringsService.Format("Preview_BindHresultFormat", hr);
                    return false;
                }
            }
            finally
            {
                Marshal.Release(abiPtr);
            }

            _isBound = true;
            StatusMessage = StringsService.Get("Preview_HardwareActive");
            return true;
        }
        catch (Exception ex) when (ex is DllNotFoundException or EntryPointNotFoundException or BadImageFormatException or COMException)
        {
            DestroyHandle();
            IsNativeLoaded = false;
            StatusMessage = StringsService.Format("Preview_XamlFallbackFormat", ex.Message);
            return false;
        }
    }

    public unsafe bool UpdateConfig(in RoundlyConfigSnapshot config)
    {
        if (!IsBound)
        {
            return false;
        }

        try
        {
            RoundlyConfigSnapshot copy = config;
            int hr = RoundlyRenderNative.RoundlyPreview_UpdateConfig(_previewHandle, &copy);
            return hr >= 0;
        }
        catch
        {
            return false;
        }
    }

    public bool UpdateCursor(float x, float y)
    {
        if (!IsBound)
        {
            return false;
        }

        try
        {
            return RoundlyRenderNative.RoundlyPreview_UpdateCursor(_previewHandle, x, y) >= 0;
        }
        catch
        {
            return false;
        }
    }

    public unsafe bool UpdatePointer(PreviewPointerPhase phase, float x, float y)
    {
        if (!IsBound)
        {
            return false;
        }

        if (!SupportsPointerMotionApi)
        {
            // Old DLL: preserve cursor tracking only. Never synthesize a press from coordinates.
            return UpdateCursor(phase == PreviewPointerPhase.Leave ? -1000f : x,
                phase == PreviewPointerPhase.Leave ? -1000f : y);
        }

        try
        {
            nint fn = _fnUpdatePointer;
            var cb = (delegate* unmanaged[Stdcall]<nint, uint, float, float, int>)fn;
            return cb(_previewHandle, (uint)phase, x, y) >= 0;
        }
        catch
        {
            return false;
        }
    }

    public unsafe bool TickMotion(out bool needsNextFrame)
    {
        needsNextFrame = false;
        nint fn = _fnTickMotion;
        if (!IsBound || !SupportsPointerMotionApi || fn == nint.Zero)
        {
            return false;
        }

        try
        {
            var cb = (delegate* unmanaged[Stdcall]<nint, uint*, int>)fn;
            uint needs = 0u;
            int hr = cb(_previewHandle, &needs);
            needsNextFrame = needs != 0u;
            return hr >= 0;
        }
        catch
        {
            return false;
        }
    }

    public bool Resize(uint widthPx, uint heightPx)
    {
        if (!IsBound)
        {
            return false;
        }

        try
        {
            uint safeW = Math.Max(64u, widthPx);
            uint safeH = Math.Max(48u, heightPx);
            return RoundlyRenderNative.RoundlyPreview_Resize(_previewHandle, safeW, safeH) >= 0;
        }
        catch
        {
            return false;
        }
    }

    public bool SetScale(float scaleX, float scaleY)
    {
        if (!IsBound || scaleX <= 0f || scaleY <= 0f)
        {
            return false;
        }

        try
        {
            return RoundlyRenderNative.RoundlyPreview_SetScale(_previewHandle, scaleX, scaleY) >= 0;
        }
        catch
        {
            return false;
        }
    }

    public bool SetEdge(uint edge)
    {
        if (!IsBound)
        {
            return false;
        }

        try
        {
            return RoundlyRenderNative.RoundlyPreview_SetEdge(_previewHandle, edge) >= 0;
        }
        catch (EntryPointNotFoundException)
        {
            return false;
        }
        catch
        {
            return false;
        }
    }

    public unsafe bool SetMonitor(uint monitorKey)
    {
        nint fn = _fnSetMonitor;
        if (!IsBound || fn == nint.Zero)
        {
            return false;
        }

        try
        {
            var cb = (delegate* unmanaged[Stdcall]<nint, uint, int>)fn;
            return cb(_previewHandle, monitorKey) >= 0;
        }
        catch
        {
            return false;
        }
    }

    public unsafe bool SetDpi(uint dpi)
    {
        nint fn = _fnSetDpi;
        if (!IsBound || fn == nint.Zero || dpi == 0)
        {
            return false;
        }

        try
        {
            var cb = (delegate* unmanaged[Stdcall]<nint, uint, int>)fn;
            return cb(_previewHandle, dpi) >= 0;
        }
        catch
        {
            return false;
        }
    }

    public unsafe bool SetBackdropParams(uint monitorKey, uint edge)
    {
        nint fn = _fnSetBackdropParams;
        if (!IsBound || fn == nint.Zero)
        {
            return false;
        }

        try
        {
            var cb = (delegate* unmanaged[Stdcall]<nint, uint, uint, int>)fn;
            return cb(_previewHandle, monitorKey, edge) >= 0;
        }
        catch
        {
            return false;
        }
    }

    public unsafe bool SetAppearance(in RoundlyMonitorAppearancePayload appearance)
    {
        nint fn = _fnSetAppearance;
        if (!IsBound || fn == nint.Zero)
        {
            return false;
        }

        try
        {
            RoundlyMonitorAppearancePayload copy = appearance;
            var cb = (delegate* unmanaged[Stdcall]<nint, RoundlyMonitorAppearancePayload*, int>)fn;
            return cb(_previewHandle, &copy) >= 0;
        }
        catch
        {
            return false;
        }
    }

    public unsafe bool ReloadBackdrop(out bool newlyReady)
    {
        newlyReady = false;
        nint fn = _fnReloadBackdrop;
        if (!IsBound || fn == nint.Zero)
        {
            return false;
        }

        try
        {
            var cb = (delegate* unmanaged[Stdcall]<nint, int>)fn;
            int hr = cb(_previewHandle);
            if (hr < 0)
            {
                return false;
            }
            newlyReady = hr == 0;
            return true;
        }
        catch
        {
            return false;
        }
    }

    public bool ReloadBackdrop() => ReloadBackdrop(out _);

    public bool RenderFrame(out float gpuMs)
    {
        gpuMs = 0f;
        if (!IsBound)
        {
            return false;
        }

        try
        {
            int hr = RoundlyRenderNative.RoundlyPreview_RenderFrame(_previewHandle, out gpuMs);
            if (hr >= 0)
            {
                LastGpuMs = gpuMs;
                return true;
            }
            return false;
        }
        catch
        {
            return false;
        }
    }

    public static unsafe bool TryRenderMaterialSwatches(
        uint monitorKey,
        uint edge,
        uint dpi,
        int widthPx,
        int heightPx,
        ReadOnlySpan<RoundlyMaterialSwatchRequest> requests,
        out byte[][] swatches)
    {
        swatches = [];
        if (requests.IsEmpty || widthPx <= 0 || heightPx <= 0)
        {
            return false;
        }

        if (!EnsureNativeLibraryLoaded(out _))
        {
            return false;
        }

        nint fn = _fnRenderMaterialSwatches;
        if (fn == nint.Zero)
        {
            return false;
        }

        long perSwatchBytes = (long)widthPx * heightPx * 4L;
        long totalBytes = perSwatchBytes * requests.Length;
        if (perSwatchBytes <= 0 || totalBytes <= 0 || totalBytes > uint.MaxValue)
        {
            return false;
        }

        try
        {
            byte[] flatBuffer = new byte[totalBytes];
            fixed (RoundlyMaterialSwatchRequest* pReq = requests)
            fixed (byte* pOut = flatBuffer)
            {
                var cb = (delegate* unmanaged[Stdcall]<uint, uint, uint, uint, uint, RoundlyMaterialSwatchRequest*, uint, byte*, uint, int>)fn;
                int hr = cb(
                    monitorKey,
                    edge,
                    dpi,
                    (uint)widthPx,
                    (uint)heightPx,
                    pReq,
                    (uint)requests.Length,
                    pOut,
                    (uint)totalBytes);
                if (hr < 0)
                {
                    return false;
                }
            }

            int strideBytes = (int)perSwatchBytes;
            byte[][] result = new byte[requests.Length][];
            for (int i = 0; i < requests.Length; i++)
            {
                byte[] slice = new byte[strideBytes];
                Buffer.BlockCopy(flatBuffer, i * strideBytes, slice, 0, strideBytes);
                result[i] = slice;
            }
            swatches = result;
            return true;
        }
        catch
        {
            swatches = [];
            return false;
        }
    }

    public static bool TryComputeWallpaperCropRect(
        int positionEnum,
        int imgW,
        int imgH,
        int monW,
        int monH,
        out float u0,
        out float v0,
        out float u1,
        out float v1)
    {
        u0 = 0f;
        v0 = 0f;
        u1 = 1f;
        v1 = 1f;

        if (!EnsureNativeLibraryLoaded(out _))
        {
            return false;
        }

        try
        {
            return RoundlyRenderNative.RoundlyWallpaper_ComputeCropRect(
                positionEnum, imgW, imgH, monW, monH, out u0, out v0, out u1, out v1) >= 0;
        }
        catch
        {
            return false;
        }
    }

    private void DestroyHandle()
    {
        _isBound = false;
        if (_previewHandle != nint.Zero)
        {
            nint h = _previewHandle;
            _previewHandle = nint.Zero;
            try
            {
                RoundlyRenderNative.RoundlyPreview_Destroy(h);
            }
            catch
            {
                // Ignore cleanup exceptions on shutdown
            }
        }
    }

    public void Dispose()
    {
        if (_disposed)
        {
            return;
        }
        _disposed = true;
        DestroyHandle();
    }
}
