using System.Buffers.Binary;
using System.IO.Pipes;
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using System.Text;
using Roundly.Settings.Services;

namespace Roundly.Settings.Interop;

public readonly record struct IpcResult(bool Success, bool IsOffline, string Message);

public readonly record struct IpcResult<T>(bool Success, bool IsOffline, T Value, string Message);

public static class IpcProtocolValidator
{
    public const int MaxErrorTextChars = 256;

    public static bool IsExpectedResponseHeader(in RoundlyIpcHeader hdr, RoundlyIpcMsgType expectedType)
    {
        return hdr.Magic == RoundlyProtocol.IpcMagic &&
               hdr.Version == RoundlyProtocol.ProtocolVersion &&
               hdr.PayloadSize <= RoundlyProtocol.MaxIpcPayloadBytes &&
               (RoundlyIpcMsgType)hdr.Type == expectedType;
    }

    public static bool TryParseConfig(ReadOnlySpan<byte> payload, out RoundlyConfigSnapshot cfg)
    {
        cfg = default;
        if (payload.Length != Unsafe.SizeOf<RoundlyConfigSnapshot>())
        {
            return false;
        }
        cfg = NativeStructs.FromBytes<RoundlyConfigSnapshot>(payload);
        return cfg.ProtocolVersion == RoundlyProtocol.ProtocolVersion;
    }

    public static bool TryParseStatus(ReadOnlySpan<byte> payload, out RoundlyStatusSnapshot status)
    {
        status = default;
        if (payload.Length != Unsafe.SizeOf<RoundlyStatusSnapshot>())
        {
            return false;
        }
        status = NativeStructs.FromBytes<RoundlyStatusSnapshot>(payload);
        return status.ProtocolVersion == RoundlyProtocol.ProtocolVersion;
    }

    public static bool TryParseAppearance(ReadOnlySpan<byte> payload, out RoundlyMonitorAppearancePayload appearance)
    {
        appearance = default;
        if (payload.Length != Unsafe.SizeOf<RoundlyMonitorAppearancePayload>())
        {
            return false;
        }
        appearance = NativeStructs.FromBytes<RoundlyMonitorAppearancePayload>(payload);
        return AppearancePayloadValidator.IsValidMonitorAppearancePayload(in appearance);
    }

    public static bool TryParseOptionalPresetConfig(ReadOnlySpan<byte> payload, out RoundlyConfigSnapshot? cfg)
    {
        cfg = null;
        if (payload.IsEmpty)
        {
            return true;
        }
        if (!TryParseConfig(payload, out RoundlyConfigSnapshot parsed))
        {
            return false;
        }
        cfg = parsed;
        return true;
    }
}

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
        if (!IpcProtocolValidator.TryParseConfig(resp.Payload, out var cfg))
        {
            string msg = resp.Payload.Length != expectedSize
                ? StringsService.Format("Ipc_InvalidConfigSizeFormat", resp.Payload.Length, expectedSize)
                : StringsService.Get("Ipc_InvalidHeader");
            return new IpcResult<RoundlyConfigSnapshot>(false, false, default, msg);
        }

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
        if (!IpcProtocolValidator.TryParseStatus(resp.Payload, out var status))
        {
            string msg = resp.Payload.Length != expectedSize
                ? StringsService.Format("Ipc_InvalidStatusSizeFormat", resp.Payload.Length, expectedSize)
                : StringsService.Get("Ipc_InvalidHeader");
            return new IpcResult<RoundlyStatusSnapshot>(false, false, default, msg);
        }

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

        if (!IpcProtocolValidator.TryParseOptionalPresetConfig(resp.Payload, out var updated))
        {
            return new IpcResult<RoundlyConfigSnapshot?>(
                false,
                false,
                null,
                StringsService.Format("Ipc_InvalidConfigSizeFormat", resp.Payload.Length, Unsafe.SizeOf<RoundlyConfigSnapshot>()));
        }

        return new IpcResult<RoundlyConfigSnapshot?>(true, false, updated, StringsService.Get("Ipc_PresetApplied"));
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
        if (!IpcProtocolValidator.TryParseAppearance(resp.Payload, out var appearance))
        {
            string msg = resp.Payload.Length != expectedSize
                ? StringsService.Format("Ipc_InvalidAppearanceSizeFormat", resp.Payload.Length, expectedSize)
                : StringsService.Get("Ipc_InvalidAppearancePayload");
            return new IpcResult<RoundlyMonitorAppearancePayload>(false, false, default, msg);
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
            if (!IpcProtocolValidator.IsExpectedResponseHeader(in respHeader, RoundlyIpcMsgType.Ack) &&
                (RoundlyIpcMsgType)respHeader.Type != RoundlyIpcMsgType.Error)
            {
                IsConnected = false;
                LastError = StringsService.Get("Ipc_InvalidHeader");
                return new RawResponse(false, false, RoundlyIpcMsgType.Error, Array.Empty<byte>(), LastError);
            }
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
                if (errText.Length > IpcProtocolValidator.MaxErrorTextChars)
                {
                    errText = errText[..IpcProtocolValidator.MaxErrorTextChars];
                }
                LastError = errText;
                return new RawResponse(false, false, respType, respPayload, errText);
            }
            if (respType != RoundlyIpcMsgType.Ack)
            {
                IsConnected = false;
                LastError = StringsService.Get("Ipc_InvalidHeader");
                return new RawResponse(false, false, respType, Array.Empty<byte>(), LastError);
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
