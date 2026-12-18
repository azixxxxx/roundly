using System.Diagnostics;
using System.Runtime.InteropServices;
using Roundly.Settings.Interop;
using Roundly.Settings.Models;

namespace Roundly.Settings.Services;

public sealed class AppStateService : IDisposable
{
    public static AppStateService Current { get; } = new();

    private readonly object _sync = new();
    private RoundlyConfigSnapshot _config;
    private RoundlyStatusSnapshot _status;
    private RoundlyMonitorAppearancePayload? _monitorAppearance;
    private CancellationTokenSource? _pushDebounceCts;
    private long _localEditGeneration;
    private uint _lastPushedRevision;
    private ulong _lastAcceptedEpoch;
    private ulong _lastAcceptedSerial;
    private bool _disposed;

    public IpcClient Ipc { get; } = new();

    public bool IsDaemonOnline { get; private set; }
    public string ConnectionBannerText { get; private set; } = StringsService.Get("AppState_Connecting");
    public string LastActionFeedback { get; private set; } = string.Empty;

    public event Action? ConfigChanged;
    public event Action? StatusChanged;
    public event Action? AppearanceChanged;
    public event Action? ConnectionChanged;

    private AppStateService()
    {
        RoundlyConfigSnapshot loaded = LocalConfigCache.TryLoad() ?? PresetCatalog.MakeDefaultConfig();
        if (PresetCodec.GetSchema(loaded.ActivePresetIndex) <= PresetCodec.PresetSchemaV4)
        {
            PresetCatalog.MigrateConfigSnapshot(ref loaded);
        }
        loaded.ProtocolVersion = RoundlyProtocol.ProtocolVersion;
        _config = loaded;
        _lastPushedRevision = loaded.Revision;
    }

    public RoundlyConfigSnapshot GetConfig()
    {
        lock (_sync)
        {
            return _config;
        }
    }

    public RoundlyStatusSnapshot GetStatus()
    {
        lock (_sync)
        {
            return _status;
        }
    }

    public RoundlyMonitorAppearancePayload? GetMonitorAppearance()
    {
        lock (_sync)
        {
            return _monitorAppearance;
        }
    }

    public bool IsMonitorAppearanceCurrent(out RoundlyMonitorAppearancePayload appearance)
    {
        lock (_sync)
        {
            if (!_monitorAppearance.HasValue)
            {
                appearance = default;
                return false;
            }
            appearance = _monitorAppearance.Value;
            if (_pushDebounceCts != null || _config.Revision > _lastPushedRevision)
            {
                return false;
            }
            return appearance.ConfigRevision >= _config.Revision &&
                   appearance.Material.Material == _config.BaseMaterial.Material;
        }
    }

    public async Task InitializeAsync()
    {
        await RefreshFromDaemonAsync();
        if (!IsDaemonOnline && !Program.NoAutoLaunchDaemon)
        {
            await TryAutoLaunchDaemonAsync();
        }
    }

    private async Task TryAutoLaunchDaemonAsync()
    {
        try
        {
            string daemonExe = Path.Combine(AppContext.BaseDirectory, "roundlyd.exe");
            if (!File.Exists(daemonExe))
            {
                return;
            }

            Process.Start(new ProcessStartInfo
            {
                FileName = daemonExe,
                WorkingDirectory = AppContext.BaseDirectory,
                UseShellExecute = false
            });

            for (int i = 0; i < 16; i++)
            {
                await Task.Delay(150);
                IpcResult ping = await Ipc.PingAsync();
                if (ping.Success)
                {
                    await RefreshFromDaemonAsync();
                    return;
                }
            }
        }
        catch
        {
            // Stay responsive in offline mode if roundlyd.exe cannot be started
        }
    }

    public async Task RefreshFromDaemonAsync()
    {
        long startGen = Interlocked.Read(ref _localEditGeneration);
        var cfgRes = await Ipc.GetConfigAsync();
        if (cfgRes.Success)
        {
            var remoteConfig = cfgRes.Value;
            if (PresetCodec.GetSchema(remoteConfig.ActivePresetIndex) <= PresetCodec.PresetSchemaV4)
            {
                PresetCatalog.MigrateConfigSnapshot(ref remoteConfig);
            }

            bool accepted = false;
            lock (_sync)
            {
                if (Interlocked.Read(ref _localEditGeneration) == startGen && _pushDebounceCts == null)
                {
                    _config = remoteConfig;
                    _lastPushedRevision = remoteConfig.Revision;
                    accepted = true;
                }
            }
            if (accepted)
            {
                LocalConfigCache.TrySave(in remoteConfig);
                UpdateConnectionState(true, StringsService.Get("AppState_Connected"));
                ConfigChanged?.Invoke();
            }
        }
        else if (cfgRes.IsOffline)
        {
            UpdateConnectionState(false, StringsService.Get("AppState_Offline"));
        }
        else
        {
            UpdateConnectionState(Ipc.IsConnected, cfgRes.Message);
        }

        await RefreshStatusAsync();
        await RefreshMonitorAppearanceAsync();
    }

    public async Task<IpcResult<RoundlyStatusSnapshot>> RefreshStatusAsync()
    {
        var res = await Ipc.GetStatusAsync();
        if (res.Success)
        {
            lock (_sync)
            {
                _status = res.Value;
            }
            UpdateConnectionState(true, StringsService.Get("AppState_Connected"));
            StatusChanged?.Invoke();
        }
        else
        {
            UpdateConnectionState(false, res.IsOffline ? StringsService.Get("AppState_Offline") : res.Message);
            StatusChanged?.Invoke();
        }
        return res;
    }

    public async Task<IpcResult<RoundlyMonitorAppearancePayload>> RefreshMonitorAppearanceAsync(uint monitorKey = 0)
    {
        long startGen = Interlocked.Read(ref _localEditGeneration);
        var res = await Ipc.GetMonitorAppearanceAsync(monitorKey);
        if (res.Success)
        {
            RoundlyMonitorAppearancePayload ap = res.Value;
            bool accepted = false;
            lock (_sync)
            {
                bool hasLocalPending = Interlocked.Read(ref _localEditGeneration) != startGen || _pushDebounceCts != null;
                bool olderRevision = ap.ConfigRevision < _lastPushedRevision &&
                                     ap.DaemonEpoch == _lastAcceptedEpoch &&
                                     _lastPushedRevision > 0;
                bool olderSerial = ap.DaemonEpoch == _lastAcceptedEpoch && ap.Serial < _lastAcceptedSerial;

                if (!hasLocalPending && !olderRevision && !olderSerial)
                {
                    _monitorAppearance = ap;
                    _lastAcceptedEpoch = ap.DaemonEpoch;
                    _lastAcceptedSerial = ap.Serial;
                    accepted = true;
                }
            }
            if (accepted)
            {
                AppearanceChanged?.Invoke();
            }
        }
        return res;
    }

    public void UpdateConfig(Func<RoundlyConfigSnapshot, RoundlyConfigSnapshot> mutator, bool debouncePush = true)
    {
        RoundlyConfigSnapshot updated;
        lock (_sync)
        {
            Interlocked.Increment(ref _localEditGeneration);
            updated = mutator(_config);
            updated.ProtocolVersion = RoundlyProtocol.ProtocolVersion;
            updated.Revision++;
            _config = updated;
        }

        LocalConfigCache.TrySave(in updated, syncMainConfig: !IsDaemonOnline);
        ConfigChanged?.Invoke();

        if (debouncePush)
        {
            SchedulePushConfig();
        }
        else
        {
            _ = PushConfigAndRefreshAppearanceAsync();
        }
    }

    public async Task<IpcResult> ApplyMaterialSelectionAsync(MaterialId id, uint variant = PresetCodec.VariantDefault)
    {
        RoundlyConfigSnapshot updated;
        lock (_sync)
        {
            Interlocked.Increment(ref _localEditGeneration);
            updated = ApplyMaterialSelection(in _config, id, variant);
            _config = updated;
        }

        LocalConfigCache.TrySave(in updated, syncMainConfig: !IsDaemonOnline);
        ConfigChanged?.Invoke();

        string matName = PresetCatalog.GetMaterialDisplayName(id);
        var ipcRes = await PushSnapshotToDaemonAsync(updated);
        if (ipcRes.Success)
        {
            LastActionFeedback = StringsService.Format("AppState_PresetAppliedFormat", matName);
            return new IpcResult(true, false, LastActionFeedback);
        }

        LastActionFeedback = ipcRes.IsOffline
            ? StringsService.Format("AppState_PresetSavedLocalFormat", matName)
            : ipcRes.Message;
        return new IpcResult(false, ipcRes.IsOffline, LastActionFeedback);
    }

    public async Task<IpcResult> ApplyLayoutSelectionAsync(LayoutMode mode)
    {
        RoundlyConfigSnapshot updated;
        lock (_sync)
        {
            Interlocked.Increment(ref _localEditGeneration);
            updated = ApplyLayoutSelection(in _config, mode);
            _config = updated;
        }

        LocalConfigCache.TrySave(in updated, syncMainConfig: !IsDaemonOnline);
        ConfigChanged?.Invoke();

        string modeName = PresetCatalog.GetLayoutModeDisplayName(mode);
        var ipcRes = await PushSnapshotToDaemonAsync(updated);
        if (ipcRes.Success)
        {
            LastActionFeedback = StringsService.Format("AppState_PresetAppliedFormat", modeName);
            return new IpcResult(true, false, LastActionFeedback);
        }

        LastActionFeedback = ipcRes.IsOffline
            ? StringsService.Format("AppState_PresetSavedLocalFormat", modeName)
            : ipcRes.Message;
        return new IpcResult(false, ipcRes.IsOffline, LastActionFeedback);
    }

    public static RoundlyConfigSnapshot ApplyMaterialSelection(
        in RoundlyConfigSnapshot current,
        MaterialId id,
        uint variant = PresetCodec.VariantDefault)
    {
        DecodedMaterialCode prevDecoded = PresetCodec.DecodeMaterialCode(current.ActivePresetIndex);
        uint prevDefaultTier = PresetCatalog.MakeMaterial(prevDecoded.MaterialId, prevDecoded.Variant).PreferredTier;
        bool userOverrodeTier = current.BaseMaterial.PreferredTier != prevDefaultTier;

        RoundlyConfigSnapshot prevDefaultCfg = PresetCatalog.MakeMaterialConfig(
            prevDecoded.MaterialId,
            current.BaseLayout.Mode <= (uint)LayoutMode.IndividualElements
                ? (LayoutMode)current.BaseLayout.Mode
                : LayoutMode.Islands,
            prevDecoded.Variant,
            prevDecoded.CompactPref,
            prevDecoded.AdaptiveWallpaperColor);

        RoundlyConfigSnapshot updated = current;
        updated.ProtocolVersion = RoundlyProtocol.ProtocolVersion;
        updated.Revision = current.Revision + 1;

        GlassMaterialParams oldMat = updated.BaseMaterial;
        LayoutGeometryParams oldLay = updated.BaseLayout;

        PresetCatalog.ApplyMaterialSelection(ref updated, id, variant);
        bool isClearTarget = id == MaterialId.Clear;
        if (userOverrodeTier && !isClearTarget)
        {
            updated.BaseMaterial.PreferredTier = current.BaseMaterial.PreferredTier;
        }
        updated.BaseMaterial.AeroReflections &= ~1u;
        updated.BaseLayout.StyleTrayOverflow = 0u;

        // If user previously customized manual color on Liquid Glass / Acrylic etc., preserve TintR/G/B when toggling adaptive separately;
        // explicit material switch sets the target material cleanly while preserving BaseLayout & AdaptiveWallpaperColor & state rules.
        StateRuleOverride[] prevBaseStates = PresetCatalog.MakeDefaultStates(in current.BaseMaterial, in current.BaseLayout);
        StateRuleOverride[] targetStates = PresetCatalog.MakeDefaultStates(in updated.BaseMaterial, in updated.BaseLayout);
        for (int i = 0; i < RoundlyProtocol.DynamicStateCount; i++)
        {
            var stateId = (DynamicStateId)i;
            StateRuleOverride curRule = current.GetState(stateId);
            StateRuleOverride prevDefRule = prevDefaultCfg.GetState(stateId);
            StateRuleOverride prevBaseRule = prevBaseStates[i];

            bool matchesExact =
                IsUntouchedStateRule(in curRule, in prevDefRule, ignoreEnabled: false) ||
                IsUntouchedStateRule(in curRule, in prevBaseRule, ignoreEnabled: false);
            bool untouchedExceptEnabled = !matchesExact &&
                (stateId == DynamicStateId.MaximizedWindow || stateId == DynamicStateId.BatterySaver) &&
                (IsUntouchedStateRule(in curRule, in prevDefRule, ignoreEnabled: true) ||
                 IsUntouchedStateRule(in curRule, in prevBaseRule, ignoreEnabled: true));

            if (matchesExact || untouchedExceptEnabled)
            {
                StateRuleOverride nextRule = targetStates[i];
                if (untouchedExceptEnabled)
                {
                    nextRule.Enabled = curRule.Enabled;
                }
                if (stateId == DynamicStateId.MaximizedWindow && userOverrodeTier && !isClearTarget)
                {
                    nextRule.Material.PreferredTier = updated.BaseMaterial.PreferredTier;
                }
                if (stateId == DynamicStateId.BatterySaver)
                {
                    nextRule.Layout.SizeMode = updated.BaseLayout.SizeMode;
                    nextRule.Layout.CustomThicknessPx = updated.BaseLayout.CustomThicknessPx;
                }
                nextRule.Layout.ClickThroughBetweenIslands = updated.BaseLayout.ClickThroughBetweenIslands;
                nextRule.Layout.ClickThroughBetweenIcons = updated.BaseLayout.ClickThroughBetweenIcons;
                nextRule.Layout.FittsEdgeExtend = updated.BaseLayout.FittsEdgeExtend;
                nextRule.Layout.StyleTrayOverflow = 0u;
                nextRule.Material.AeroReflections &= ~1u;
                updated.SetState(stateId, in nextRule);
            }
            else
            {
                curRule.Layout.StyleTrayOverflow = 0u;
                curRule.Material.AeroReflections &= ~1u;
                updated.SetState(stateId, in curRule);
            }
        }
        return updated;
    }

    public static RoundlyConfigSnapshot ApplyLayoutSelection(
        in RoundlyConfigSnapshot current,
        LayoutMode mode)
    {
        RoundlyConfigSnapshot updated = current;
        updated.ProtocolVersion = RoundlyProtocol.ProtocolVersion;
        updated.Revision = current.Revision + 1;

        GlassMaterialParams oldMat = updated.BaseMaterial;
        LayoutGeometryParams oldLay = updated.BaseLayout;

        PresetCatalog.ApplyLayoutSelection(ref updated, mode);
        SyncUntouchedStateRules(ref updated, in oldMat, in oldLay);
        return updated;
    }

    public static void SyncUntouchedStateRules(
        ref RoundlyConfigSnapshot cfg,
        in GlassMaterialParams oldBaseMat,
        in LayoutGeometryParams oldBaseLay)
    {
        StateRuleOverride[] oldDefaults = PresetCatalog.MakeDefaultStates(in oldBaseMat, in oldBaseLay);
        StateRuleOverride[] newDefaults = PresetCatalog.MakeDefaultStates(in cfg.BaseMaterial, in cfg.BaseLayout);

        StateRuleOverride curMax = cfg.GetState(DynamicStateId.MaximizedWindow);
        StateRuleOverride oldDefMax = oldDefaults[(int)DynamicStateId.MaximizedWindow];
        if (IsUntouchedStateRule(in curMax, in oldDefMax, ignoreEnabled: true))
        {
            StateRuleOverride nextMax = newDefaults[(int)DynamicStateId.MaximizedWindow];
            nextMax.Enabled = curMax.Enabled;
            nextMax.Layout.SizeMode = curMax.Layout.SizeMode;
            nextMax.Layout.CustomThicknessPx = curMax.Layout.CustomThicknessPx;
            nextMax.Layout.ClickThroughBetweenIslands = cfg.BaseLayout.ClickThroughBetweenIslands;
            nextMax.Layout.ClickThroughBetweenIcons = cfg.BaseLayout.ClickThroughBetweenIcons;
            nextMax.Layout.FittsEdgeExtend = cfg.BaseLayout.FittsEdgeExtend;
            nextMax.Layout.StyleTrayOverflow = 0u;
            nextMax.Material.AeroReflections &= ~1u;
            cfg.SetState(DynamicStateId.MaximizedWindow, in nextMax);
        }

        StateRuleOverride curBat = cfg.GetState(DynamicStateId.BatterySaver);
        StateRuleOverride oldDefBat = oldDefaults[(int)DynamicStateId.BatterySaver];
        if (IsUntouchedStateRule(in curBat, in oldDefBat, ignoreEnabled: true))
        {
            StateRuleOverride nextBat = newDefaults[(int)DynamicStateId.BatterySaver];
            nextBat.Enabled = curBat.Enabled;
            nextBat.Material = curBat.Material;
            nextBat.Material.AeroReflections &= ~1u;
            nextBat.Layout.StyleTrayOverflow = 0u;
            cfg.SetState(DynamicStateId.BatterySaver, in nextBat);
        }
    }

    private static bool IsUntouchedStateRule(
        in StateRuleOverride cur,
        in StateRuleOverride defRule,
        bool ignoreEnabled)
    {
        StateRuleOverride a = cur;
        StateRuleOverride b = defRule;
        if (ignoreEnabled)
        {
            a.Enabled = 0;
            b.Enabled = 0;
        }
        a.Material.PreferredTier = 0;
        b.Material.PreferredTier = 0;
        a.Material.AeroReflections &= ~1u;
        b.Material.AeroReflections &= ~1u;
        a.Layout.SizeMode = 0;
        b.Layout.SizeMode = 0;
        a.Layout.CustomThicknessPx = 0;
        b.Layout.CustomThicknessPx = 0;
        a.Layout.ClickThroughBetweenIslands = 0;
        b.Layout.ClickThroughBetweenIslands = 0;
        a.Layout.ClickThroughBetweenIcons = 0;
        b.Layout.ClickThroughBetweenIcons = 0;
        a.Layout.FittsEdgeExtend = 0;
        b.Layout.FittsEdgeExtend = 0;
        a.Layout.StyleTrayOverflow = 0;
        b.Layout.StyleTrayOverflow = 0;
        return AreStateRulesEqual(in a, in b);
    }

    internal static bool AreStateRulesEqual(in StateRuleOverride a, in StateRuleOverride b)
    {
        var copyA = a;
        var copyB = b;
        ReadOnlySpan<byte> bytesA = MemoryMarshal.AsBytes(MemoryMarshal.CreateReadOnlySpan(ref copyA, 1));
        ReadOnlySpan<byte> bytesB = MemoryMarshal.AsBytes(MemoryMarshal.CreateReadOnlySpan(ref copyB, 1));
        return bytesA.SequenceEqual(bytesB);
    }

    public async Task<IpcResult> ResetTaskbarAsync()
    {
        var res = await Ipc.ResetTaskbarAsync();
        UpdateConnectionState(res.Success, res.Success ? StringsService.Get("AppState_Connected") : res.Message);
        LastActionFeedback = res.Message;
        await RefreshFromDaemonAsync();
        return res;
    }

    public async Task<IpcResult> ExitSafeModeAsync()
    {
        var res = await Ipc.ExitSafeModeAsync();
        UpdateConnectionState(res.Success, res.Success ? StringsService.Get("AppState_Connected") : res.Message);
        LastActionFeedback = res.Message;
        await RefreshStatusAsync();
        await RefreshMonitorAppearanceAsync();
        return res;
    }

    public async Task<IpcResult> PushConfigImmediateAsync()
    {
        RoundlyConfigSnapshot snapshot = GetConfig();
        return await PushSnapshotToDaemonAsync(snapshot);
    }

    private async Task PushConfigAndRefreshAppearanceAsync()
    {
        var res = await PushConfigImmediateAsync().ConfigureAwait(false);
        if (res.Success)
        {
            await RefreshMonitorAppearanceAsync().ConfigureAwait(false);
            await RefreshStatusAsync().ConfigureAwait(false);
        }
    }

    private async Task<IpcResult> PushSnapshotToDaemonAsync(RoundlyConfigSnapshot snapshot)
    {
        var res = await Ipc.SetConfigAsync(snapshot).ConfigureAwait(false);
        if (res.Success)
        {
            lock (_sync)
            {
                if (snapshot.Revision > _lastPushedRevision)
                {
                    _lastPushedRevision = snapshot.Revision;
                }
            }
            UpdateConnectionState(true, StringsService.Get("AppState_Connected"));
            _ = RefreshMonitorAppearanceAsync();
            _ = RefreshStatusAsync();
        }
        else if (res.IsOffline)
        {
            UpdateConnectionState(false, StringsService.Get("AppState_Offline"));
        }
        LastActionFeedback = res.Message;
        return res;
    }

    private void SchedulePushConfig()
    {
        if (_disposed)
        {
            return;
        }

        var nextCts = new CancellationTokenSource();
        CancellationTokenSource? oldCts = Interlocked.Exchange(ref _pushDebounceCts, nextCts);
        if (oldCts != null)
        {
            try
            {
                oldCts.Cancel();
                oldCts.Dispose();
            }
            catch
            {
            }
        }

        CancellationToken token = nextCts.Token;
        _ = Task.Run(async () =>
        {
            try
            {
                await Task.Delay(50, token).ConfigureAwait(false);
                if (!token.IsCancellationRequested &&
                    Interlocked.CompareExchange(ref _pushDebounceCts, null, nextCts) == nextCts)
                {
                    nextCts.Dispose();
                    await PushConfigImmediateAsync().ConfigureAwait(false);
                }
            }
            catch (OperationCanceledException)
            {
            }
            catch (ObjectDisposedException)
            {
            }
        }, token);
    }

    public async Task FlushPendingSaveAsync()
    {
        CancellationTokenSource? pendingCts = Interlocked.Exchange(ref _pushDebounceCts, null);
        if (pendingCts == null)
        {
            return;
        }

        try
        {
            pendingCts.Cancel();
            pendingCts.Dispose();
        }
        catch
        {
        }

        RoundlyConfigSnapshot snapshot = GetConfig();
        LocalConfigCache.TrySave(in snapshot, syncMainConfig: !IsDaemonOnline);
        try
        {
            await PushConfigImmediateAsync().WaitAsync(TimeSpan.FromMilliseconds(400)).ConfigureAwait(false);
        }
        catch
        {
        }
    }

    private void UpdateConnectionState(bool online, string text)
    {
        bool changed = IsDaemonOnline != online || !string.Equals(ConnectionBannerText, text, StringComparison.Ordinal);
        IsDaemonOnline = online;
        ConnectionBannerText = text;
        if (changed)
        {
            ConnectionChanged?.Invoke();
        }
    }

    public void Dispose()
    {
        if (_disposed)
        {
            return;
        }
        _disposed = true;
        CancellationTokenSource? cts = Interlocked.Exchange(ref _pushDebounceCts, null);
        if (cts != null)
        {
            try
            {
                cts.Cancel();
                cts.Dispose();
            }
            catch
            {
            }
        }
    }
}
