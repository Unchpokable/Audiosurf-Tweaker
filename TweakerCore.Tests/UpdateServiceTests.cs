using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.IO.Compression;
using System.Linq;
using System.Net;
using System.Net.Http;
using System.Security.Cryptography;
using System.Text.Json;
using System.Threading;
using System.Threading.Tasks;

using NUnit.Framework;

using TweakerCore.Updates;

namespace TweakerCore.Tests
{
    [TestFixture]
    public class UpdateServiceTests
    {
        private const string Skin = "Skins/example.askin2";
        private const string Variant = "Skins/example (bundled).askin2";
        private const string Missing = "Skins/missing.tasp";

        private string _root;
        private string _installed;
        private UpdateService _service;

        [SetUp]
        public void SetUp()
        {
            _root = Path.Combine(Path.GetTempPath(), "TweakerUpdateTests", Guid.NewGuid().ToString("N"));
            _installed = Path.Combine(_root, "installed");
            _service = new UpdateService(_installed);

            WriteBundle(_installed, "v1.0.0");
        }

        [TearDown]
        public void TearDown() => Directory.Delete(_root, true);

        [TestCase(true)]
        [TestCase(false)]
        public async Task UpdatePreservesEditsAndAsksBeforeRestoringMissingSkins(bool restore)
        {
            Write(_installed, Skin, "personal changes");
            Write(_installed, UpdateBundle.Settings, "local preferences");
            Write(_installed, "DevTools/Sources/custom.lua", "my project");
            File.Delete(Path.Combine(_installed, Missing));

            await Stage("v1.0.1");

            var preview = _service.Preview();
            Assert.That(preview.MissingSkins, Is.EqualTo(new[] { Missing }));
            Assert.That(preview.PreservedSkins, Is.EqualTo(new[] { Skin }));

            _service.Queue(restore ? preview.MissingSkins : Array.Empty<string>());
            _service.VerifyWorker();
            _service.ApplyOrRecover();

            Assert.That(_service.ReadResult().Build, Is.EqualTo("v1.0.1"));
            Assert.That(_service.ReadResult().Error, Is.Null);
            Assert.That(Read(Skin), Is.EqualTo("personal changes"));
            Assert.That(Read(Variant), Is.EqualTo("v1.0.1"));
            Assert.That(File.Exists(Path.Combine(_installed, Missing)), Is.EqualTo(restore));
            Assert.That(Read(UpdateBundle.Settings), Is.EqualTo("local preferences"));
            Assert.That(Read("DevTools/Sources/custom.lua"), Is.EqualTo("my project"));

            var index = JsonSerializer.Deserialize(Read(UpdateBundle.SkinIndex), UpdateJson.Default.DictionaryStringInstalledSkin);
            var variantHash = UpdateFiles.Hash(Path.Combine(_installed, Variant));
            Assert.That(index[Skin], Is.EqualTo(new InstalledSkin(Variant, variantHash, true)));

            await Stage("v1.0.2");
            _service.Queue(Array.Empty<string>());
            _service.ApplyOrRecover();

            Assert.That(Read(Variant), Is.EqualTo("v1.0.2"));
            Assert.That(File.Exists(Path.Combine(_installed, "Skins/example (bundled 2).askin2")), Is.False);
        }

        [Test]
        public async Task ChangesAfterConsentAbortBeforeAnyFilesAreReplaced()
        {
            await Stage("v1.0.1");
            _service.Queue(Array.Empty<string>());

            Write(_installed, Skin, "just edited");

            _service.ApplyOrRecover();

            Assert.That(_service.ReadResult().Error, Does.Contain("changed after"));
            Assert.That(Read(Skin), Is.EqualTo("just edited"));
            Assert.That(UpdateBundle.Read(_installed).Build, Is.EqualTo("v1.0.0"));
        }

        [Test]
        public async Task InterruptedUpdateRestoresTheOldInstallation()
        {
            await Stage("v1.0.1");
            _service.Queue(Array.Empty<string>());

            var work = Path.Combine(_installed, UpdateService.WorkFolder);
            var path = Path.Combine(work, "transaction.json");
            var journal = JsonSerializer.Deserialize(File.ReadAllText(path), UpdateJson.Default.UpdateJournal);

            foreach (var change in journal.Changes.Where(change => change.Before != null))
                Write(work, "backup/" + change.Target, Read(change.Target));

            journal.State = "applying";
            File.WriteAllText(path, JsonSerializer.Serialize(journal, UpdateJson.Default.UpdateJournal));

            Write(_installed, UpdateBundle.Executable, "v1.0.1");

            _service.ApplyOrRecover();

            Assert.That(_service.ReadResult().Error, Does.Contain("interrupted"));
            Assert.That(Read(UpdateBundle.Executable), Is.EqualTo("v1.0.0"));
            Assert.That(UpdateBundle.Read(_installed).Build, Is.EqualTo("v1.0.0"));
        }

        [Test]
        public void RejectsArchivePathsThatEscapeThePackage()
        {
            var archive = Path.Combine(_root, "unsafe.zip");

            using (var zip = ZipFile.Open(archive, ZipArchiveMode.Create))
                zip.CreateEntry("TweakerUI/../unexpected.txt");

            Assert.Throws<InvalidDataException>(() =>
                UpdateBundle.Extract(archive, Path.Combine(_root, "stage"), Release("v1.0.1"), CancellationToken.None));
            Assert.That(File.Exists(Path.Combine(_root, "unexpected.txt")), Is.False);
        }

        [Test]
        public async Task WaitingForInstallLockAcquiresItAfterThePreviousHolderReleases()
        {
            using var held = _service.AcquireInstallLock();
            var release = Task.Run(async () =>
            {
                await Task.Delay(150);
                held.Dispose();
            });

            var timer = Stopwatch.StartNew();
            using var acquired = _service.AcquireInstallLock(TimeSpan.FromSeconds(5));

            Assert.That(timer.ElapsedMilliseconds, Is.GreaterThanOrEqualTo(100));
            await release;
        }

        [Test]
        public void WaitingForInstallLockTimesOutWhileTheLockIsStillHeld()
        {
            using var held = _service.AcquireInstallLock();
            var timer = Stopwatch.StartNew();

            var error = Assert.Throws<IOException>(() =>
                _service.AcquireInstallLock(TimeSpan.FromMilliseconds(250)));

            Assert.That(timer.ElapsedMilliseconds, Is.GreaterThanOrEqualTo(250));
            Assert.That(error.Message, Does.Contain("install.lock"));
        }

        [Test]
        public void AcquireInstallLockWithoutTimeoutDoesNotWait()
        {
            using var held = _service.AcquireInstallLock();
            var timer = Stopwatch.StartNew();

            Assert.Throws<IOException>(() => _service.AcquireInstallLock());

            Assert.That(timer.ElapsedMilliseconds, Is.LessThan(1000));
        }

        [Test]
        public void ComparesVersionsWithinTheirOwnChannel()
        {
            var installed = UpdateBundle.Read(_installed);

            Assert.That(UpdateService.IsAvailable(installed, Release("v1.0.0")), Is.False);
            Assert.That(UpdateService.IsAvailable(installed, Release("v0.9.9")), Is.False);
            Assert.That(UpdateService.IsAvailable(installed, Release("v1.0.10")), Is.True);

            var nightly = new UpdateRelease(UpdateChannel.Nightly, "nightly-20261121-4", null, 1);
            Assert.That(UpdateService.IsAvailable(installed, nightly), Is.True);
            Assert.That(UpdateBuild.Compare(UpdateChannel.Nightly, "nightly-20261121-10", "nightly-20261121-9"), Is.GreaterThan(0));
        }

        [Test]
        public async Task LocalBundleCanInstallNightlyAndPreserveLocalChanges()
        {
            var localBuild = "local-" + new string('0', 40);
            WriteBundle(_installed, localBuild, UpdateChannel.Nightly);
            Write(_installed, Skin, "personal changes");

            var installed = UpdateBundle.Read(_installed);
            var nightly = Release("nightly-20261130-7", UpdateChannel.Nightly);

            Assert.That(installed.IsLocal, Is.True);
            Assert.That(installed.UpdateChannel, Is.EqualTo(UpdateChannel.Nightly));
            Assert.That(UpdateService.IsAvailable(installed, nightly), Is.True);
            Assert.That(UpdateService.IsAvailable(installed, Release("v1.0.0")), Is.True);

            await Stage(nightly.Build, nightly.Channel);
            _service.Queue(Array.Empty<string>());
            _service.ApplyOrRecover();

            var updated = UpdateBundle.Read(_installed);

            Assert.That(updated.IsLocal, Is.False);
            Assert.That(updated.Build, Is.EqualTo(nightly.Build));
            Assert.That(UpdateService.IsAvailable(updated, nightly), Is.False);
            Assert.That(Read(Skin), Is.EqualTo("personal changes"));
            Assert.That(Read(Variant), Is.EqualTo(nightly.Build));
        }

        [Test]
        public void RejectsLocalBundlesAsPublishedUpdates()
        {
            var localBuild = "local-" + new string('0', 40);
            var source = Path.Combine(_root, "local", "TweakerUI");
            var archive = Path.Combine(_root, "local.zip");

            WriteBundle(source, localBuild, UpdateChannel.Nightly);
            ZipFile.CreateFromDirectory(Path.GetDirectoryName(source), archive);

            var release = Release(localBuild, UpdateChannel.Nightly);

            Assert.Throws<InvalidDataException>(() =>
                UpdateBundle.Extract(archive, Path.Combine(_root, "stage"), release, CancellationToken.None));
        }

        [TestCase("TweakerNative.dll")]
        [TestCase("av_libglesv2.dll")]
        [TestCase("libHarfBuzzSharp.dll")]
        [TestCase("libSkiaSharp.dll")]
        [TestCase("DevTools/Binaries/twllink.exe")]
        public void BundleRequiresAllPublishedBinaries(string file)
        {
            var bundle = UpdateBundle.Read(_installed);
            bundle.Files.Remove(file);

            Write(_installed, UpdateBundle.Name, JsonSerializer.Serialize(bundle, UpdateJson.Default.UpdateBundle));

            var error = Assert.Throws<InvalidDataException>(() => UpdateBundle.Read(_installed));
            Assert.That(error.Message, Does.Contain(file));
        }

        [Test]
        public async Task GitHubDownloadsTheRenamedZipFromTheNewestEligibleNightly()
        {
            var bytes = new byte[] { 1, 2, 3 };
            var digest = Convert.ToHexString(SHA256.HashData(bytes));
            var archive = Path.Combine(_root, "download.zip");

            const string zipName = "Windows-x64-full.ZIP";
            const string assetRoot = "https://github.com/Audiosurf-Tweaker/Audiosurf-Tweaker-Nightly/releases/download";

            object Asset(int run, string name) => new
            {
                name,
                size = bytes.Length,
                digest = "sha256:" + digest,
                state = "uploaded",
                browser_download_url = $"{assetRoot}/nightly-20261121-{run}/{name}"
            };

            static object ReleaseWithAssets(int run, bool experimental, params object[] assets) => new
            {
                tag_name = "nightly-20261121-" + run,
                prerelease = experimental,
                draft = false,
                assets
            };

            var releases = new[]
            {
                ReleaseWithAssets(13, false, Asset(13, zipName), Asset(13, "other.zip"), Asset(13, "update-release.json")),
                ReleaseWithAssets(11, false, Asset(11, zipName)),
                ReleaseWithAssets(12, true, Asset(12, zipName), Asset(12, "update-release.json")),
                ReleaseWithAssets(9, false, Asset(9, zipName), Asset(9, "update-release.json")),
                ReleaseWithAssets(10, false, Asset(10, zipName), Asset(10, "update-release.json"))
            };

            var download = new Uri($"{assetRoot}/nightly-20261121-10/{zipName}");

            using var http = new HttpClient(new ReleaseFeed(JsonSerializer.Serialize(releases), download, bytes));
            var provider = new GitHubUpdateProvider(http);

            var release = await provider.FindLatestAsync(UpdateChannel.Nightly, CancellationToken.None);
            Assert.That(release.Build, Is.EqualTo("nightly-20261121-10"));

            await provider.DownloadAsync(release, archive, null, CancellationToken.None);
            await provider.VerifyAsync(release, archive, CancellationToken.None);

            File.WriteAllBytes(archive, new byte[] { 3, 2, 1 });
            Assert.ThrowsAsync<InvalidDataException>(() => provider.VerifyAsync(release, archive, CancellationToken.None));
        }

        private sealed class ReleaseFeed(string json, Uri download, byte[] bytes) : HttpMessageHandler
        {
            protected override Task<HttpResponseMessage> SendAsync(HttpRequestMessage request, CancellationToken cancellationToken)
            {
                if (request.RequestUri.Host == "api.github.com")
                    return Task.FromResult(new HttpResponseMessage(HttpStatusCode.OK) { Content = new StringContent(json) });

                if (request.RequestUri == download)
                    return Task.FromResult(new HttpResponseMessage(HttpStatusCode.OK) { Content = new ByteArrayContent(bytes) });

                return Task.FromResult(new HttpResponseMessage(HttpStatusCode.NotFound));
            }
        }

        private async Task Stage(string build, UpdateChannel channel = UpdateChannel.Stable)
        {
            var source = Path.Combine(_root, build, "TweakerUI");
            var archive = Path.Combine(_root, build + ".zip");

            WriteBundle(source, build, channel);
            ZipFile.CreateFromDirectory(Path.GetDirectoryName(source), archive);

            await _service.DownloadAsync(new LocalProvider(archive), Release(build, channel), null, CancellationToken.None);
        }

        private static UpdateRelease Release(string version, UpdateChannel channel = UpdateChannel.Stable) =>
            new(channel, version, null, 1);

        private static void WriteBundle(string directory, string version, UpdateChannel channel = UpdateChannel.Stable)
        {
            var files = new Dictionary<string, string>();
            var bundlePaths = UpdateBundle.RequiredFiles.Concat(new[] { Skin, Missing, UpdateBundle.Settings });

            foreach (var path in bundlePaths)
            {
                Write(directory, path, version);
                files[path] = UpdateFiles.Hash(Path.Combine(directory, path));
            }

            var manifest = new UpdateBundle
            {
                Format = 1,
                Channel = channel.ToString(),
                Build = version,
                Commit = new string('0', 40),
                Files = files
            };

            Write(directory, UpdateBundle.Name, JsonSerializer.Serialize(manifest, UpdateJson.Default.UpdateBundle));
        }

        private static void Write(string directory, string relative, string contents)
        {
            var path = Path.Combine(directory, relative);
            Directory.CreateDirectory(Path.GetDirectoryName(path));

            File.WriteAllText(path, contents);
        }

        private string Read(string path) => File.ReadAllText(Path.Combine(_installed, path));

        private sealed class LocalProvider(string archive) : IUpdateProvider
        {
            public Task<UpdateRelease> FindLatestAsync(UpdateChannel channel, CancellationToken token) =>
                throw new NotSupportedException();

            public Task DownloadAsync(UpdateRelease release, string destination, IProgress<long> progress, CancellationToken token)
            {
                File.Copy(archive, destination);

                return Task.CompletedTask;
            }

            public Task VerifyAsync(UpdateRelease release, string destination, CancellationToken token) => Task.CompletedTask;
        }
    }
}
