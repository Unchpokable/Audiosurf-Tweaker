using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;

using TweakerCore.Scripting;
using TweakerCore.Skyboxes;
using TweakerCore.Updates;

namespace TweakerCore.PluginInstall
{
    internal static class PluginContent
    {
        private static readonly StringComparer PathComparer = StringComparer.OrdinalIgnoreCase;

        internal static string GroupFor(string path)
        {
            var isScriptPath = path.StartsWith(PluginInstallation.ScriptsRelativeFolder, StringComparison.OrdinalIgnoreCase);
            isScriptPath = isScriptPath && !path[PluginInstallation.ScriptsRelativeFolder.Length..].Contains('/');

            if (isScriptPath)
            {
                if (path.EndsWith(".lua.map", StringComparison.OrdinalIgnoreCase))
                    return path[..^4];

                if (path.EndsWith(".lua", StringComparison.OrdinalIgnoreCase))
                    return path;
            }

            if (path.StartsWith(SkyPaths.SkyboxesRelativeFolder, StringComparison.OrdinalIgnoreCase))
            {
                var name = path[SkyPaths.SkyboxesRelativeFolder.Length..].Split('/')[0];
                if (name.EndsWith(".sky", StringComparison.OrdinalIgnoreCase))
                    return SkyPaths.SkyboxesRelativeFolder + name;
            }

            return null;
        }

        internal sealed record Group(string Key, string Destination, string Released, bool UpstreamChanged,
            Dictionary<string, string> Incoming, Dictionary<string, string> Actual, string[] Missing);

        internal static IEnumerable<Group> Plan(string engine, string payload, PluginDeployManifest manifest, IEnumerable<string> shipped)
        {
            var groups = shipped.Where(path => GroupFor(path) != null)
                .GroupBy(GroupFor, StringComparer.OrdinalIgnoreCase)
                .ToArray();

            var reserved = new HashSet<string>(groups.Select(group => group.Key), StringComparer.OrdinalIgnoreCase);
            reserved.UnionWith(manifest.Variants.Values);

            foreach (var group in groups)
            {
                var key = group.Key;
                var source = group.ToDictionary(path => path, path => UpdateFiles.Hash(UpdateFiles.Within(payload, path)),
                    StringComparer.OrdinalIgnoreCase);

                var destination = manifest.Variants.GetValueOrDefault(key) ?? key;
                var actual = ReadGroup(engine, destination);
                var incoming = Rebase(source, key, destination);

                var indexed = manifest.Files.Where(file => PathComparer.Equals(GroupFor(file.Key), destination))
                    .ToDictionary(file => file.Key, file => file.Value?.Sha256, PathComparer);

                var upstreamChanged = incoming.Count != indexed.Count || incoming.Any(file =>
                    !UpdateFiles.SameHash(file.Value, indexed.GetValueOrDefault(file.Key)));

                var isVariant = !destination.Equals(key, StringComparison.OrdinalIgnoreCase);
                var replacedByNewGroup = isVariant
                    && groups.Any(other => other.Key.Equals(destination, StringComparison.OrdinalIgnoreCase));

                var installedPath = UpdateFiles.Within(engine, destination);
                var incomingIsFile = incoming.ContainsKey(destination);
                var isScript = key.EndsWith(".lua", StringComparison.OrdinalIgnoreCase);
                var directoryConflict = Directory.Exists(installedPath) && incomingIsFile;
                var fileConflict = !directoryConflict && File.Exists(installedPath);
                fileConflict = fileConflict && !incomingIsFile && !isScript;

                var shapeConflict = directoryConflict || fileConflict;
                var userChange = actual.Any(file => UpdateFiles.IsUserFile(file.Value, incoming.GetValueOrDefault(file.Key),
                    manifest.Files.GetValueOrDefault(file.Key)?.Sha256));

                string released = null;
                var needsSibling = replacedByNewGroup || shapeConflict;

                if (needsSibling || userChange)
                {
                    released = destination;

                    for (var number = 1; ; number++)
                    {
                        destination = UpdateFiles.SiblingName(key, number);

                        if (reserved.Contains(destination) || ReadGroup(engine, destination).Count != 0)
                            continue;

                        if (!Directory.Exists(UpdateFiles.Within(engine, destination)))
                            break;
                    }

                    reserved.Add(destination);
                    actual = ReadGroup(engine, destination);
                    incoming = Rebase(source, key, destination);
                }

                var missing = incoming.Keys.Where(path => manifest.Files.ContainsKey(path) && !actual.ContainsKey(path)).ToArray();

                yield return new Group(key, destination, released, upstreamChanged, incoming, actual, missing);
            }
        }

        private static Dictionary<string, string> Rebase(Dictionary<string, string> hashes, string source, string target) =>
            hashes.ToDictionary(file => target + file.Key[source.Length..], file => file.Value, StringComparer.OrdinalIgnoreCase);

        private static Dictionary<string, string> ReadGroup(string engine, string group)
        {
            var result = new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase);
            var path = UpdateFiles.Within(engine, group);

            if (File.Exists(path))
                result.Add(group, UpdateFiles.Hash(path));

            if (group.EndsWith(".lua", StringComparison.OrdinalIgnoreCase))
            {
                var map = UpdateFiles.Within(engine, group + ".map");
                if (File.Exists(map))
                    result.Add(group + ".map", UpdateFiles.Hash(map));
            }
            else if (Directory.Exists(path))
            {
                foreach (var file in Directory.EnumerateFiles(path, "*", new EnumerationOptions
                {
                    RecurseSubdirectories = true,
                    AttributesToSkip = FileAttributes.ReparsePoint,
                }))
                {
                    var relative = Path.GetRelativePath(engine, file).Replace(Path.DirectorySeparatorChar, '/');
                    result.Add(relative, UpdateFiles.Hash(file));
                }
            }

            return result;
        }

        internal static bool HasChanges(Group group)
        {
            if (group.Missing.Length != 0)
                return false;

            if (group.Released != null && !group.UpstreamChanged)
                return false;

            return group.Actual.Count != group.Incoming.Count || group.Incoming.Any(file =>
                !UpdateFiles.SameHash(file.Value, group.Actual.GetValueOrDefault(file.Key)));
        }

        internal static void Install(string engine, string payload, Group group, PluginDeployManifest manifest,
            HashSet<string> retained, bool restoreMissing, PluginInstallReport report)
        {
            retained.UnionWith(group.Incoming.Keys);

            if (!restoreMissing && group.Missing.Length != 0)
            {
                retained.UnionWith(group.Actual.Keys);
                report.SkippedDeleted.AddRange(group.Missing);

                return;
            }

            if (group.Released != null && group.Key.EndsWith(".lua", StringComparison.OrdinalIgnoreCase))
            {
                var settings = ScriptsConfig.Load(engine);
                settings.SetEnabled(Path.GetFileName(group.Destination), false);
                settings.Save();
            }

            var changes = group.Incoming.Where(file => !UpdateFiles.SameHash(file.Value, group.Actual.GetValueOrDefault(file.Key)))
                .Select(file => file.Key)
                .Concat(group.Actual.Keys.Where(path => !group.Incoming.ContainsKey(path)))
                .ToArray();

            ApplyGroup(engine, payload, group, changes);

            foreach (var (path, hash) in group.Incoming)
            {
                if (!group.Actual.ContainsKey(path))
                    report.Added.Add(path);
                else if (!UpdateFiles.SameHash(group.Actual[path], hash))
                    report.Updated.Add(path);

                manifest.Set(path, hash);
            }

            foreach (var path in group.Actual.Keys.Where(path => !group.Incoming.ContainsKey(path)))
            {
                manifest.Remove(path);
                report.Removed.Add(path);
            }

            if (group.Released != null)
            {
                foreach (var path in manifest.Files.Keys.Where(path =>
                    string.Equals(GroupFor(path), group.Released, StringComparison.OrdinalIgnoreCase)).ToArray())
                    manifest.Remove(path);
                manifest.Variants[group.Key] = group.Destination;
                report.InstalledAlongside.Add(new PluginContentVariant(group.Released, group.Destination));
            }
        }

        private static void ApplyGroup(string engine, string payload, Group group, string[] changes)
        {
            if (changes.Length == 0)
                return;

            var backup = Path.Combine(engine, PluginInstallation.StuffFolderName, ".deploy-" + Guid.NewGuid().ToString("N"));
            var applied = new Stack<string>();
            var recovered = true;

            try
            {
                foreach (var path in changes)
                {
                    var destination = UpdateFiles.Within(engine, path);
                    var actualHash = UpdateFiles.HashIfExists(destination);
                    var plannedHash = group.Actual.GetValueOrDefault(path);

                    if (!UpdateFiles.SameHash(actualHash, plannedHash))
                        throw new IOException($"'{path}' changed while the plugin update was being prepared.");

                    if (group.Actual.ContainsKey(path))
                        UpdateFiles.CopyOver(destination, UpdateFiles.Within(backup, path));
                }

                foreach (var path in changes)
                {
                    var destination = UpdateFiles.Within(engine, path);

                    if (group.Incoming.ContainsKey(path))
                    {
                        var relativeSource = group.Key + path[group.Destination.Length..];
                        var source = UpdateFiles.Within(payload, relativeSource);
                        UpdateFiles.CopyOver(source, destination);
                    }
                    else
                    {
                        File.Delete(destination);
                    }

                    applied.Push(path);
                }
            }
            catch (Exception error) when (error is IOException or UnauthorizedAccessException)
            {
                recovered = false;

                while (applied.TryPop(out var path))
                {
                    var destination = UpdateFiles.Within(engine, path);

                    if (group.Actual.ContainsKey(path))
                        UpdateFiles.CopyOver(UpdateFiles.Within(backup, path), destination);
                    else
                        File.Delete(destination);
                }

                recovered = true;
                throw;
            }
            finally
            {
                if (recovered && Directory.Exists(backup))
                {
                    try
                    {
                        Directory.Delete(backup, true);
                    }
                    catch (IOException)
                    {
                    }
                    catch (UnauthorizedAccessException)
                    {
                    }
                }
            }
        }

        internal static bool UserModified(string engine, string group, PluginDeployManifest manifest) =>
            ReadGroup(engine, group).Any(file =>
                !UpdateFiles.SameHash(file.Value, manifest.Files.GetValueOrDefault(file.Key)?.Sha256));
    }
}
