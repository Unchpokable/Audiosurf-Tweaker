using System;
using System.Collections.Generic;
using System.IO;
using System.Text.Json;
using System.Text.Json.Serialization;

using TweakerCore.Updates;

namespace TweakerCore.PluginInstall
{
    /// <summary>
    /// One entry of the deployment manifest: the hash of the file <b>as the host wrote it</b>.
    /// </summary>
    public sealed class PluginDeployFile
    {
        [JsonPropertyName("sha256")]
        public string Sha256 { get; set; }
    }

    /// <summary>
    /// engine\TweakerStuff\.deploy.json - the record of what Tweaker itself put into the game folder, and of
    /// the content it put there (Docs/Internal/plugin-offline-mode.md §6.2).
    ///
    /// It is deliberately not an inventory of the folder: a file the user added or a skybox they downloaded is
    /// theirs, never appears here, and is never touched. The hash is what makes "the user edited this shipped
    /// script" distinguishable from "this shipped script is still ours to overwrite".
    /// </summary>
    public sealed class PluginDeployManifest
    {
        public const string FileName = ".deploy.json";

        public static event Action<string, Exception> LoadWarning;

        [JsonPropertyName("plugin_version")]
        public string PluginVersion { get; set; }

        /// <summary>
        /// Keyed by path relative to the engine folder, with '/' separators ("channels/TweakerPlugin.dll").
        /// Compared case-insensitively, like the file system underneath it.
        /// </summary>
        [JsonPropertyName("files")]
        public Dictionary<string, PluginDeployFile> Files { get; set; }
            = new Dictionary<string, PluginDeployFile>(StringComparer.OrdinalIgnoreCase);

        [JsonPropertyName("variants")]
        public Dictionary<string, string> Variants { get; set; } = new(StringComparer.OrdinalIgnoreCase);

        /// <summary>Whether a manifest file was actually read - false for the empty one Load() invents.</summary>
        [JsonIgnore]
        public bool Exists { get; private set; }

        public static string PathFor(string engineDirectory)
        {
            return Path.Combine(engineDirectory, PluginInstallation.StuffFolderName, FileName);
        }

        /// <summary>
        /// A missing or unreadable manifest leaves existing files without recorded ownership.
        /// Read errors and discarded variant entries are reported through <see cref="LoadWarning"/>.
        /// </summary>
        public static PluginDeployManifest Load(string engineDirectory)
        {
            var path = PathFor(engineDirectory);

            PluginDeployManifest loaded;

            try
            {
                loaded = JsonSerializer.Deserialize(File.ReadAllText(path), CoreJsonContext.Default.PluginDeployManifest);
            }
            catch (FileNotFoundException)
            {
                return new PluginDeployManifest();
            }
            catch (DirectoryNotFoundException)
            {
                return new PluginDeployManifest();
            }
            catch (Exception error) when (error is JsonException or IOException or UnauthorizedAccessException)
            {
                LoadWarning?.Invoke($"Could not read deployment manifest '{path}'. Existing files have unknown ownership.", error);
                return new PluginDeployManifest();
            }

            if (loaded == null)
            {
                LoadWarning?.Invoke($"Could not read deployment manifest '{path}'. Existing files have unknown ownership.",
                    new InvalidDataException("Expected a JSON object, found null."));
                return new PluginDeployManifest();
            }

            // Deserialization builds an ordinal dictionary of its own, so the comparer has to be re-applied.
            var files = new Dictionary<string, PluginDeployFile>(StringComparer.OrdinalIgnoreCase);

            foreach (var (relative, file) in loaded.Files ?? new())
            {
                if (files.TryAdd(relative, file))
                    continue;

                LoadWarning?.Invoke($"Could not read deployment manifest '{path}'. Existing files have unknown ownership.",
                    new InvalidDataException($"Multiple file entries use the path '{relative}'."));
                return new PluginDeployManifest();
            }

            loaded.Files = files;
            loaded.Exists = true;

            var variants = new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase);
            var destinations = new HashSet<string>(StringComparer.OrdinalIgnoreCase);

            foreach (var (original, installed) in loaded.Variants ?? new())
            {
                try
                {
                    ValidateVariant(engineDirectory, original, installed);

                    if (variants.ContainsKey(original))
                        throw new InvalidDataException("The original path already has a variant.");

                    if (!destinations.Add(installed))
                        throw new InvalidDataException("The installed path is used by another variant.");

                    variants.Add(original, installed);
                }
                catch (Exception error) when (error is IOException or UnauthorizedAccessException or InvalidDataException)
                {
                    LoadWarning?.Invoke($"Ignoring deployment variant '{original}' → '{installed}' in '{path}'.", error);
                }
            }

            loaded.Variants = variants;

            return loaded;
        }

        private static void ValidateVariant(string engineDirectory, string original, string installed)
        {
            if (original != PluginContent.GroupFor(original))
                throw new InvalidDataException("The original path must name a script or a skybox package.");

            if (installed == null || installed != PluginContent.GroupFor(installed))
                throw new InvalidDataException("The installed path must name a script or a skybox package.");

            UpdateFiles.Within(engineDirectory, original);
            UpdateFiles.Within(engineDirectory, installed);

            var originalDirectory = Path.GetDirectoryName(original);
            var installedDirectory = Path.GetDirectoryName(installed);

            if (!string.Equals(originalDirectory, installedDirectory, StringComparison.OrdinalIgnoreCase))
                throw new InvalidDataException("The variant must be alongside the original.");
        }

        public void Save(string engineDirectory)
        {
            var path = PathFor(engineDirectory);
            Directory.CreateDirectory(Path.GetDirectoryName(path));

            UpdateFiles.WriteAtomically(path, JsonSerializer.Serialize(this, CoreJsonContext.Default.PluginDeployManifest));

            Exists = true;
        }

        public bool TryGetHash(string relativePath, out string sha256)
        {
            sha256 = null;

            if (Files == null || !Files.TryGetValue(relativePath, out var entry))
                return false;

            if (entry == null)
                return false;

            sha256 = entry.Sha256;
            return sha256 != null;
        }

        public void Set(string relativePath, string sha256)
        {
            Files[relativePath] = new PluginDeployFile { Sha256 = sha256 };
        }

        public void Remove(string relativePath)
        {
            Files.Remove(relativePath);
        }
    }
}
