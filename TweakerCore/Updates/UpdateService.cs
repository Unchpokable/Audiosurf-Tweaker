using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.Linq;
using System.Text.Json;
using System.Threading;
using System.Threading.Tasks;

namespace TweakerCore.Updates
{
    public sealed record UpdatePreview(IReadOnlyList<string> MissingSkins, IReadOnlyList<string> PreservedSkins);

    internal sealed record InstalledSkin(string Path, string Sha256, bool UserModified);

    internal sealed record UpdateChange(string Target, string Source, string Before, string After);

    internal sealed class UpdateJournal
    {
        public string Build { get; set; }
        public string State { get; set; }
        public string Error { get; set; }
        public List<UpdateChange> Changes { get; set; }
    }

    public sealed class UpdateService(string directory)
    {
        internal const string WorkFolder = ".update";
        private const string Package = "package";
        private const string Pending = "pending";
        private const string Applying = "applying";
        private const string Done = "done";
        private const string Failed = "failed";

        private string Work => UpdateFiles.Within(directory, WorkFolder);
        private string PackageRoot => UpdateFiles.Within(Work, Package);
        private string JournalPath => UpdateFiles.Within(Work, "transaction.json");

        public string WorkerPath => UpdateFiles.Within(PackageRoot, UpdateBundle.Executable);
        public bool HasPendingUpdate => ReadJournal()?.State is Pending or Applying;

        public IDisposable AcquireInstallLock() => AcquireInstallLock(TimeSpan.Zero);

        public IDisposable AcquireInstallLock(TimeSpan timeout)
        {
            if (timeout < TimeSpan.Zero)
                throw new ArgumentOutOfRangeException(nameof(timeout));

            Directory.CreateDirectory(Work);

            var path = UpdateFiles.Within(Work, "install.lock");
            var timer = Stopwatch.StartNew();

            while (true)
            {
                try
                {
                    return new FileStream(path, FileMode.OpenOrCreate, FileAccess.ReadWrite, FileShare.None);
                }
                catch (IOException error) when (IsSharingViolation(error) && timer.Elapsed < timeout)
                {
                    Thread.Sleep(100);
                }
            }
        }

        private static bool IsSharingViolation(IOException error) =>
            error.HResult == unchecked((int)0x80070020) || error.HResult == unchecked((int)0x80070021);

        public void VerifyWorker()
        {
            var journal = ReadJournal();
            if (journal == null)
                throw new InvalidOperationException("There is no pending update.");

            var manifest = UpdateFiles.Within(PackageRoot, UpdateBundle.Name);
            var expected = journal.Changes.Single(change => change.Target == UpdateBundle.Name);
            var manifestHash = UpdateFiles.Hash(manifest);
            if (!UpdateFiles.SameHash(manifestHash, expected.After))
                throw new InvalidDataException("The staged bundle manifest changed.");

            var bundle = UpdateBundle.Read(PackageRoot);
            var workerHash = UpdateFiles.Hash(WorkerPath);
            if (!UpdateFiles.SameHash(workerHash, bundle.Files[UpdateBundle.Executable]))
                throw new InvalidDataException("The staged update worker changed.");
        }

        public static bool IsAvailable(UpdateBundle installed, UpdateRelease release)
        {
            if (installed == null || release == null)
                return false;

            if (installed.IsLocal)
                return true;

            return release.Channel != installed.UpdateChannel
                || UpdateBuild.Compare(release.Channel, release.Build, installed.Build) > 0;
        }

        public async Task DownloadAsync(IUpdateProvider provider, UpdateRelease release, IProgress<long> progress,
            CancellationToken cancellationToken)
        {
            Directory.CreateDirectory(Work);

            if (HasPendingUpdate)
                throw new InvalidOperationException("An update is already pending.");

            CleanFinishedFiles();
            var archive = UpdateFiles.Within(Work, "download.zip");

            try
            {
                await provider.DownloadAsync(release, archive, progress, cancellationToken).ConfigureAwait(false);
                await provider.VerifyAsync(release, archive, cancellationToken).ConfigureAwait(false);

                await Task.Run(() => UpdateBundle.Extract(archive, PackageRoot, release, cancellationToken),
                    cancellationToken).ConfigureAwait(false);
            }
            finally
            {
                File.Delete(archive);
            }
        }

        public UpdatePreview Preview() => Plan(new HashSet<string>(), CancellationToken.None).Preview;

        public void Queue(IEnumerable<string> restoreMissingSkins, CancellationToken cancellationToken = default)
        {
            if (HasPendingUpdate)
                throw new InvalidOperationException("An update is already pending.");

            var restore = restoreMissingSkins.ToHashSet(StringComparer.OrdinalIgnoreCase);
            var (journal, _, skins) = Plan(restore, cancellationToken);

            var index = UpdateFiles.Within(Work, "skins.json");
            UpdateFiles.WriteAtomically(index, JsonSerializer.Serialize(skins, UpdateJson.Default.DictionaryStringInstalledSkin));
            AddChange(journal, UpdateBundle.SkinIndex, "skins.json", UpdateFiles.Hash(index));

            var bundle = UpdateFiles.Within(PackageRoot, UpdateBundle.Name);
            AddChange(journal, UpdateBundle.Name, Package + "/" + UpdateBundle.Name, UpdateFiles.Hash(bundle));

            cancellationToken.ThrowIfCancellationRequested();
            SaveJournal(journal);
        }

        private (UpdateJournal Journal, UpdatePreview Preview, Dictionary<string, InstalledSkin> Skins) Plan(
            HashSet<string> restore, CancellationToken cancellationToken)
        {
            var current = UpdateBundle.Read(directory);
            if (current == null)
                throw new InvalidDataException("This installation has no build manifest.");

            var next = UpdateBundle.Read(PackageRoot);
            if (next == null)
                throw new InvalidDataException("The download has no build manifest.");

            var journal = new UpdateJournal { Build = next.Build, State = Pending, Changes = new List<UpdateChange>() };
            var missing = new List<string>();
            var preserved = new List<string>();

            var skins = ReadSkins(current);
            var occupied = new HashSet<string>(next.Files.Keys, StringComparer.OrdinalIgnoreCase);
            occupied.UnionWith(skins.Values.Select(skin => skin.Path));

            foreach (var (relative, hash) in next.Files)
            {
                cancellationToken.ThrowIfCancellationRequested();

                if (relative.StartsWith(UpdateBundle.SkinPrefix, StringComparison.OrdinalIgnoreCase))
                {
                    PlanSkin(relative, hash, skins, occupied, restore, missing, preserved, journal);
                    continue;
                }

                var existing = HashAtDestination(relative);
                var isSettings = relative.Equals(UpdateBundle.Settings, StringComparison.OrdinalIgnoreCase);
                if (isSettings && existing != null)
                    continue;

                current.Files.TryGetValue(relative, out var previous);
                if (UpdateFiles.IsUserFile(existing, hash, previous))
                    throw new IOException($"'{relative}' differs from the installed bundle. Move the local copy before updating.");

                AddChange(journal, relative, Package + "/" + relative, hash, existing);
            }

            foreach (var (relative, hash) in current.Files)
            {
                if (next.Files.ContainsKey(relative))
                    continue;

                var isSkin = relative.StartsWith(UpdateBundle.SkinPrefix, StringComparison.OrdinalIgnoreCase);
                var isSettings = relative.Equals(UpdateBundle.Settings, StringComparison.OrdinalIgnoreCase);
                if (isSkin || isSettings)
                    continue;

                if (UpdateFiles.SameHash(HashAtDestination(relative), hash))
                    AddChange(journal, relative, null, null, hash);
            }

            foreach (var (relative, skin) in skins.ToArray())
            {
                if (next.Files.ContainsKey(relative))
                    continue;

                var actual = HashAtDestination(skin.Path);
                if (actual == null || UpdateFiles.SameHash(actual, skin.Sha256))
                {
                    AddChange(journal, skin.Path, null, null, actual);

                    if (!skin.UserModified)
                        skins.Remove(relative);
                }
                else
                {
                    skins[relative] = skin with { UserModified = true };
                }
            }

            return (journal, new UpdatePreview(missing, preserved), skins);
        }

        private void PlanSkin(string relative, string hash, Dictionary<string, InstalledSkin> skins,
            HashSet<string> occupied, HashSet<string> restore, List<string> missing, List<string> preserved, UpdateJournal journal)
        {
            skins.TryGetValue(relative, out var previous);
            var destination = previous?.Path ?? relative;

            var actual = HashAtDestination(destination);
            var original = HashAtDestination(relative);
            var modified = previous?.UserModified == true;

            // The old generated name may have become a real filename in a later bundle.
            var isSibling = !destination.Equals(relative, StringComparison.OrdinalIgnoreCase);
            var reserved = isSibling && File.Exists(UpdateFiles.Within(PackageRoot, destination));

            var hasUserEdit = UpdateFiles.IsUserFile(actual, hash, previous?.Sha256);
            if (reserved || hasUserEdit)
            {
                modified |= !reserved;
                preserved.Add(destination);

                for (var number = 1; ; number++)
                {
                    destination = UpdateFiles.SiblingName(relative, number);

                    if (occupied.Contains(destination) || Directory.Exists(UpdateFiles.Within(directory, destination)))
                        continue;

                    actual = HashAtDestination(destination);
                    if (actual == null || UpdateFiles.SameHash(actual, hash))
                        break;
                }

                occupied.Add(destination);
            }

            var wasInstalled = previous != null && destination == previous.Path;
            if (wasInstalled && actual == null)
            {
                missing.Add(destination);

                if (!restore.Contains(destination))
                    return;
            }

            AddChange(journal, destination, Package + "/" + relative, hash, actual);

            var keptOriginal = destination != relative && original != null;
            skins[relative] = new InstalledSkin(destination, hash, modified || keptOriginal);
        }

        private Dictionary<string, InstalledSkin> ReadSkins(UpdateBundle bundle)
        {
            var index = UpdateFiles.Within(directory, UpdateBundle.SkinIndex);
            if (!File.Exists(index))
            {
                return bundle.Files.Where(file => file.Key.StartsWith(UpdateBundle.SkinPrefix, StringComparison.OrdinalIgnoreCase))
                    .ToDictionary(file => file.Key, file => new InstalledSkin(file.Key, file.Value, false), StringComparer.OrdinalIgnoreCase);
            }

            var loaded = JsonSerializer.Deserialize(File.ReadAllText(index), UpdateJson.Default.DictionaryStringInstalledSkin);
            if (loaded == null)
                throw new InvalidDataException("The skin installation index is invalid.");

            var destinations = new HashSet<string>(StringComparer.OrdinalIgnoreCase);

            foreach (var (relative, skin) in loaded)
            {
                var validEntry = IsSkinPath(relative) && skin != null;
                validEntry = validEntry && IsSkinPath(skin.Path);
                validEntry = validEntry && UpdateFiles.IsHash(skin.Sha256);
                validEntry = validEntry && destinations.Add(skin.Path);

                if (!validEntry)
                    throw new InvalidDataException("The skin installation index is invalid.");

                UpdateFiles.Within(directory, relative);
                UpdateFiles.Within(directory, skin.Path);
            }

            return new Dictionary<string, InstalledSkin>(loaded, StringComparer.OrdinalIgnoreCase);
        }

        private static bool IsSkinPath(string path)
        {
            var hasSkinPrefix = path?.StartsWith(UpdateBundle.SkinPrefix, StringComparison.OrdinalIgnoreCase) == true;
            if (!hasSkinPrefix || path.Equals(UpdateBundle.SkinIndex, StringComparison.OrdinalIgnoreCase))
                return false;

            return !path[UpdateBundle.SkinPrefix.Length..].Contains('/');
        }

        private string HashAtDestination(string relative)
        {
            var path = UpdateFiles.Within(directory, relative);
            if (Directory.Exists(path))
                throw new IOException($"A folder occupies '{relative}'.");

            return UpdateFiles.HashIfExists(path);
        }

        private void AddChange(UpdateJournal journal, string path, string source, string hash) =>
            AddChange(journal, path, source, hash, HashAtDestination(path));

        private static void AddChange(UpdateJournal journal, string path, string source, string hash, string before)
        {
            if (!UpdateFiles.SameHash(hash, before))
                journal.Changes.Add(new UpdateChange(path, source, before, hash));
        }

        public void ApplyOrRecover()
        {
            var journal = ReadJournal();
            if (journal?.State is not (Pending or Applying))
                return;

            var recovering = journal.State == Applying;

            try
            {
                if (recovering)
                    throw new IOException("The previous update was interrupted.");

                foreach (var change in journal.Changes)
                {
                    var targetHash = HashAtDestination(change.Target);
                    var unchanged = UpdateFiles.SameHash(targetHash, change.Before);

                    if (unchanged && change.Source != null)
                    {
                        var source = UpdateFiles.Within(Work, change.Source);
                        unchanged = UpdateFiles.SameHash(UpdateFiles.Hash(source), change.After);
                    }

                    if (!unchanged)
                        throw new IOException($"'{change.Target}' changed after the update was prepared.");

                    if (change.Before != null)
                    {
                        UpdateFiles.CopyOver(UpdateFiles.Within(directory, change.Target), BackupPath(change));
                    }
                }

                journal.State = Applying;
                SaveJournal(journal);

                foreach (var change in journal.Changes)
                    ApplyChange(change, change.Source == null ? null : UpdateFiles.Within(Work, change.Source));

                journal.State = Done;
                SaveJournal(journal);
            }
            catch (Exception error) when (error is IOException or UnauthorizedAccessException)
            {
                if (ReadJournal()?.State == Applying)
                {
                    foreach (var change in Enumerable.Reverse(journal.Changes))
                    {
                        var actual = HashAtDestination(change.Target);
                        if (UpdateFiles.SameHash(actual, change.Before))
                            continue;

                        if (!UpdateFiles.SameHash(actual, change.After))
                            throw new IOException($"Could not recover '{change.Target}' because it changed.", error);

                        ApplyChange(change, change.Before == null ? null : BackupPath(change));
                    }
                }

                journal.State = Failed;
                journal.Error = error.Message;
                SaveJournal(journal);
            }
        }

        private string BackupPath(UpdateChange change) => UpdateFiles.Within(Work, "backup/" + change.Target);

        private void ApplyChange(UpdateChange change, string source)
        {
            var target = UpdateFiles.Within(directory, change.Target);

            if (source == null)
                File.Delete(target);
            else
                UpdateFiles.CopyOver(source, target);
        }

        private UpdateJournal ReadJournal()
        {
            return File.Exists(JournalPath)
                ? JsonSerializer.Deserialize(File.ReadAllText(JournalPath), UpdateJson.Default.UpdateJournal)
                : null;
        }

        private void SaveJournal(UpdateJournal journal) =>
            UpdateFiles.WriteAtomically(JournalPath, JsonSerializer.Serialize(journal, UpdateJson.Default.UpdateJournal));

        public (string Build, string Error) ReadResult()
        {
            var journal = ReadJournal();

            return journal?.State is Done or Failed ? (journal.Build, journal.Error) : (null, null);
        }

        public void CleanFinishedFiles()
        {
            if (HasPendingUpdate)
                return;

            File.Delete(JournalPath);
            File.Delete(UpdateFiles.Within(Work, "download.zip"));
            File.Delete(UpdateFiles.Within(Work, "skins.json"));

            foreach (var name in new[] { Package, "backup" })
            {
                var path = UpdateFiles.Within(Work, name);
                if (Directory.Exists(path))
                    Directory.Delete(path, true);
            }
        }
    }
}
