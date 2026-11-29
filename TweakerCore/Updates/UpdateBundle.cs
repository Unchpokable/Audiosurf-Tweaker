using System;
using System.Collections.Generic;
using System.IO;
using System.IO.Compression;
using System.Linq;
using System.Text.Json;
using System.Text.Json.Serialization;
using System.Threading;

namespace TweakerCore.Updates
{
    public sealed class UpdateBundle
    {
        public const string Name = "update-bundle.json";
        public const string Executable = "TweakerUI.exe";
        internal const string Settings = "TweakerUI.exe.config";
        internal const string SkinPrefix = "Skins/";
        internal const string SkinIndex = "Skins/.update-index.json";

        internal static IReadOnlyList<string> RequiredFiles { get; } = ReadRequiredFiles();

        public int Format { get; set; }
        public string Channel { get; set; }
        public string Build { get; set; }
        public string Commit { get; set; }
        public Dictionary<string, string> Files { get; set; }

        [JsonIgnore]
        public UpdateChannel UpdateChannel => Enum.Parse<UpdateChannel>(Channel);

        [JsonIgnore]
        public bool IsLocal => Commit != null && Build == "local-" + Commit;

        public static UpdateBundle Read(string directory)
        {
            var path = UpdateFiles.Within(directory, Name);
            if (!File.Exists(path))
                return null;

            var bundle = JsonSerializer.Deserialize(File.ReadAllText(path), UpdateJson.Default.UpdateBundle);
            if (bundle == null)
                throw new InvalidDataException("The update bundle manifest is invalid.");

            var validChannel = Enum.TryParse<UpdateChannel>(bundle.Channel, out var channel);
            validChannel = validChannel && bundle.Channel == channel.ToString();

            var validManifest = bundle.Format == 1 && validChannel;
            validManifest = validManifest && bundle.Commit?.Length == 40;
            validManifest = validManifest && bundle.Commit.All(Uri.IsHexDigit);
            validManifest = validManifest && (bundle.IsLocal || UpdateBuild.IsValid(channel, bundle.Build));
            validManifest = validManifest && bundle.Files != null;

            if (!validManifest)
                throw new InvalidDataException("The update bundle manifest is invalid.");

            bundle.Files = new Dictionary<string, string>(bundle.Files, StringComparer.OrdinalIgnoreCase);

            foreach (var (relative, hash) in bundle.Files)
            {
                ValidateEntry(directory, relative);

                if (!UpdateFiles.IsHash(hash))
                    throw new InvalidDataException($"The hash for '{relative}' is invalid.");
            }

            var missing = RequiredFiles.Where(file => !bundle.Files.ContainsKey(file)).ToArray();
            if (missing.Length != 0)
                throw new InvalidDataException("The update is missing required components: " + string.Join(", ", missing));

            return bundle;
        }

        private static string[] ReadRequiredFiles()
        {
            const string resource = "Updates/required-bundle-files.txt";

            using var stream = typeof(UpdateBundle).Assembly.GetManifestResourceStream(resource);
            if (stream == null)
                throw new InvalidOperationException($"Could not load '{resource}'.");

            using var reader = new StreamReader(stream);

            return reader.ReadToEnd().Split('\n', StringSplitOptions.TrimEntries | StringSplitOptions.RemoveEmptyEntries);
        }

        private static string ValidateEntry(string directory, string relative)
        {
            var isMetadata = relative.Equals(Name, StringComparison.OrdinalIgnoreCase)
                || relative.Equals(SkinIndex, StringComparison.OrdinalIgnoreCase);

            var isWorkPath = relative.Equals(UpdateService.WorkFolder, StringComparison.OrdinalIgnoreCase)
                || relative.StartsWith(UpdateService.WorkFolder + "/", StringComparison.OrdinalIgnoreCase);

            var isNestedSkin = relative.StartsWith(SkinPrefix, StringComparison.OrdinalIgnoreCase)
                && relative[SkinPrefix.Length..].Contains('/');

            var isReserved = isMetadata || isWorkPath;
            if (isReserved || isNestedSkin)
                throw new InvalidDataException($"Unexpected update entry '{relative}'.");

            return UpdateFiles.Within(directory, relative);
        }

        internal static UpdateBundle Extract(string archive, string directory, UpdateRelease release, CancellationToken token)
        {
            const string prefix = "TweakerUI/";
            const long maximumExpandedSize = 4L * 1024 * 1024 * 1024;

            Directory.CreateDirectory(directory);
            using var zip = ZipFile.OpenRead(archive);

            var names = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
            long bytes = 0;

            foreach (var entry in zip.Entries)
            {
                token.ThrowIfCancellationRequested();

                if (entry.FullName == prefix)
                    continue;

                if (!entry.FullName.StartsWith(prefix, StringComparison.Ordinal))
                    throw new InvalidDataException("The ZIP must contain the TweakerUI bundle.");

                var relative = entry.FullName[prefix.Length..];
                if (relative.EndsWith('/'))
                {
                    ValidateEntry(directory, relative[..^1]);
                    continue;
                }

                var path = relative == Name ? UpdateFiles.Within(directory, relative) : ValidateEntry(directory, relative);
                if (!names.Add(relative) || entry.Length > maximumExpandedSize - bytes)
                    throw new InvalidDataException("The ZIP contains duplicate or oversized entries.");

                bytes += entry.Length;
                Directory.CreateDirectory(Path.GetDirectoryName(path));
                entry.ExtractToFile(path);

                if (new FileInfo(path).Length != entry.Length)
                    throw new InvalidDataException($"The length of '{relative}' differs from the ZIP inventory.");
            }

            var bundle = Read(directory);
            var matches = bundle != null && !bundle.IsLocal;
            matches = matches && bundle.UpdateChannel == release.Channel;
            matches = matches && bundle.Build == release.Build;

            if (!matches)
                throw new InvalidDataException("The ZIP is for a different build.");

            names.Remove(Name);
            if (!names.SetEquals(bundle.Files.Keys))
                throw new InvalidDataException("The files in the ZIP differ from the bundle manifest.");

            foreach (var (relative, hash) in bundle.Files)
            {
                token.ThrowIfCancellationRequested();

                var path = UpdateFiles.Within(directory, relative);
                var actual = UpdateFiles.Hash(path);
                if (!UpdateFiles.SameHash(hash, actual))
                    throw new InvalidDataException($"The checksum for '{relative}' is incorrect.");
            }

            return bundle;
        }
    }

    [JsonSourceGenerationOptions(PropertyNamingPolicy = JsonKnownNamingPolicy.CamelCase)]
    [JsonSerializable(typeof(UpdateBundle))]
    [JsonSerializable(typeof(UpdateJournal))]
    [JsonSerializable(typeof(Dictionary<string, InstalledSkin>))]
    internal partial class UpdateJson : JsonSerializerContext;
}
