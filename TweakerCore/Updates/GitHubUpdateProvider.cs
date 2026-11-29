using System;
using System.IO;
using System.Linq;
using System.Net.Http;
using System.Security.Cryptography;
using System.Text.Json;
using System.Threading;
using System.Threading.Tasks;

namespace TweakerCore.Updates
{
    public sealed class GitHubUpdateProvider(HttpClient http) : IUpdateProvider
    {
        private const string Organization = "Audiosurf-Tweaker";
        public const string ReleaseMarker = "update-release.json";

        private sealed record GitHubRelease(UpdateChannel Channel, string Build, Uri ReleasePage, long Size,
            Uri Download, string Digest) : UpdateRelease(Channel, Build, ReleasePage, Size);

        public async Task<UpdateRelease> FindLatestAsync(UpdateChannel channel, CancellationToken cancellationToken)
        {
            var repo = channel == UpdateChannel.Nightly ? Organization + "-Nightly" : Organization;
            using var request = new HttpRequestMessage(HttpMethod.Get,
                $"https://api.github.com/repos/{Organization}/{repo}/releases?per_page=30");

            request.Headers.UserAgent.ParseAdd("Audiosurf-Tweaker-Updater");
            request.Headers.Accept.ParseAdd("application/vnd.github+json");

            using var response = await http.SendAsync(request, cancellationToken).ConfigureAwait(false);
            response.EnsureSuccessStatusCode();

            await using var content = await response.Content.ReadAsStreamAsync(cancellationToken).ConfigureAwait(false);
            using var json = await JsonDocument.ParseAsync(content, cancellationToken: cancellationToken).ConfigureAwait(false);

            GitHubRelease latest = null;

            foreach (var release in json.RootElement.EnumerateArray())
            {
                var tag = release.GetProperty("tag_name").GetString();
                var isPublished = !release.GetProperty("draft").GetBoolean() && !release.GetProperty("prerelease").GetBoolean();

                if (!isPublished || !UpdateBuild.IsValid(channel, tag))
                    continue;

                if (latest != null && UpdateBuild.Compare(channel, tag, latest.Build) <= 0)
                    continue;

                var assets = release.GetProperty("assets");
                if (!assets.EnumerateArray().Any(asset => IsUploaded(asset, ReleaseMarker)))
                    continue;

                var archives = assets.EnumerateArray().Where(IsUploadedZip).Take(2).ToArray();
                if (archives.Length != 1)
                    continue;

                var archive = archives[0];
                if (!archive.TryGetProperty("digest", out var digestProperty))
                    continue;

                var digest = digestProperty.GetString();
                var size = archive.GetProperty("size").GetInt64();
                var hasSha256 = digest?.StartsWith("sha256:", StringComparison.Ordinal) == true;
                var hasValidDigest = hasSha256 && UpdateFiles.IsHash(digest[7..]);

                if (size <= 0 || !hasValidDigest)
                    continue;

                if (!TryGetDownloadUrl(archive, out var download))
                    continue;

                var page = new Uri($"https://github.com/{Organization}/{repo}/releases/tag/{tag}");
                latest = new GitHubRelease(channel, tag, page, size, download, digest[7..]);
            }

            return latest;
        }

        private static bool IsUploaded(JsonElement asset, string name) =>
            asset.GetProperty("name").GetString() == name && asset.GetProperty("state").GetString() == "uploaded";

        private static bool IsUploadedZip(JsonElement asset)
        {
            var name = asset.GetProperty("name").GetString();
            var hasZipExtension = name?.EndsWith(".zip", StringComparison.OrdinalIgnoreCase) == true;

            return hasZipExtension && asset.GetProperty("state").GetString() == "uploaded";
        }

        private static bool TryGetDownloadUrl(JsonElement asset, out Uri download)
        {
            download = null;

            if (!asset.TryGetProperty("browser_download_url", out var url))
                return false;

            if (!Uri.TryCreate(url.GetString(), UriKind.Absolute, out download))
                return false;

            return download.Scheme == Uri.UriSchemeHttps && download.Host == "github.com";
        }

        public async Task DownloadAsync(UpdateRelease release, string destination, IProgress<long> progress,
            CancellationToken cancellationToken)
        {
            var source = (GitHubRelease)release;

            using var timeout = CancellationTokenSource.CreateLinkedTokenSource(cancellationToken);
            timeout.CancelAfter(TimeSpan.FromMinutes(30));
            var token = timeout.Token;

            using var response = await http.GetAsync(source.Download, HttpCompletionOption.ResponseHeadersRead, token)
                .ConfigureAwait(false);
            response.EnsureSuccessStatusCode();

            await using var input = await response.Content.ReadAsStreamAsync(token).ConfigureAwait(false);
            await using var output = new FileStream(destination, FileMode.CreateNew, FileAccess.Write, FileShare.None,
                128 * 1024, FileOptions.Asynchronous);

            var buffer = new byte[128 * 1024];
            long written = 0;
            int read;

            while ((read = await input.ReadAsync(buffer, token).ConfigureAwait(false)) != 0)
            {
                written += read;
                if (written > source.Size)
                    throw new InvalidDataException("The download exceeds the release asset size.");

                await output.WriteAsync(buffer.AsMemory(0, read), token).ConfigureAwait(false);
                progress?.Report(written);
            }
        }

        public async Task VerifyAsync(UpdateRelease release, string archive, CancellationToken cancellationToken)
        {
            var source = (GitHubRelease)release;

            await using var stream = File.OpenRead(archive);
            if (stream.Length != source.Size)
                throw new InvalidDataException("The downloaded ZIP does not match the GitHub release asset.");

            var hash = await SHA256.HashDataAsync(stream, cancellationToken).ConfigureAwait(false);
            if (!UpdateFiles.SameHash(Convert.ToHexString(hash), source.Digest))
                throw new InvalidDataException("The downloaded ZIP does not match the GitHub release asset.");
        }
    }
}
