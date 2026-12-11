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
    private CancellationTokenSource? _pushDebounceCts;
    private bool _disposed;

    public IpcClient Ipc { get; } = new();

    public bool IsDaemonOnline { get; private set; }
    public string ConnectionBannerText { get; private set; } = StringsService.Get("AppState_Connecting");
    public string LastActionFeedback { get; private set; } = string.Empty;

    public event Action? ConfigChanged;
    public event Action? StatusChanged;
    public event Action? ConnectionChanged;

    private AppStateService()
    {
        _config = LocalConfigCache.TryLoad() ?? PresetCatalog.MakePresetConfig(0);
        _config.ProtocolVersion = RoundlyProtocol.ProtocolVersion;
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
        var cfgRes = await Ipc.GetConfigAsync();
        if (cfgRes.Success)
        {
            var remoteConfig = cfgRes.Value;
            lock (_sync)
            {
                _config = remoteConfig;
            }
            LocalConfigCache.TrySave(in remoteConfig);
            UpdateConnectionState(true, StringsService.Get("AppState_Connected"));
            ConfigChanged?.Invoke();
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

    public void UpdateConfig(Func<RoundlyConfigSnapshot, RoundlyConfigSnapshot> mutator, bool debouncePush = true)
    {
        RoundlyConfigSnapshot updated;
        lock (_sync)
        {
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
            _ = PushConfigImmediateAsync();
        }
    }

    public async Task<IpcResult> ApplyPresetAsync(uint presetIndex)
    {
        RoundlyConfigSnapshot localPreset = PresetCatalog.MakePresetConfig(presetIndex);
        lock (_sync)
        {
            localPreset.Revision = _config.Revision + 1;
            localPreset.Enabled = _config.Enabled;
            _config = localPreset;
        }
        LocalConfigCache.TrySave(in localPreset);
        ConfigChanged?.Invoke();

        var ipcRes = await Ipc.ApplyPresetAsync(presetIndex);
        if (ipcRes.Success)
        {
            if (ipcRes.Value.HasValue)
            {
                var remoteCfg = ipcRes.Value.Value;
                lock (_sync)
                {
                    _config = remoteCfg;
                }
                LocalConfigCache.TrySave(in remoteCfg);
                ConfigChanged?.Invoke();
            }
            UpdateConnectionState(true, StringsService.Get("AppState_Connected"));
            LastActionFeedback = StringsService.Format("AppState_PresetAppliedFormat", PresetCatalog.Presets[(int)(presetIndex % 8)].Name);
            return new IpcResult(true, false, LastActionFeedback);
        }

        UpdateConnectionState(false, ipcRes.IsOffline ? StringsService.Get("AppState_Offline") : ipcRes.Message);
        LocalConfigCache.TrySave(in localPreset, syncMainConfig: true);
        LastActionFeedback = ipcRes.IsOffline
            ? StringsService.Format("AppState_PresetSavedLocalFormat", PresetCatalog.Presets[(int)(presetIndex % 8)].Name)
            : ipcRes.Message;
        return new IpcResult(false, ipcRes.IsOffline, LastActionFeedback);
    }

    public async Task<IpcResult> ApplyStylePreservingBehaviorAsync(uint presetIndex)
    {
        RoundlyConfigSnapshot preset = PresetCatalog.MakePresetConfig(presetIndex);
        RoundlyConfigSnapshot updated;
        lock (_sync)
        {
            updated = ApplyStylePreservingBehavior(in _config, in preset);
            _config = updated;
        }

        LocalConfigCache.TrySave(in updated, syncMainConfig: !IsDaemonOnline);
        ConfigChanged?.Invoke();

        var ipcRes = await Ipc.SetConfigAsync(updated);
        if (ipcRes.Success)
        {
            UpdateConnectionState(true, StringsService.Get("AppState_Connected"));
            LastActionFeedback = StringsService.Format("AppState_PresetAppliedFormat", PresetCatalog.Presets[(int)(presetIndex % 8)].Name);
            return new IpcResult(true, false, LastActionFeedback);
        }

        UpdateConnectionState(false, ipcRes.IsOffline ? StringsService.Get("AppState_Offline") : ipcRes.Message);
        LocalConfigCache.TrySave(in updated, syncMainConfig: true);
        LastActionFeedback = ipcRes.IsOffline
            ? StringsService.Format("AppState_PresetSavedLocalFormat", PresetCatalog.Presets[(int)(presetIndex % 8)].Name)
            : ipcRes.Message;
        return new IpcResult(false, ipcRes.IsOffline, LastActionFeedback);
    }

    public static RoundlyConfigSnapshot ApplyStylePreservingBehavior(
        in RoundlyConfigSnapshot current,
        in RoundlyConfigSnapshot targetPreset)
    {
        RoundlyConfigSnapshot updated = current;
        updated.ProtocolVersion = RoundlyProtocol.ProtocolVersion;
        updated.Revision = current.Revision + 1;
        updated.ActivePresetIndex = targetPreset.ActivePresetIndex;
        updated.BaseMaterial = targetPreset.BaseMaterial;
        updated.BaseLayout = targetPreset.BaseLayout;

        RoundlyConfigSnapshot prevDefault = PresetCatalog.MakePresetConfig(current.ActivePresetIndex);
        for (int i = 0; i < RoundlyProtocol.DynamicStateCount; i++)
        {
            var id = (DynamicStateId)i;
            StateRuleOverride curRule = current.GetState(id);
            StateRuleOverride prevRule = prevDefault.GetState(id);
            StateRuleOverride nextRule = targetPreset.GetState(id);
            if (AreStateRulesEqual(in curRule, in prevRule))
            {
                updated.SetState(id, in nextRule);
            }
        }
        return updated;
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
        return res;
    }

    public async Task<IpcResult> PushConfigImmediateAsync()
    {
        RoundlyConfigSnapshot snapshot = GetConfig();
        var res = await Ipc.SetConfigAsync(snapshot);
        if (res.Success)
        {
            UpdateConnectionState(true, StringsService.Get("AppState_Connected"));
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
