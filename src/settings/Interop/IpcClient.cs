using System.Buffers.Binary;
using System.IO.Pipes;
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using System.Text;
using Roundly.Settings.Services;

namespace Roundly.Settings.Interop;

public readonly record struct IpcResult(bool Success, bool IsOffline, string Message);

public readonly record struct IpcResult<T>(bool Success, bool IsOffline, T Value, string Message);

public sealed class IpcClient
{
    private const int ConnectTimeoutMs = 300;
    private const int IoTimeoutMs = 1500;

    private readonly SemaphoreSlim _gate = new(1, 1);

    public bool IsConnected { get; private set; }
    public string LastError { get; private set; } = string.Empty;

    public async Task<IpcResult> PingAsync(CancellationToken cancellationToken = default)
    {
        var resp = await SendRequestAsync(RoundlyIpcMsgType.Ping, ReadOnlyMemory<byte>.Empty, cancellationToken);
        if (!resp.Success)
        {
            return new IpcResult(false, resp.IsOffline, resp.Message);
        }
        return new IpcResult(true, false, StringsService.Get("Ipc_Connected"));
    }

    public async Task<IpcResult<RoundlyConfigSnapshot>> GetConfigAsync(CancellationToken cancellationToken = default)
    {
        var resp = await SendRequestAsync(RoundlyIpcMsgType.GetConfig, ReadOnlyMemory<byte>.Empty, cancellationToken);
        if (!resp.Success)
        {
            return new IpcResult<RoundlyConfigSnapshot>(false, resp.IsOffline, default, resp.Message);
        }

        int expectedSize = Unsafe.SizeOf<RoundlyConfigSnapshot>();
        if (resp.Payload.Length != expectedSize)
        {
            return new IpcResult<RoundlyConfigSnapshot>(
                false,
                false,
                default,
                StringsService.Format("Ipc_InvalidConfigSizeFormat", resp.Payload.Length, expectedSize));
        }

        var cfg = NativeStructs.FromBytes<RoundlyConfigSnapshot>(resp.Payload);
        return new IpcResult<RoundlyConfigSnapshot>(true, false, cfg, StringsService.Get("Ipc_ConfigLoaded"));
    }

    public async Task<IpcResult> SetConfigAsync(RoundlyConfigSnapshot config, CancellationToken cancellationToken = default)
    {
        config.ProtocolVersion = RoundlyProtocol.ProtocolVersion;
        byte[] payload = NativeStructs.ToBytes(in config);
        var resp = await SendRequestAsync(RoundlyIpcMsgType.SetConfig, payload, cancellationToken);
        return new IpcResult(resp.Success, resp.IsOffline, resp.Success ? StringsService.Get("Ipc_SettingsApplied") : resp.Message);
    }

    public async Task<IpcResult<RoundlyStatusSnapshot>> GetStatusAsync(CancellationToken cancellationToken = default)
    {
        var resp = await SendRequestAsync(RoundlyIpcMsgType.GetStatus, ReadOnlyMemory<byte>.Empty, cancellationToken);
        if (!resp.Success)
        {
            return new IpcResult<RoundlyStatusSnapshot>(false, resp.IsOffline, default, resp.Message);
        }

        int expectedSize = Unsafe.SizeOf<RoundlyStatusSnapshot>();
        if (resp.Payload.Length != expectedSize)
        {
            return new IpcResult<RoundlyStatusSnapshot>(
                false,
                false,
                default,
                StringsService.Format("Ipc_InvalidStatusSizeFormat", resp.Payload.Length, expectedSize));
        }

        var status = NativeStructs.FromBytes<RoundlyStatusSnapshot>(resp.Payload);
        return new IpcResult<RoundlyStatusSnapshot>(true, false, status, StringsService.Get("Ipc_StatusUpdated"));
    }

    public async Task<IpcResult> ResetTaskbarAsync(CancellationToken cancellationToken = default)
    {
        var resp = await SendRequestAsync(RoundlyIpcMsgType.ResetTaskbar, ReadOnlyMemory<byte>.Empty, cancellationToken);
        return new IpcResult(resp.Success, resp.IsOffline, resp.Success ? StringsService.Get("Ipc_TaskbarReset") : resp.Message);
    }

    public async Task<IpcResult<RoundlyConfigSnapshot?>> ApplyPresetAsync(uint presetIndex, CancellationToken cancellationToken = default)
    {
        byte[] payload = new byte[sizeof(uint)];
        BinaryPrimitives.WriteUInt32LittleEndian(payload, presetIndex);

        var resp = await SendRequestAsync(RoundlyIpcMsgType.ApplyPreset, payload, cancellationToken);
        if (!resp.Success)
        {
            return new IpcResult<RoundlyConfigSnapshot?>(false, resp.IsOffline, null, resp.Message);
        }

        if (resp.Payload.Length == Unsafe.SizeOf<RoundlyConfigSnapshot>())
        {
            var updated = NativeStructs.FromBytes<RoundlyConfigSnapshot>(resp.Payload);
            return new IpcResult<RoundlyConfigSnapshot?>(true, false, updated, StringsService.Get("Ipc_PresetApplied"));
        }

        return new IpcResult<RoundlyConfigSnapshot?>(true, false, null, StringsService.Get("Ipc_PresetApplied"));
    }

    public async Task<IpcResult> ExitSafeModeAsync(CancellationToken cancellationToken = default)
    {
        var resp = await SendRequestAsync(RoundlyIpcMsgType.ExitSafeMode, ReadOnlyMemory<byte>.Empty, cancellationToken);
        return new IpcResult(resp.Success, resp.IsOffline, resp.Success ? StringsService.Get("Ipc_SafeModeDisabled") : resp.Message);
    }

    public async Task<IpcResult<RoundlyMonitorAppearancePayload>> GetMonitorAppearanceAsync(
        uint monitorKey = 0,
        CancellationToken cancellationToken = default)
    {
        var query = new RoundlyMonitorQueryPayload
        {
            Version = RoundlyProtocol.AppearancePayloadVersion,
            SizeBytes = (uint)Unsafe.SizeOf<RoundlyMonitorQueryPayload>(),
            MonitorKey = monitorKey
        };
        byte[] reqPayload = NativeStructs.ToBytes(in query);

        var resp = await SendRequestAsync(RoundlyIpcMsgType.GetMonitorAppearance, reqPayload, cancellationToken);
        if (!resp.Success)
        {
            return new IpcResult<RoundlyMonitorAppearancePayload>(false, resp.IsOffline, default, resp.Message);
        }

        int expectedSize = Unsafe.SizeOf<RoundlyMonitorAppearancePayload>();
        if (resp.Payload.Length != expectedSize)
        {
            return new IpcResult<RoundlyMonitorAppearancePayload>(
                false,
                false,
                default,
                StringsService.Format("Ipc_InvalidAppearanceSizeFormat", resp.Payload.Length, expectedSize));
        }

        var appearance = NativeStructs.FromBytes<RoundlyMonitorAppearancePayload>(resp.Payload);
        if (appearance.Version != RoundlyProtocol.AppearancePayloadVersion ||
            appearance.SizeBytes != (uint)expectedSize ||
            !float.IsFinite(appearance.TintR) || !float.IsFinite(appearance.TintG) || !float.IsFinite(appearance.TintB) ||
            !float.IsFinite(appearance.TintOpacity) || !float.IsFinite(appearance.LuminosityOpacity) ||
            !float.IsFinite(appearance.NoiseOpacity) || !float.IsFinite(appearance.StrokeR) ||
            !float.IsFinite(appearance.StrokeG) || !float.IsFinite(appearance.StrokeB) ||
            !float.IsFinite(appearance.StrokeOpacity) || appearance.MinBackgroundY > appearance.MaxBackgroundY)
        {
            return new IpcResult<RoundlyMonitorAppearancePayload>(
                false,
                false,
                default,
                StringsService.Get("Ipc_InvalidAppearancePayload"));
        }

        return new IpcResult<RoundlyMonitorAppearancePayload>(
            true,
            false,
            appearance,
            StringsService.Get("Ipc_AppearanceLoaded"));
    }

    private readonly record struct RawResponse(bool Success, bool IsOffline, RoundlyIpcMsgType MsgType, byte[] Payload, string Message);

    private async Task<RawResponse> SendRequestAsync(
        RoundlyIpcMsgType msgType,
        ReadOnlyMemory<byte> payload,
        CancellationToken cancellationToken)
    {
        if ((uint)payload.Length > RoundlyProtocol.MaxIpcPayloadBytes)
        {
            return new RawResponse(false, false, RoundlyIpcMsgType.Error, Array.Empty<byte>(), StringsService.Get("Ipc_PacketTooLarge"));
        }

        await _gate.WaitAsync(cancellationToken).ConfigureAwait(false);
        try
        {
            using var ioCts = CancellationTokenSource.CreateLinkedTokenSource(cancellationToken);
            ioCts.CancelAfter(ConnectTimeoutMs + IoTimeoutMs);

            using var pipe = new NamedPipeClientStream(
                serverName: ".",
                pipeName: RoundlyProtocol.DaemonPipeName,
                direction: PipeDirection.InOut,
                options: PipeOptions.Asynchronous);

            try
            {
                await pipe.ConnectAsync(ConnectTimeoutMs, ioCts.Token).ConfigureAwait(false);
            }
            catch (TimeoutException)
            {
                IsConnected = false;
                LastError = StringsService.Get("Ipc_DaemonNotRunning");
                return new RawResponse(false, true, RoundlyIpcMsgType.Error, Array.Empty<byte>(), LastError);
            }
            catch (IOException)
            {
                IsConnected = false;
                LastError = StringsService.Get("Ipc_PipeUnavailable");
                return new RawResponse(false, true, RoundlyIpcMsgType.Error, Array.Empty<byte>(), LastError);
            }
            catch (UnauthorizedAccessException)
            {
                IsConnected = false;
                LastError = StringsService.Get("Ipc_AccessDenied");
                return new RawResponse(false, true, RoundlyIpcMsgType.Error, Array.Empty<byte>(), LastError);
            }

            var header = new RoundlyIpcHeader
            {
                Magic = RoundlyProtocol.IpcMagic,
                Version = RoundlyProtocol.ProtocolVersion,
                Type = (uint)msgType,
                PayloadSize = (uint)payload.Length
            };

            byte[] headerBytes = NativeStructs.ToBytes(in header);
            await pipe.WriteAsync(headerBytes, ioCts.Token).ConfigureAwait(false);
            if (!payload.IsEmpty)
            {
                await pipe.WriteAsync(payload, ioCts.Token).ConfigureAwait(false);
            }
            await pipe.FlushAsync(ioCts.Token).ConfigureAwait(false);

            byte[] respHeaderBytes = new byte[Unsafe.SizeOf<RoundlyIpcHeader>()];
            if (!await ReadExactAsync(pipe, respHeaderBytes, ioCts.Token).ConfigureAwait(false))
            {
                IsConnected = false;
                LastError = StringsService.Get("Ipc_ReadHeaderBroken");
                return new RawResponse(false, true, RoundlyIpcMsgType.Error, Array.Empty<byte>(), LastError);
            }

            var respHeader = NativeStructs.FromBytes<RoundlyIpcHeader>(respHeaderBytes);
            if (respHeader.Magic != RoundlyProtocol.IpcMagic ||
                respHeader.Version != RoundlyProtocol.ProtocolVersion ||
                respHeader.PayloadSize > RoundlyProtocol.MaxIpcPayloadBytes)
            {
                IsConnected = false;
                LastError = StringsService.Get("Ipc_InvalidHeader");
                return new RawResponse(false, false, RoundlyIpcMsgType.Error, Array.Empty<byte>(), LastError);
            }

            byte[] respPayload = respHeader.PayloadSize > 0
                ? new byte[respHeader.PayloadSize]
                : Array.Empty<byte>();

            if (respPayload.Length > 0 && !await ReadExactAsync(pipe, respPayload, ioCts.Token).ConfigureAwait(false))
            {
                IsConnected = false;
                LastError = StringsService.Get("Ipc_ReadBodyBroken");
                return new RawResponse(false, true, RoundlyIpcMsgType.Error, Array.Empty<byte>(), LastError);
            }

            IsConnected = true;
            LastError = string.Empty;

            var respType = (RoundlyIpcMsgType)respHeader.Type;
            if (respType == RoundlyIpcMsgType.Error)
            {
                string errText = respPayload.Length > 0
                    ? Encoding.UTF8.GetString(respPayload).TrimEnd('\0')
                    : StringsService.Get("Ipc_DaemonError");
                LastError = errText;
                return new RawResponse(false, false, respType, respPayload, errText);
            }

            return new RawResponse(true, false, respType, respPayload, string.Empty);
        }
        catch (OperationCanceledException) when (!cancellationToken.IsCancellationRequested)
        {
            IsConnected = false;
            LastError = StringsService.Get("Ipc_Timeout");
            return new RawResponse(false, true, RoundlyIpcMsgType.Error, Array.Empty<byte>(), LastError);
        }
        catch (IOException ex)
        {
            IsConnected = false;
            LastError = StringsService.Format("Ipc_ChannelErrorFormat", ex.Message);
            return new RawResponse(false, true, RoundlyIpcMsgType.Error, Array.Empty<byte>(), LastError);
        }
        finally
        {
            _gate.Release();
        }
    }

    private static async Task<bool> ReadExactAsync(Stream stream, byte[] buffer, CancellationToken ct)
    {
        int offset = 0;
        while (offset < buffer.Length)
        {
            int read = await stream.ReadAsync(buffer.AsMemory(offset, buffer.Length - offset), ct).ConfigureAwait(false);
            if (read <= 0)
            {
                return false;
            }
            offset += read;
        }
        return true;
    }
}
