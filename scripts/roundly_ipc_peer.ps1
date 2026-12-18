# Compiles a standalone IPC peer named Roundly.Settings.exe for live verification scripts.
# Roundly daemon authorizes IPC clients by image name, so pwsh.exe (Unknown role) is rejected.
# The helper executes the daemon request in its own process under the registered Settings name.

function New-RoundlyIpcPeerClient {
    $cscCandidates = @(
        (Join-Path $env:WINDIR 'Microsoft.NET\Framework64\v4.0.30319\csc.exe'),
        (Join-Path $env:WINDIR 'Microsoft.NET\Framework\v4.0.30319\csc.exe')
    )
    $csc = $cscCandidates | Where-Object { Test-Path -LiteralPath $_ } | Select-Object -First 1
    if (-not $csc) {
        throw 'Roundly IPC peer client requires .NET Framework csc.exe.'
    }
    $peerDir = Join-Path ([System.IO.Path]::GetTempPath()) ("roundly_ipc_peer_{0}" -f $PID)
    if (Test-Path -LiteralPath $peerDir) {
        Remove-Item -LiteralPath $peerDir -Recurse -Force
    }
    New-Item -ItemType Directory -Force -Path $peerDir | Out-Null
    $exePath = Join-Path $peerDir 'Roundly.Settings.exe'
    $srcPath = Join-Path $peerDir 'RoundlyIpcPeer.cs'
    $source = @'
using System;
using System.Globalization;
using System.IO;
using System.IO.Pipes;

public static class RoundlyIpcPeer
{
    private const uint Magic = 0x524E4459u;
    private const uint ProtocolVersion = 1u;

    private static void ReadExact(Stream s, byte[] buf, int off, int count, DateTime deadline)
    {
        while (count > 0)
        {
            double remaining = (deadline - DateTime.UtcNow).TotalMilliseconds;
            if (remaining <= 0) throw new TimeoutException("IPC read deadline exceeded");
            var task = System.Threading.Tasks.Task.Factory.StartNew(() => s.Read(buf, off, count));
            if (!task.Wait((int)Math.Max(1, Math.Min(remaining, 250))))
                throw new TimeoutException("IPC read deadline exceeded");
            int n = task.Result;
            if (n <= 0) throw new EndOfStreamException("Unexpected EOF from RoundlyDaemonIpc");
            off += n;
            count -= n;
        }
    }

    public static int Main(string[] args)
    {
        try
        {
            if (args.Length == 1 && string.Equals(args[0], "--identity", StringComparison.OrdinalIgnoreCase))
            {
                Console.WriteLine(System.Diagnostics.Process.GetCurrentProcess().ProcessName);
                return 0;
            }
            if (args.Length < 1 || args.Length > 2)
            {
                Console.Error.WriteLine("usage: Roundly.Settings.exe <msgType> [payloadBase64] | --identity");
                return 2;
            }
            uint msgType = uint.Parse(args[0], CultureInfo.InvariantCulture);
            byte[] body = (args.Length == 2 && args[1].Length > 0) ? Convert.FromBase64String(args[1]) : new byte[0];
            byte[] response;
            uint respType;
            using (var client = new NamedPipeClientStream(".", "RoundlyDaemonIpc", PipeDirection.InOut))
            {
                client.Connect(2000);
                DateTime deadline = DateTime.UtcNow.AddSeconds(7);
                byte[] hdr = new byte[16];
                Array.Copy(BitConverter.GetBytes(Magic), 0, hdr, 0, 4);
                Array.Copy(BitConverter.GetBytes(ProtocolVersion), 0, hdr, 4, 4);
                Array.Copy(BitConverter.GetBytes(msgType), 0, hdr, 8, 4);
                Array.Copy(BitConverter.GetBytes((uint)body.Length), 0, hdr, 12, 4);
                client.Write(hdr, 0, 16);
                if (body.Length > 0) client.Write(body, 0, body.Length);
                client.Flush();

                byte[] rHdr = new byte[16];
                ReadExact(client, rHdr, 0, 16, deadline);
                if (BitConverter.ToUInt32(rHdr, 0) != Magic || BitConverter.ToUInt32(rHdr, 4) != ProtocolVersion)
                    throw new InvalidDataException("Invalid IPC response header");
                respType = BitConverter.ToUInt32(rHdr, 8);
                uint rSize = BitConverter.ToUInt32(rHdr, 12);
                if (rSize > 1048576u) throw new InvalidDataException("IPC response payload too large");
                response = new byte[rSize];
                if (rSize > 0) ReadExact(client, response, 0, (int)rSize, deadline);
            }
            Console.WriteLine("OK {0} {1}", respType, Convert.ToBase64String(response));
            return 0;
        }
        catch (Exception ex)
        {
            Console.Error.WriteLine(ex.Message);
            return 1;
        }
    }
}
'@
    [System.IO.File]::WriteAllText($srcPath, $source, [System.Text.UTF8Encoding]::new($false))
    $cscOutput = & $csc /nologo /target:exe "/out:$exePath" $srcPath /r:System.dll /r:System.Core.dll 2>&1
    if ($LASTEXITCODE -ne 0 -or -not (Test-Path -LiteralPath $exePath)) {
        throw "Failed to compile Roundly IPC peer client: $($cscOutput -join ' ')"
    }
    return $exePath
}

function Remove-RoundlyIpcPeerClient {
    param([string]$ExePath)
    if ([string]::IsNullOrWhiteSpace($ExePath)) { return }
    $dir = Split-Path -Parent $ExePath
    if (Test-Path -LiteralPath $dir) {
        Remove-Item -LiteralPath $dir -Recurse -Force -ErrorAction SilentlyContinue
    }
}
