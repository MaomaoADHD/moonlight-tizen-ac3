using System.Diagnostics;
using System.Security.Cryptography.X509Certificates;
using System.Text;
using Apps2Samsung.Certificate;

namespace MoonlightTizenInstaller.Core.Certificates;

/// <summary>
/// Mirrors a usable Moonlight signing profile into the per-user Apps2Samsung certificate store.
/// Apps2Samsung reads author.p12, distributor.p12 and password.txt directly from each profile.
/// Only those three files are copied; Moonlight's CSR and response artefacts remain private.
/// </summary>
public static class Apps2SamsungCertificateSync
{
    public static Apps2SamsungCertificateSyncResult Sync(CertificateProfile profile)
    {
        ArgumentNullException.ThrowIfNull(profile);

        var appData = Environment.GetFolderPath(Environment.SpecialFolder.ApplicationData);
        if (string.IsNullOrWhiteSpace(appData))
            return new(Apps2SamsungCertificateSyncState.NotDetected);

        // Apps2Samsung creates this per-user data directory on first run. Its location is
        // %APPDATA%\Apps2Samsung on Windows and ~/.config/Apps2Samsung on macOS/Linux.
        // Do not create it: its absence means there is no existing Apps2Samsung user profile.
        var appDataDirectory = Path.Combine(appData, "Apps2Samsung");
        if (!Directory.Exists(appDataDirectory))
            return new(Apps2SamsungCertificateSyncState.NotDetected);

        try
        {
            var sourceDirectory = Path.GetFullPath(profile.ProfileDir);
            var sourceAuthor = Path.Combine(sourceDirectory, "author.p12");
            var sourceDistributor = Path.Combine(sourceDirectory, "distributor.p12");
            if (!File.Exists(sourceAuthor) || !File.Exists(sourceDistributor))
                throw new FileNotFoundException("The Moonlight signing profile is incomplete.");

            var sourceThumbprint = ReadThumbprint(sourceAuthor, profile.Password);
            var certificateRoot = Path.Combine(appDataDirectory, "Certificate");
            var destination = Path.Combine(certificateRoot, profile.ProfileName);
            var destinationPassword = Path.Combine(destination, "password.txt");

            var sourceDistributorThumbprint = ReadThumbprint(sourceDistributor, profile.Password);
            if (File.Exists(Path.Combine(destination, "author.p12")) &&
                File.Exists(Path.Combine(destination, "distributor.p12")) &&
                File.Exists(destinationPassword))
            {
                try
                {
                    var existingPassword = File.ReadAllText(destinationPassword).Trim();
                    if (!string.IsNullOrEmpty(existingPassword) &&
                        string.Equals(
                            sourceThumbprint,
                            ReadThumbprint(Path.Combine(destination, "author.p12"), existingPassword),
                            StringComparison.OrdinalIgnoreCase) &&
                        string.Equals(
                            sourceDistributorThumbprint,
                            ReadThumbprint(Path.Combine(destination, "distributor.p12"), existingPassword),
                            StringComparison.OrdinalIgnoreCase))
                        return new(Apps2SamsungCertificateSyncState.AlreadyCurrent);
                }
                catch
                {
                    // An unreadable or incomplete Apps2Samsung profile is replaced below.
                }
            }

            Directory.CreateDirectory(certificateRoot);
            var staging = Path.Combine(certificateRoot, $".{profile.ProfileName}.sync-{Guid.NewGuid():N}");
            var backup = Path.Combine(certificateRoot, $".{profile.ProfileName}.backup-{Guid.NewGuid():N}");
            var movedExisting = false;
            try
            {
                Directory.CreateDirectory(staging);
                // These are the only profile files Apps2Samsung needs to discover and use the
                // signing identity. The installer-only CSR and response artefacts stay private.
                File.Copy(sourceAuthor, Path.Combine(staging, "author.p12"));
                File.Copy(sourceDistributor, Path.Combine(staging, "distributor.p12"));

                // Apps2Samsung' certificate loader expects a plaintext password.txt in the
                // profile directory; the Moonlight installer keeps this secret in the OS vault.
                var passwordFile = Path.Combine(staging, "password.txt");
                File.WriteAllText(
                    passwordFile,
                    profile.Password,
                    new UTF8Encoding(encoderShouldEmitUTF8Identifier: false));
                if (!OperatingSystem.IsWindows())
                {
                    try
                    {
                        File.SetUnixFileMode(passwordFile, UnixFileMode.UserRead | UnixFileMode.UserWrite);
                    }
                    catch
                    {
                        // The app-data directory is already user-scoped; file-mode hardening is best effort.
                    }
                }

                // Validate both PKCS#12 files before touching the existing Apps2Samsung profile.
                _ = ReadThumbprint(Path.Combine(staging, "author.p12"), profile.Password);
                _ = ReadThumbprint(Path.Combine(staging, "distributor.p12"), profile.Password);

                if (Directory.Exists(destination))
                {
                    Directory.Move(destination, backup);
                    movedExisting = true;
                }

                Directory.Move(staging, destination);
                if (movedExisting)
                    Directory.Delete(backup, recursive: true);

                return new(Apps2SamsungCertificateSyncState.Synchronized);
            }
            catch
            {
                if (Directory.Exists(destination) && movedExisting)
                    Directory.Delete(destination, recursive: true);
                if (movedExisting && Directory.Exists(backup) && !Directory.Exists(destination))
                    Directory.Move(backup, destination);
                throw;
            }
            finally
            {
                if (Directory.Exists(staging))
                    Directory.Delete(staging, recursive: true);
                if (Directory.Exists(backup))
                    Directory.Delete(backup, recursive: true);
            }
        }
        catch (Exception ex)
        {
            Trace.WriteLine($"[Apps2Samsung] Moonlight certificate synchronization failed: {ex}");
            return new(Apps2SamsungCertificateSyncState.Failed, ex.Message);
        }
    }

    private static string ReadThumbprint(string path, string password)
    {
#pragma warning disable SYSLIB0057
        using var certificate = new X509Certificate2(
            path, password, X509KeyStorageFlags.EphemeralKeySet);
#pragma warning restore SYSLIB0057
        return certificate.Thumbprint
            ?? throw new InvalidOperationException($"Could not read the certificate thumbprint from '{path}'.");
    }
}

public enum Apps2SamsungCertificateSyncState
{
    NotDetected,
    AlreadyCurrent,
    Synchronized,
    Failed
}

public sealed record Apps2SamsungCertificateSyncResult(
    Apps2SamsungCertificateSyncState State,
    string? Error = null);
