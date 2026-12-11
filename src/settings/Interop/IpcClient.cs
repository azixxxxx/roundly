using System.Buffers.Binary;
using System.IO.Pipes;
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using System.Text;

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
        return new IpcResult(true, false, "Соединение с roundlyd активно");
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
                $"Неверный размер конфигурации от roundlyd: {resp.Payload.Length} B (ожидалось {expectedSize} B)");
        }

        var cfg = NativeStructs.FromBytes<RoundlyConfigSnapshot>(resp.Payload);
        return new IpcResult<RoundlyConfigSnapshot>(true, false, cfg, "Конфигурация загружена");
    }

    public async Task<IpcResult> SetConfigAsync(RoundlyConfigSnapshot config, CancellationToken cancellationToken = default)
    {
        config.ProtocolVersion = RoundlyProtocol.ProtocolVersion;
        byte[] payload = NativeStructs.ToBytes(in config);
        var resp = await SendRequestAsync(RoundlyIpcMsgType.SetConfig, payload, cancellationToken);
        return new IpcResult(resp.Success, resp.IsOffline, resp.Success ? "Настройки применены" : resp.Message);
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
                $"Неверный размер статуса от roundlyd: {resp.Payload.Length} B (ожидалось {expectedSize} B)");
        }

        var status = NativeStructs.FromBytes<RoundlyStatusSnapshot>(resp.Payload);
        return new IpcResult<RoundlyStatusSnapshot>(true, false, status, "Статус обновлён");
    }

    public async Task<IpcResult> ResetTaskbarAsync(CancellationToken cancellationToken = default)
    {
        var resp = await SendRequestAsync(RoundlyIpcMsgType.ResetTaskbar, ReadOnlyMemory<byte>.Empty, cancellationToken);
        return new IpcResult(resp.Success, resp.IsOffline, resp.Success ? "Панель задач сброшена" : resp.Message);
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
            return new IpcResult<RoundlyConfigSnapshot?>(true, false, updated, "Пресет применён");
        }

        return new IpcResult<RoundlyConfigSnapshot?>(true, false, null, "Пресет применён");
    }

    public async Task<IpcResult> ExitSafeModeAsync(CancellationToken cancellationToken = default)
    {
        var resp = await SendRequestAsync(RoundlyIpcMsgType.ExitSafeMode, ReadOnlyMemory<byte>.Empty, cancellationToken);
        return new IpcResult(resp.Success, resp.IsOffline, resp.Success ? "Безопасный режим отключён" : resp.Message);
    }

    private readonly record struct RawResponse(bool Success, bool IsOffline, RoundlyIpcMsgType MsgType, byte[] Payload, string Message);

    private async Task<RawResponse> SendRequestAsync(
        RoundlyIpcMsgType msgType,
        ReadOnlyMemory<byte> payload,
        CancellationToken cancellationToken)
    {
        if ((uint)payload.Length > RoundlyProtocol.MaxIpcPayloadBytes)
        {
            return new RawResponse(false, false, RoundlyIpcMsgType.Error, Array.Empty<byte>(), "Слишком большой размер IPC-пакета");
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
                LastError = "Служба roundlyd не запущена (оффлайн-режим)";
                return new RawResponse(false, true, RoundlyIpcMsgType.Error, Array.Empty<byte>(), LastError);
            }
            catch (IOException)
            {
                IsConnected = false;
                LastError = "Канал roundlyd недоступен (оффлайн-режим)";
                return new RawResponse(false, true, RoundlyIpcMsgType.Error, Array.Empty<byte>(), LastError);
            }
            catch (UnauthorizedAccessException)
            {
                IsConnected = false;
                LastError = "Нет прав доступа к каналу roundlyd";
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
                LastError = "Обрыв соединения при чтении заголовка ответа roundlyd";
                return new RawResponse(false, true, RoundlyIpcMsgType.Error, Array.Empty<byte>(), LastError);
            }

            var respHeader = NativeStructs.FromBytes<RoundlyIpcHeader>(respHeaderBytes);
            if (respHeader.Magic != RoundlyProtocol.IpcMagic ||
                respHeader.Version != RoundlyProtocol.ProtocolVersion ||
                respHeader.PayloadSize > RoundlyProtocol.MaxIpcPayloadBytes)
            {
                IsConnected = false;
                LastError = "Некорректный заголовок ответа IPC от roundlyd";
                return new RawResponse(false, false, RoundlyIpcMsgType.Error, Array.Empty<byte>(), LastError);
            }

            byte[] respPayload = respHeader.PayloadSize > 0
                ? new byte[respHeader.PayloadSize]
                : Array.Empty<byte>();

            if (respPayload.Length > 0 && !await ReadExactAsync(pipe, respPayload, ioCts.Token).ConfigureAwait(false))
            {
                IsConnected = false;
                LastError = "Обрыв соединения при чтении тела ответа roundlyd";
                return new RawResponse(false, true, RoundlyIpcMsgType.Error, Array.Empty<byte>(), LastError);
            }

            IsConnected = true;
            LastError = string.Empty;

            var respType = (RoundlyIpcMsgType)respHeader.Type;
            if (respType == RoundlyIpcMsgType.Error)
            {
                string errText = respPayload.Length > 0
                    ? Encoding.UTF8.GetString(respPayload).TrimEnd('\0')
                    : "roundlyd вернул ошибку";
                LastError = errText;
                return new RawResponse(false, false, respType, respPayload, errText);
            }

            return new RawResponse(true, false, respType, respPayload, string.Empty);
        }
        catch (OperationCanceledException) when (!cancellationToken.IsCancellationRequested)
        {
            IsConnected = false;
            LastError = "Таймаут обмена с roundlyd";
            return new RawResponse(false, true, RoundlyIpcMsgType.Error, Array.Empty<byte>(), LastError);
        }
        catch (IOException ex)
        {
            IsConnected = false;
            LastError = $"Ошибка канала roundlyd: {ex.Message}";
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
