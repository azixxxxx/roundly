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
    public string ConnectionBannerText { get; private set; } = "Подключение к roundlyd...";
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
            UpdateConnectionState(true, "roundlyd подключён");
            ConfigChanged?.Invoke();
        }
        else if (cfgRes.IsOffline)
        {
            UpdateConnectionState(false, "Оффлайн (roundlyd не запущен)");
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
            UpdateConnectionState(true, "roundlyd подключён");
            StatusChanged?.Invoke();
        }
        else
        {
            UpdateConnectionState(false, res.IsOffline ? "Оффлайн (roundlyd не запущен)" : res.Message);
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
            UpdateConnectionState(true, "roundlyd подключён");
            LastActionFeedback = $"Пресет «{PresetCatalog.Presets[(int)(presetIndex % 8)].Name}» применён";
            return new IpcResult(true, false, LastActionFeedback);
        }

        UpdateConnectionState(false, ipcRes.IsOffline ? "Оффлайн (roundlyd не запущен)" : ipcRes.Message);
        LocalConfigCache.TrySave(in localPreset, syncMainConfig: true);
        LastActionFeedback = ipcRes.IsOffline
            ? $"Пресет «{PresetCatalog.Presets[(int)(presetIndex % 8)].Name}» сохранён локально (оффлайн-режим)"
            : ipcRes.Message;
        return new IpcResult(false, ipcRes.IsOffline, LastActionFeedback);
    }

    public async Task<IpcResult> ResetTaskbarAsync()
    {
        var res = await Ipc.ResetTaskbarAsync();
        UpdateConnectionState(res.Success, res.Success ? "roundlyd подключён" : res.Message);
        LastActionFeedback = res.Message;
        await RefreshFromDaemonAsync();
        return res;
    }

    public async Task<IpcResult> ExitSafeModeAsync()
    {
        var res = await Ipc.ExitSafeModeAsync();
        UpdateConnectionState(res.Success, res.Success ? "roundlyd подключён" : res.Message);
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
            UpdateConnectionState(true, "roundlyd подключён");
        }
        else if (res.IsOffline)
        {
            UpdateConnectionState(false, "Оффлайн (roundlyd не запущен)");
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
