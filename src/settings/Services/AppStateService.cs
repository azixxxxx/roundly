using System.Diagnostics;
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using Roundly.Settings.Interop;
using Roundly.Settings.Models;

[assembly: InternalsVisibleTo("Roundly.Settings.Tests")]

namespace Roundly.Settings.Services;

internal sealed class AppStateTransport
{
    public Func<CancellationToken, Task<IpcResult<RoundlyConfigSnapshot>>> GetConfig { get; init; } = _ => Task.FromResult(new IpcResult<RoundlyConfigSnapshot>(false, true, default, string.Empty));
    public Func<RoundlyConfigSnapshot, CancellationToken, Task<IpcResult>> SetConfig { get; init; } = (_, _) => Task.FromResult(new IpcResult(false, true, string.Empty));
    public Func<CancellationToken, Task<IpcResult<RoundlyStatusSnapshot>>> GetStatus { get; init; } = _ => Task.FromResult(new IpcResult<RoundlyStatusSnapshot>(false, true, default, string.Empty));
    public Func<uint, CancellationToken, Task<IpcResult<RoundlyMonitorAppearancePayload>>> GetMonitorAppearance { get; init; } = (_, _) => Task.FromResult(new IpcResult<RoundlyMonitorAppearancePayload>(false, true, default, string.Empty));
    public Func<CancellationToken, Task<IpcResult>> ResetTaskbar { get; init; } = _ => Task.FromResult(new IpcResult(false, true, string.Empty));
    public Func<CancellationToken, Task<IpcResult>> ExitSafeMode { get; init; } = _ => Task.FromResult(new IpcResult(false, true, string.Empty));
    public Func<CancellationToken, Task<IpcResult>> Ping { get; init; } = _ => Task.FromResult(new IpcResult(false, true, string.Empty));
    public Func<bool> IsConnected { get; init; } = () => false;

    public static AppStateTransport FromIpc(IpcClient ipc) => new()
    {
        GetConfig = ct => ipc.GetConfigAsync(ct),
        SetConfig = (cfg, ct) => ipc.SetConfigAsync(cfg, ct),
        GetStatus = ct => ipc.GetStatusAsync(ct),
        GetMonitorAppearance = (key, ct) => ipc.GetMonitorAppearanceAsync(key, ct),
        ResetTaskbar = ct => ipc.ResetTaskbarAsync(ct),
        ExitSafeMode = ct => ipc.ExitSafeModeAsync(ct),
        Ping = ct => ipc.PingAsync(ct),
        IsConnected = () => ipc.IsConnected
    };
}

internal sealed class AppStateStorage
{
    public Func<RoundlyConfigSnapshot?> Load { get; init; } = () => null;
    public Action<RoundlyConfigSnapshot, bool> Save { get; init; } = (_, _) => { };

    public static AppStateStorage Default => new()
    {
        Load = () => LocalConfigCache.TryLoad(),
        Save = (cfg, syncMain) =>
        {
            RoundlyConfigSnapshot copy = cfg;
            LocalConfigCache.TrySave(in copy, syncMainConfig: syncMain);
        }
    };
}

public sealed class AppStateService : IDisposable
{
    public static AppStateService Current { get; } = new(transport: null, storage: null, deferInitialLoad: true);

    private readonly object _sync = new();
    private readonly AppStateTransport _transport;
    private readonly AppStateStorage _storage;
    private readonly SemaphoreSlim _pushGate = new(1, 1);
    private readonly SemaphoreSlim _saveGate = new(1, 1);
    private RoundlyConfigSnapshot _config;
    private RoundlyConfigSnapshot _pendingSaveSnapshot;
    private bool _pendingSaveSyncMain;
    private bool _hasPendingSave;
    private long _saveVersion;
    private Task? _saveLoopTask;
    private RoundlyStatusSnapshot _status;
    private RoundlyMonitorAppearancePayload? _monitorAppearance;
    private CancellationTokenSource? _pushDebounceCts;
    private Task<IpcResult>? _activePushTask;
    private long _localEditGeneration;
    private uint _lastPushedRevision;
    private uint _unconfirmedRevision;
    private uint _unconfirmedBaseRevision;
    private bool _configSyncConflict;
    private bool _lastPushError;
    private string _lastPushErrorMessage = string.Empty;
    private bool _initialStorageLoaded;
    private int _periodicSyncInFlight;
    private ulong _lastAcceptedEpoch;
    private ulong _lastAcceptedSerial;
    private bool _disposed;

    public IpcClient Ipc { get; } = new();

    public bool IsDaemonOnline { get; private set; }
    public string ConnectionBannerText { get; private set; } = StringsService.Get("AppState_Connecting");
    public string LastActionFeedback { get; private set; } = string.Empty;

    public bool HasUnconfirmedChanges
    {
        get { lock (_sync) { return _unconfirmedRevision != 0; } }
    }

    public uint UnconfirmedRevision
    {
        get { lock (_sync) { return _unconfirmedRevision; } }
    }

    public bool HasConfigSyncConflict
    {
        get { lock (_sync) { return _configSyncConflict; } }
    }

    public bool HasLastPushError
    {
        get { lock (_sync) { return _lastPushError; } }
    }

    public string LastPushErrorMessage
    {
        get { lock (_sync) { return _lastPushErrorMessage; } }
    }

    public bool IsPushInFlight
    {
        get { lock (_sync) { return _pushDebounceCts != null || _activePushTask != null; } }
    }

    public bool IsConfigConfirmed => !HasUnconfirmedChanges && !HasConfigSyncConflict && !HasLastPushError;

    public event Action? ConfigChanged;
    public event Action? StatusChanged;
    public event Action? AppearanceChanged;
    public event Action? ConnectionChanged;
    public event Action? SaveStateChanged;

    private AppStateService() : this(null, null, deferInitialLoad: false)
    {
    }

    internal AppStateService(AppStateTransport? transport, AppStateStorage? storage, bool deferInitialLoad = false)
    {
        _transport = transport ?? AppStateTransport.FromIpc(Ipc);
        _storage = storage ?? AppStateStorage.Default;
        if (deferInitialLoad)
        {
            RoundlyConfigSnapshot def = PresetCatalog.MakeDefaultConfig();
            def.ProtocolVersion = RoundlyProtocol.ProtocolVersion;
            _config = def;
            _lastPushedRevision = 0;
            _initialStorageLoaded = false;
        }
        else
        {
            RoundlyConfigSnapshot loaded = _storage.Load() ?? PresetCatalog.MakeDefaultConfig();
            if (PresetCodec.GetSchema(loaded.ActivePresetIndex) <= PresetCodec.PresetSchemaV4)
            {
                PresetCatalog.MigrateConfigSnapshot(ref loaded);
            }
            loaded.ProtocolVersion = RoundlyProtocol.ProtocolVersion;
            _config = loaded;
            _lastPushedRevision = loaded.Revision;
            _initialStorageLoaded = true;
        }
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
        await EnsureInitialStorageLoadedAsync().ConfigureAwait(false);
        await RefreshFromDaemonAsync().ConfigureAwait(false);
        if (!IsDaemonOnline && !Program.NoAutoLaunchDaemon)
        {
            await TryAutoLaunchDaemonAsync().ConfigureAwait(false);
        }
    }

    private async Task EnsureInitialStorageLoadedAsync()
    {
        lock (_sync)
        {
            if (_initialStorageLoaded)
            {
                return;
            }
        }

        long startGen = Interlocked.Read(ref _localEditGeneration);
        RoundlyConfigSnapshot? diskCfg = await Task.Run(() => _storage.Load()).ConfigureAwait(false);
        bool applied = false;
        lock (_sync)
        {
            if (!_initialStorageLoaded)
            {
                _initialStorageLoaded = true;
                if (diskCfg.HasValue && Interlocked.Read(ref _localEditGeneration) == startGen)
                {
                    RoundlyConfigSnapshot loaded = diskCfg.Value;
                    if (PresetCodec.GetSchema(loaded.ActivePresetIndex) <= PresetCodec.PresetSchemaV4)
                    {
                        PresetCatalog.MigrateConfigSnapshot(ref loaded);
                    }
                    loaded.ProtocolVersion = RoundlyProtocol.ProtocolVersion;
                    _config = loaded;
                    _lastPushedRevision = loaded.Revision;
                    applied = true;
                }
            }
        }
        if (applied)
        {
            ConfigChanged?.Invoke();
        }
    }

    public async Task SyncFromDaemonIfIdleAsync()
    {
        if (_disposed)
        {
            return;
        }
        if (Interlocked.CompareExchange(ref _periodicSyncInFlight, 1, 0) != 0)
        {
            return;
        }
        try
        {
            bool busy;
            lock (_sync)
            {
                busy = _pushDebounceCts != null || _activePushTask != null;
            }
            if (busy)
            {
                return;
            }
            await RefreshFromDaemonAsync().ConfigureAwait(false);
        }
        finally
        {
            Interlocked.Exchange(ref _periodicSyncInFlight, 0);
        }
    }

    public async Task<bool> ReloadFromDaemonDiscardLocalAsync()
    {
        CancelDebounce();
        var cfgRes = await _transport.GetConfig(CancellationToken.None).ConfigureAwait(false);
        if (!cfgRes.Success)
        {
            if (cfgRes.IsOffline)
            {
                UpdateConnectionState(false, StringsService.Get("AppState_Offline"));
            }
            SaveStateChanged?.Invoke();
            return false;
        }

        RoundlyConfigSnapshot remoteConfig = cfgRes.Value;
        if (PresetCodec.GetSchema(remoteConfig.ActivePresetIndex) <= PresetCodec.PresetSchemaV4)
        {
            PresetCatalog.MigrateConfigSnapshot(ref remoteConfig);
        }
        remoteConfig.ProtocolVersion = RoundlyProtocol.ProtocolVersion;

        lock (_sync)
        {
            Interlocked.Increment(ref _localEditGeneration);
            _config = remoteConfig;
            _lastPushedRevision = remoteConfig.Revision;
            _unconfirmedRevision = 0;
            _unconfirmedBaseRevision = remoteConfig.Revision;
            _configSyncConflict = false;
            _lastPushError = false;
            _lastPushErrorMessage = string.Empty;
        }

        await SaveLatestNowAsync(remoteConfig, false).ConfigureAwait(false);
        UpdateConnectionState(true, StringsService.Get("AppState_Connected"));
        ConfigChanged?.Invoke();
        SaveStateChanged?.Invoke();
        await RefreshStatusAsync().ConfigureAwait(false);
        await RefreshMonitorAppearanceAsync().ConfigureAwait(false);
        return true;
    }

    public async Task<IpcResult> RetryPushAsync()
    {
        lock (_sync)
        {
            _configSyncConflict = false;
            _lastPushError = false;
            _lastPushErrorMessage = string.Empty;
        }
        SaveStateChanged?.Invoke();
        return await PushConfigImmediateAsync().ConfigureAwait(false);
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
                IpcResult ping = await _transport.Ping(CancellationToken.None);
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
        var cfgRes = await _transport.GetConfig(CancellationToken.None).ConfigureAwait(false);
        if (cfgRes.Success)
        {
            var remoteConfig = cfgRes.Value;
            if (PresetCodec.GetSchema(remoteConfig.ActivePresetIndex) <= PresetCodec.PresetSchemaV4)
            {
                PresetCatalog.MigrateConfigSnapshot(ref remoteConfig);
            }
            remoteConfig.ProtocolVersion = RoundlyProtocol.ProtocolVersion;

            bool accepted = false;
            bool schedulePush = false;
            bool conflictNotified = false;
            lock (_sync)
            {
                if (Interlocked.Read(ref _localEditGeneration) == startGen)
                {
                    bool hasPending = _unconfirmedRevision != 0 || _config.Revision > _lastPushedRevision;
                    uint localRevision = _config.Revision;
                    uint baseRev = _unconfirmedRevision != 0 ? _unconfirmedBaseRevision : _lastPushedRevision;

                    if (!hasPending && localRevision <= remoteConfig.Revision)
                    {
                        // Daemon is same or fresher (e.g., tray change): adopt it.
                        _config = remoteConfig;
                        _lastPushedRevision = remoteConfig.Revision;
                        _unconfirmedRevision = 0;
                        _unconfirmedBaseRevision = remoteConfig.Revision;
                        _configSyncConflict = false;
                        _lastPushError = false;
                        _lastPushErrorMessage = string.Empty;
                        accepted = true;
                    }
                    else if (!hasPending && localRevision > remoteConfig.Revision)
                    {
                        // Local cache/main is newer than daemon (failed push before restart).
                        _unconfirmedRevision = localRevision;
                        _unconfirmedBaseRevision = remoteConfig.Revision;
                        _configSyncConflict = false;
                        schedulePush = true;
                    }
                    else if (remoteConfig.Revision > localRevision)
                    {
                        if (hasPending && remoteConfig.Revision > baseRev &&
                            !AreConfigSnapshotsEqual(in remoteConfig, in _config))
                        {
                            // Daemon advanced beyond our base (e.g., >=2 tray changes) while local edits
                            // remain unconfirmed: flag conflict instead of silently discarding user edits.
                            _configSyncConflict = true;
                            conflictNotified = true;
                        }
                        else
                        {
                            // Strictly fresher daemon state with no conflicting local edit: adopt it.
                            _config = remoteConfig;
                            _lastPushedRevision = remoteConfig.Revision;
                            _unconfirmedRevision = 0;
                            _unconfirmedBaseRevision = remoteConfig.Revision;
                            _configSyncConflict = false;
                            _lastPushError = false;
                            _lastPushErrorMessage = string.Empty;
                            accepted = true;
                        }
                    }
                    else if (remoteConfig.Revision < localRevision)
                    {
                        if (remoteConfig.Revision <= baseRev)
                        {
                            // Daemon still at/before our base: keep local edit and retry push.
                            _configSyncConflict = false;
                            schedulePush = true;
                        }
                        else
                        {
                            // Daemon advanced beyond our base but is older than local: conflict, do not overwrite either side.
                            _configSyncConflict = true;
                            conflictNotified = true;
                        }
                    }
                    else // remoteConfig.Revision == localRevision
                    {
                        if (AreConfigSnapshotsEqual(in remoteConfig, in _config))
                        {
                            _config = remoteConfig;
                            _lastPushedRevision = remoteConfig.Revision;
                            _unconfirmedRevision = 0;
                            _unconfirmedBaseRevision = remoteConfig.Revision;
                            _configSyncConflict = false;
                            _lastPushError = false;
                            _lastPushErrorMessage = string.Empty;
                            accepted = true;
                        }
                        else
                        {
                            // Same revision, different content (concurrent tray change): keep both untouched.
                            _configSyncConflict = true;
                            conflictNotified = true;
                        }
                    }
                }
            }
            if (accepted)
            {
                await SaveLatestNowAsync(remoteConfig, false).ConfigureAwait(false);
                UpdateConnectionState(true, StringsService.Get("AppState_Connected"));
                ConfigChanged?.Invoke();
                SaveStateChanged?.Invoke();
            }
            else if (schedulePush)
            {
                SaveStateChanged?.Invoke();
                StartPushInBackground();
            }
            else if (conflictNotified)
            {
                UpdateConnectionState(true, StringsService.Get("AppState_Connected"));
                SaveStateChanged?.Invoke();
            }
        }
        else if (cfgRes.IsOffline)
        {
            UpdateConnectionState(false, StringsService.Get("AppState_Offline"));
        }
        else
        {
            UpdateConnectionState(_transport.IsConnected(), cfgRes.Message);
        }

        await RefreshStatusAsync();
        await RefreshMonitorAppearanceAsync();
    }

    public async Task<IpcResult<RoundlyStatusSnapshot>> RefreshStatusAsync()
    {
        var res = await _transport.GetStatus(CancellationToken.None).ConfigureAwait(false);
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
        var res = await _transport.GetMonitorAppearance(monitorKey, CancellationToken.None).ConfigureAwait(false);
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

    private void MarkLocalEditLocked(ref RoundlyConfigSnapshot updated)
    {
        updated.ProtocolVersion = RoundlyProtocol.ProtocolVersion;
        uint baseRev = _unconfirmedRevision != 0 ? _unconfirmedBaseRevision : _lastPushedRevision;
        uint minNext = Math.Max(_config.Revision + 1u, baseRev + 1u);
        if (updated.Revision < minNext)
        {
            updated.Revision = minNext;
        }
        if (_unconfirmedRevision == 0)
        {
            _unconfirmedBaseRevision = baseRev;
        }
        _unconfirmedRevision = updated.Revision;
        _configSyncConflict = false;
        _config = updated;
    }

    public void UpdateConfig(Func<RoundlyConfigSnapshot, RoundlyConfigSnapshot> mutator, bool debouncePush = true)
    {
        RoundlyConfigSnapshot updated;
        lock (_sync)
        {
            Interlocked.Increment(ref _localEditGeneration);
            updated = mutator(_config);
            MarkLocalEditLocked(ref updated);
        }

        ScheduleStorageSave(updated, !IsDaemonOnline);
        ConfigChanged?.Invoke();
        SaveStateChanged?.Invoke();

        if (debouncePush)
        {
            SchedulePushConfig();
        }
        else
        {
            StartPushInBackground();
        }
    }

    // U05: coalesce slider-driven cache writes off the UI thread. The latest snapshot
    // is always persisted by FlushPendingSaveAsync (K04) and SaveLatestNowAsync.
    private void ScheduleStorageSave(RoundlyConfigSnapshot snapshot, bool syncMain)
    {
        if (_disposed)
        {
            return;
        }

        lock (_sync)
        {
            _pendingSaveSnapshot = snapshot;
            _pendingSaveSyncMain = syncMain;
            _hasPendingSave = true;
            _saveVersion++;
            if (_saveLoopTask == null)
            {
                _saveLoopTask = Task.Run(SaveLoopAsync);
            }
        }
    }

    private async Task SaveLoopAsync()
    {
        while (true)
        {
            long targetVersion;
            lock (_sync)
            {
                if (!_hasPendingSave || _disposed)
                {
                    _saveLoopTask = null;
                    return;
                }
                targetVersion = _saveVersion;
            }

            try
            {
                await Task.Delay(80).ConfigureAwait(false);
            }
            catch
            {
            }

            RoundlyConfigSnapshot snapshot;
            bool syncMain;
            long version;
            lock (_sync)
            {
                version = _saveVersion;
                if (version != targetVersion)
                {
                    // New edits arrived during the quiet window; keep coalescing.
                    continue;
                }
                if (!_hasPendingSave || _disposed)
                {
                    _saveLoopTask = null;
                    return;
                }
                snapshot = _pendingSaveSnapshot;
                syncMain = _pendingSaveSyncMain;
                _hasPendingSave = false;
            }

            await _saveGate.WaitAsync().ConfigureAwait(false);
            try
            {
                _storage.Save(snapshot, syncMain);
            }
            finally
            {
                _saveGate.Release();
            }

            lock (_sync)
            {
                if (!_hasPendingSave && _saveVersion == version)
                {
                    _saveLoopTask = null;
                    return;
                }
            }
        }
    }

    private async Task SaveLatestNowAsync(RoundlyConfigSnapshot snapshot, bool syncMain)
    {
        long version;
        lock (_sync)
        {
            _pendingSaveSnapshot = snapshot;
            _pendingSaveSyncMain = syncMain;
            _hasPendingSave = false;
            version = ++_saveVersion;
        }

        await _saveGate.WaitAsync().ConfigureAwait(false);
        try
        {
            _storage.Save(snapshot, syncMain);
        }
        finally
        {
            _saveGate.Release();
        }

        lock (_sync)
        {
            if (!_hasPendingSave && _saveVersion == version)
            {
                _saveLoopTask = null;
            }
        }
    }

    public async Task<IpcResult> ApplyMaterialSelectionAsync(MaterialId id, uint variant = PresetCodec.VariantDefault)
    {
        RoundlyConfigSnapshot updated;
        lock (_sync)
        {
            Interlocked.Increment(ref _localEditGeneration);
            updated = ApplyMaterialSelection(in _config, id, variant);
            MarkLocalEditLocked(ref updated);
        }

        await SaveLatestNowAsync(updated, !IsDaemonOnline).ConfigureAwait(false);
        ConfigChanged?.Invoke();
        SaveStateChanged?.Invoke();

        string matName = PresetCatalog.GetMaterialDisplayName(id);
        var ipcRes = await PushLatestAndWaitAsync().ConfigureAwait(false);
        if (ipcRes.Success)
        {
            LastActionFeedback = StringsService.Format("AppState_PresetAppliedFormat", matName);
            SaveStateChanged?.Invoke();
            return new IpcResult(true, false, LastActionFeedback);
        }

        LastActionFeedback = ipcRes.IsOffline
            ? StringsService.Format("AppState_PresetSavedLocalFormat", matName)
            : ipcRes.Message;
        SaveStateChanged?.Invoke();
        return new IpcResult(false, ipcRes.IsOffline, LastActionFeedback);
    }

    public async Task<IpcResult> ApplyLayoutSelectionAsync(LayoutMode mode)
    {
        RoundlyConfigSnapshot updated;
        lock (_sync)
        {
            Interlocked.Increment(ref _localEditGeneration);
            updated = ApplyLayoutSelection(in _config, mode);
            MarkLocalEditLocked(ref updated);
        }

        await SaveLatestNowAsync(updated, !IsDaemonOnline).ConfigureAwait(false);
        ConfigChanged?.Invoke();
        SaveStateChanged?.Invoke();

        string modeName = PresetCatalog.GetLayoutModeDisplayName(mode);
        var ipcRes = await PushLatestAndWaitAsync().ConfigureAwait(false);
        if (ipcRes.Success)
        {
            LastActionFeedback = StringsService.Format("AppState_PresetAppliedFormat", modeName);
            SaveStateChanged?.Invoke();
            return new IpcResult(true, false, LastActionFeedback);
        }

        LastActionFeedback = ipcRes.IsOffline
            ? StringsService.Format("AppState_PresetSavedLocalFormat", modeName)
            : ipcRes.Message;
        SaveStateChanged?.Invoke();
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

        // K02/K08: per-parameter inheritance contract. Fields still equal to the
        // previous base-derived template follow the new base; custom fields stay.
        SyncUntouchedStateRules(ref updated, in oldMat, in oldLay);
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
        MergeInheritedStateRule(ref cfg, DynamicStateId.MaximizedWindow, in oldBaseMat, in oldBaseLay);
        MergeInheritedStateRule(ref cfg, DynamicStateId.BatterySaver, in oldBaseMat, in oldBaseLay);
    }

    private static bool ApproxEq(float a, float b) => MathF.Abs(a - b) <= 1e-4f;

    private static uint InheritU32(uint cur, uint oldTemplate, uint newTemplate)
        => cur == oldTemplate ? newTemplate : cur;

    private static float InheritF32(float cur, float oldTemplate, float newTemplate)
        => ApproxEq(cur, oldTemplate) ? newTemplate : cur;

    private static GlassMaterialParams InheritMaterial(
        in GlassMaterialParams cur,
        in GlassMaterialParams oldTemplate,
        in GlassMaterialParams newTemplate)
    {
        GlassMaterialParams r = cur;
        r.Material = InheritU32(cur.Material, oldTemplate.Material, newTemplate.Material);
        r.PreferredTier = InheritU32(cur.PreferredTier, oldTemplate.PreferredTier, newTemplate.PreferredTier);
        r.Refraction = InheritF32(cur.Refraction, oldTemplate.Refraction, newTemplate.Refraction);
        r.EdgeWidth = InheritF32(cur.EdgeWidth, oldTemplate.EdgeWidth, newTemplate.EdgeWidth);
        r.Dispersion = InheritF32(cur.Dispersion, oldTemplate.Dispersion, newTemplate.Dispersion);
        r.Blur = InheritF32(cur.Blur, oldTemplate.Blur, newTemplate.Blur);
        r.Saturation = InheritF32(cur.Saturation, oldTemplate.Saturation, newTemplate.Saturation);
        r.SmoothK = InheritF32(cur.SmoothK, oldTemplate.SmoothK, newTemplate.SmoothK);
        r.TintR = InheritF32(cur.TintR, oldTemplate.TintR, newTemplate.TintR);
        r.TintG = InheritF32(cur.TintG, oldTemplate.TintG, newTemplate.TintG);
        r.TintB = InheritF32(cur.TintB, oldTemplate.TintB, newTemplate.TintB);
        r.TintOpacity = InheritF32(cur.TintOpacity, oldTemplate.TintOpacity, newTemplate.TintOpacity);
        r.RimDarkening = InheritF32(cur.RimDarkening, oldTemplate.RimDarkening, newTemplate.RimDarkening);
        r.SpecularIntensity = InheritF32(cur.SpecularIntensity, oldTemplate.SpecularIntensity, newTemplate.SpecularIntensity);
        r.SpecularSharpness = InheritF32(cur.SpecularSharpness, oldTemplate.SpecularSharpness, newTemplate.SpecularSharpness);
        r.Fresnel = InheritF32(cur.Fresnel, oldTemplate.Fresnel, newTemplate.Fresnel);
        r.LightDirX = InheritF32(cur.LightDirX, oldTemplate.LightDirX, newTemplate.LightDirX);
        r.LightDirY = InheritF32(cur.LightDirY, oldTemplate.LightDirY, newTemplate.LightDirY);
        r.AeroReflections = InheritU32(cur.AeroReflections, oldTemplate.AeroReflections, newTemplate.AeroReflections);
        return r;
    }

    private static ElementStyleParams InheritElement(
        in ElementStyleParams cur,
        in ElementStyleParams oldTemplate,
        in ElementStyleParams newTemplate)
    {
        ElementStyleParams r = cur;
        r.Shape = InheritU32(cur.Shape, oldTemplate.Shape, newTemplate.Shape);
        r.CornerRadius = InheritF32(cur.CornerRadius, oldTemplate.CornerRadius, newTemplate.CornerRadius);
        r.SquircleExp = InheritF32(cur.SquircleExp, oldTemplate.SquircleExp, newTemplate.SquircleExp);
        r.Padding = InheritF32(cur.Padding, oldTemplate.Padding, newTemplate.Padding);
        r.Margin = InheritF32(cur.Margin, oldTemplate.Margin, newTemplate.Margin);
        r.ShowOwnBackdrop = InheritU32(cur.ShowOwnBackdrop, oldTemplate.ShowOwnBackdrop, newTemplate.ShowOwnBackdrop);
        return r;
    }

    private static LayoutGeometryParams InheritLayout(
        in LayoutGeometryParams cur,
        in LayoutGeometryParams oldTemplate,
        in LayoutGeometryParams newTemplate)
    {
        LayoutGeometryParams r = cur;
        r.Mode = InheritU32(cur.Mode, oldTemplate.Mode, newTemplate.Mode);
        r.SizeMode = InheritU32(cur.SizeMode, oldTemplate.SizeMode, newTemplate.SizeMode);
        r.CustomThicknessPx = InheritF32(cur.CustomThicknessPx, oldTemplate.CustomThicknessPx, newTemplate.CustomThicknessPx);
        r.OuterMarginEdge = InheritF32(cur.OuterMarginEdge, oldTemplate.OuterMarginEdge, newTemplate.OuterMarginEdge);
        r.OuterMarginEnds = InheritF32(cur.OuterMarginEnds, oldTemplate.OuterMarginEnds, newTemplate.OuterMarginEnds);
        r.IslandGap = InheritF32(cur.IslandGap, oldTemplate.IslandGap, newTemplate.IslandGap);
        r.CapsuleCornerRadius = InheritF32(cur.CapsuleCornerRadius, oldTemplate.CapsuleCornerRadius, newTemplate.CapsuleCornerRadius);
        r.SquircleExp = InheritF32(cur.SquircleExp, oldTemplate.SquircleExp, newTemplate.SquircleExp);
        r.ClickThroughBetweenIslands = InheritU32(cur.ClickThroughBetweenIslands, oldTemplate.ClickThroughBetweenIslands, newTemplate.ClickThroughBetweenIslands);
        r.ClickThroughBetweenIcons = InheritU32(cur.ClickThroughBetweenIcons, oldTemplate.ClickThroughBetweenIcons, newTemplate.ClickThroughBetweenIcons);
        r.FittsEdgeExtend = InheritU32(cur.FittsEdgeExtend, oldTemplate.FittsEdgeExtend, newTemplate.FittsEdgeExtend);
        r.StyleTrayOverflow = InheritU32(cur.StyleTrayOverflow, oldTemplate.StyleTrayOverflow, newTemplate.StyleTrayOverflow);
        r.StartButton = InheritElement(in cur.StartButton, in oldTemplate.StartButton, in newTemplate.StartButton);
        r.AppButtons = InheritElement(in cur.AppButtons, in oldTemplate.AppButtons, in newTemplate.AppButtons);
        r.TrayArea = InheritElement(in cur.TrayArea, in oldTemplate.TrayArea, in newTemplate.TrayArea);
        r.NotificationArea = InheritElement(in cur.NotificationArea, in oldTemplate.NotificationArea, in newTemplate.NotificationArea);
        return r;
    }

    private static StateRuleOverride MakeInheritedStateTemplate(
        DynamicStateId stateId,
        in GlassMaterialParams baseMat,
        in LayoutGeometryParams baseLay)
    {
        if (stateId == DynamicStateId.MaximizedWindow)
        {
            LayoutGeometryParams lay = PresetCatalog.MakeDefaultLayout(LayoutMode.Docked);
            lay.SizeMode = baseLay.SizeMode;
            lay.CustomThicknessPx = baseLay.CustomThicknessPx;
            lay.ClickThroughBetweenIslands = baseLay.ClickThroughBetweenIslands;
            lay.ClickThroughBetweenIcons = baseLay.ClickThroughBetweenIcons;
            lay.FittsEdgeExtend = baseLay.FittsEdgeExtend;
            lay.StyleTrayOverflow = 0u;
            return new StateRuleOverride
            {
                Enabled = 0u,
                Material = baseMat,
                Layout = lay
            };
        }
        if (stateId == DynamicStateId.BatterySaver)
        {
            LayoutGeometryParams lay = baseLay;
            lay.StyleTrayOverflow = 0u;
            return new StateRuleOverride
            {
                Enabled = 1u,
                Material = PresetCatalog.MakeMaterialClear((uint)RenderTier.T0_Static),
                Layout = lay
            };
        }
        return default;
    }

    private static void MergeInheritedStateRule(
        ref RoundlyConfigSnapshot cfg,
        DynamicStateId stateId,
        in GlassMaterialParams oldBaseMat,
        in LayoutGeometryParams oldBaseLay)
    {
        StateRuleOverride oldTemplate = MakeInheritedStateTemplate(stateId, in oldBaseMat, in oldBaseLay);
        StateRuleOverride newTemplate = MakeInheritedStateTemplate(stateId, in cfg.BaseMaterial, in cfg.BaseLayout);
        StateRuleOverride cur = cfg.GetState(stateId);
        StateRuleOverride merged = new()
        {
            Enabled = cur.Enabled,
            Material = InheritMaterial(in cur.Material, in oldTemplate.Material, in newTemplate.Material),
            Layout = InheritLayout(in cur.Layout, in oldTemplate.Layout, in newTemplate.Layout)
        };
        merged.Material.AeroReflections &= ~1u;
        merged.Layout.StyleTrayOverflow = 0u;
        cfg.SetState(stateId, in merged);
    }

    public static StateRuleOverride MakeDefaultScenarioRule(DynamicStateId stateId, in RoundlyConfigSnapshot cfg)
    {
        LayoutGeometryParams docked = PresetCatalog.MakeDefaultLayout(LayoutMode.Docked);
        docked.ClickThroughBetweenIslands = cfg.BaseLayout.ClickThroughBetweenIslands;
        docked.ClickThroughBetweenIcons = cfg.BaseLayout.ClickThroughBetweenIcons;
        docked.FittsEdgeExtend = cfg.BaseLayout.FittsEdgeExtend;
        docked.SizeMode = cfg.BaseLayout.SizeMode;
        docked.CustomThicknessPx = cfg.BaseLayout.CustomThicknessPx;
        docked.StyleTrayOverflow = 0u;

        LayoutGeometryParams baseLay = cfg.BaseLayout;
        baseLay.StyleTrayOverflow = 0u;
        GlassMaterialParams baseMat = cfg.BaseMaterial;
        baseMat.AeroReflections &= ~1u;

        return stateId switch
        {
            DynamicStateId.MaximizedWindow => new StateRuleOverride
            {
                Enabled = 1u,
                Material = baseMat,
                Layout = docked
            },
            DynamicStateId.BatterySaver => new StateRuleOverride
            {
                Enabled = 1u,
                Material = PresetCatalog.MakeMaterialClear((uint)RenderTier.T0_Static),
                Layout = baseLay
            },
            DynamicStateId.FullscreenApp => new StateRuleOverride
            {
                Enabled = 1u,
                Material = PresetCatalog.MakeMaterialClear((uint)RenderTier.T0_Static),
                Layout = baseLay
            },
            _ => new StateRuleOverride
            {
                Enabled = 1u,
                Material = baseMat,
                Layout = baseLay
            }
        };
    }

    internal static bool AreStateRulesEqual(in StateRuleOverride a, in StateRuleOverride b)
    {
        var copyA = a;
        var copyB = b;
        ReadOnlySpan<byte> bytesA = MemoryMarshal.AsBytes(MemoryMarshal.CreateReadOnlySpan(ref copyA, 1));
        ReadOnlySpan<byte> bytesB = MemoryMarshal.AsBytes(MemoryMarshal.CreateReadOnlySpan(ref copyB, 1));
        return bytesA.SequenceEqual(bytesB);
    }

    private static bool AreConfigSnapshotsEqual(in RoundlyConfigSnapshot a, in RoundlyConfigSnapshot b)
    {
        var copyA = a;
        var copyB = b;
        ReadOnlySpan<byte> bytesA = MemoryMarshal.AsBytes(MemoryMarshal.CreateReadOnlySpan(ref copyA, 1));
        ReadOnlySpan<byte> bytesB = MemoryMarshal.AsBytes(MemoryMarshal.CreateReadOnlySpan(ref copyB, 1));
        return bytesA.SequenceEqual(bytesB);
    }

    public async Task<IpcResult> ResetTaskbarAsync()
    {
        var res = await _transport.ResetTaskbar(CancellationToken.None).ConfigureAwait(false);
        UpdateConnectionState(res.Success, res.Success ? StringsService.Get("AppState_Connected") : res.Message);
        LastActionFeedback = res.Message;
        await RefreshFromDaemonAsync();
        return res;
    }

    public async Task<IpcResult> ExitSafeModeAsync()
    {
        var res = await _transport.ExitSafeMode(CancellationToken.None).ConfigureAwait(false);
        UpdateConnectionState(res.Success, res.Success ? StringsService.Get("AppState_Connected") : res.Message);
        LastActionFeedback = res.Message;
        await RefreshStatusAsync();
        await RefreshMonitorAppearanceAsync();
        return res;
    }

    public async Task<IpcResult> PushConfigImmediateAsync()
    {
        Task<IpcResult> task;
        lock (_sync)
        {
            task = EnsurePushStartedLocked(forceFirst: true);
        }
        return await task.ConfigureAwait(false);
    }

    private Task<IpcResult> StartPushTaskLocked(bool forceFirst)
        => Task.Run(() => PushLatestLoopAsync(forceFirst));

    private Task<IpcResult> EnsurePushStartedLocked(bool forceFirst = false)
    {
        if (_activePushTask == null)
        {
            _activePushTask = StartPushTaskLocked(forceFirst);
        }
        return _activePushTask;
    }

    private void StartPushInBackground()
    {
        lock (_sync)
        {
            if (_activePushTask == null)
            {
                _activePushTask = StartPushTaskLocked(forceFirst: false);
            }
        }
    }

    private async Task<IpcResult> PushLatestAndWaitAsync()
    {
        Task<IpcResult> task;
        lock (_sync)
        {
            task = EnsurePushStartedLocked();
        }
        return await task.ConfigureAwait(false);
    }

    private async Task<IpcResult> PushLatestLoopAsync(bool forceFirst)
    {
        IpcResult last = new(false, false, string.Empty);
        bool force = forceFirst;
        await _pushGate.WaitAsync().ConfigureAwait(false);
        try
        {
            while (true)
            {
                RoundlyConfigSnapshot snapshot;
                lock (_sync)
                {
                    bool pending = _config.Revision > _lastPushedRevision || _unconfirmedRevision != 0;
                    if (!pending && !force)
                    {
                        break;
                    }
                    snapshot = _config;
                    force = false;
                }
                last = await PushSnapshotToDaemonAsync(snapshot).ConfigureAwait(false);
                if (!last.Success)
                {
                    break;
                }
            }
        }
        finally
        {
            _pushGate.Release();
            lock (_sync)
            {
                _activePushTask = null;
                bool pending = !_disposed && (_config.Revision > _lastPushedRevision || _unconfirmedRevision != 0);
                if (last.Success && pending)
                {
                    _activePushTask = StartPushTaskLocked(forceFirst: false);
                }
            }
        }
        return last;
    }

    private async Task<IpcResult> PushSnapshotToDaemonAsync(RoundlyConfigSnapshot snapshot)
    {
        if (!RoundlyConfigValidator.IsValid(in snapshot))
        {
            string err = StringsService.Get("Ipc_DaemonError");
            lock (_sync)
            {
                _lastPushError = true;
                _lastPushErrorMessage = err;
            }
            LastActionFeedback = err;
            SaveStateChanged?.Invoke();
            return new IpcResult(false, false, LastActionFeedback);
        }
        var res = await _transport.SetConfig(snapshot, CancellationToken.None).ConfigureAwait(false);
        if (res.Success)
        {
            lock (_sync)
            {
                if (snapshot.Revision > _lastPushedRevision)
                {
                    _lastPushedRevision = snapshot.Revision;
                }
                if (_unconfirmedRevision != 0 && snapshot.Revision >= _unconfirmedRevision)
                {
                    _unconfirmedRevision = 0;
                    _unconfirmedBaseRevision = _lastPushedRevision;
                }
                _configSyncConflict = false;
                _lastPushError = false;
                _lastPushErrorMessage = string.Empty;
            }
            UpdateConnectionState(true, StringsService.Get("AppState_Connected"));
            _ = RefreshMonitorAppearanceAsync();
            _ = RefreshStatusAsync();
        }
        else if (res.IsOffline)
        {
            lock (_sync)
            {
                _lastPushError = false;
                _lastPushErrorMessage = string.Empty;
            }
            UpdateConnectionState(false, StringsService.Get("AppState_Offline"));
        }
        else
        {
            lock (_sync)
            {
                _lastPushError = true;
                _lastPushErrorMessage = string.IsNullOrWhiteSpace(res.Message)
                    ? StringsService.Get("Ipc_DaemonError")
                    : res.Message;
            }
            LastActionFeedback = res.Message;
            SaveStateChanged?.Invoke();
            // Refresh from daemon immediately so a stale-revision NACK transitions cleanly into
            // a reloadable conflict state rather than looping Retry with the stale revision.
            await RefreshFromDaemonAsync().ConfigureAwait(false);
            return res;
        }
        LastActionFeedback = res.Message;
        SaveStateChanged?.Invoke();
        return res;
    }

    private void CancelDebounce()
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
                    StartPushInBackground();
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
        CancelDebounce();

        RoundlyConfigSnapshot snapshot;
        bool needPush;
        lock (_sync)
        {
            snapshot = _config;
            needPush = _unconfirmedRevision != 0 ||
                       _config.Revision > _lastPushedRevision ||
                       _activePushTask != null;
        }

        await SaveLatestNowAsync(snapshot, !IsDaemonOnline).ConfigureAwait(false);
        if (!needPush)
        {
            return;
        }

        Task<IpcResult> pushTask;
        lock (_sync)
        {
            pushTask = EnsurePushStartedLocked();
        }
        try
        {
            await pushTask.WaitAsync(TimeSpan.FromMilliseconds(400)).ConfigureAwait(false);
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
        lock (_sync)
        {
            _hasPendingSave = false;
        }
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
