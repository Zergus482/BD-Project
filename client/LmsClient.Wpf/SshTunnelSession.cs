using System.IO;
using Renci.SshNet;

namespace LmsClient.Wpf;

/// <summary>Встроенный SSH-клиент и локальный проброс порта (без отдельного окна ssh.exe).</summary>
internal sealed class SshTunnelSession : IDisposable
{
    private SshClient? _client;
    private ForwardedPortLocal? _forward;

    public bool IsActive => _forward is { IsStarted: true };

    public void Dispose()
    {
        StopInternal();
    }

    public void Stop()
    {
        StopInternal();
    }

    private void StopInternal()
    {
        try
        {
            if (_forward is not null)
            {
                if (_forward.IsStarted)
                    _forward.Stop();
                _forward.Dispose();
                _forward = null;
            }
        }
        catch
        {
            /* ignore */
        }

        try
        {
            if (_client is not null)
            {
                if (_client.IsConnected)
                    _client.Disconnect();
                _client.Dispose();
                _client = null;
            }
        }
        catch
        {
            /* ignore */
        }
    }

    /// <summary>
    /// Подключается по SSH и поднимает 127.0.0.1:localPort -&gt; remoteBindHost:remoteLmsPort на стороне сервера.
    /// </summary>
    public void Connect(
        string user,
        string host,
        int sshPort,
        string remoteBindHost,
        int localPort,
        int remoteLmsPort,
        string? password)
    {
        StopInternal();

        user = user.Trim();
        host = host.Trim();
        remoteBindHost = remoteBindHost.Trim();
        if (remoteBindHost.Length == 0)
            remoteBindHost = "127.0.0.1";

        if (string.IsNullOrEmpty(user) || string.IsNullOrEmpty(host))
            throw new InvalidOperationException("Укажите пользователя и хост SSH.");

        var auth = BuildAuthMethods(user, password);
        var conn = new ConnectionInfo(host, sshPort, user, auth) { Timeout = TimeSpan.FromSeconds(45) };

        var client = new SshClient(conn);
        ForwardedPortLocal? forward = null;
        try
        {
            client.Connect();
            forward = new ForwardedPortLocal("127.0.0.1", (uint)localPort, remoteBindHost, (uint)remoteLmsPort);
            client.AddForwardedPort(forward);
            forward.Start();
            _client = client;
            _forward = forward;
        }
        catch
        {
            try
            {
                if (forward is not null)
                {
                    if (forward.IsStarted)
                        forward.Stop();
                    forward.Dispose();
                }
            }
            catch
            {
                /* ignore */
            }

            try
            {
                if (client.IsConnected)
                    client.Disconnect();
                client.Dispose();
            }
            catch
            {
                /* ignore */
            }

            throw;
        }
    }

    private static AuthenticationMethod[] BuildAuthMethods(string user, string? password)
    {
        if (!string.IsNullOrEmpty(password))
            return [new PasswordAuthenticationMethod(user, password)];

        var keys = LoadPrivateKeysWithoutPassphrase();
        if (keys.Length == 0)
            throw new InvalidOperationException(
                "Введите пароль SSH или настройте ключ без пароля в %USERPROFILE%\\.ssh\\ (id_ed25519 / id_rsa).");

        return [new PrivateKeyAuthenticationMethod(user, keys)];
    }

    private static PrivateKeyFile[] LoadPrivateKeysWithoutPassphrase()
    {
        var sshDir = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.UserProfile), ".ssh");
        var list = new List<PrivateKeyFile>();
        foreach (var name in new[] { "id_ed25519", "id_rsa" })
        {
            var path = Path.Combine(sshDir, name);
            if (!File.Exists(path))
                continue;
            try
            {
                list.Add(new PrivateKeyFile(path));
            }
            catch
            {
                /* ключ с паролем или неподдерживаемый формат */
            }
        }

        return list.ToArray();
    }
}
