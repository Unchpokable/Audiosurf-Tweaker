using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Text;

namespace TweakerCore.Scripting
{
    /// <summary>
    /// engine\TweakerStuff\Config\scripts.cfg records disabled scripts, SHA-256 approvals and run order. The plugin owns this
    /// file (TweakerPlugin/src/lua/lua_config.cxx): it reads it once at start and rewrites it on every toggle
    /// in the overlay. The host writes it only while the game is not running - then there is no plugin to
    /// ask, and nothing that could read the file halfway through (Docs/Internal/script-manager.md
    /// §8.4). Checking that is the caller's job, as with PluginInstallation.
    ///
    /// Reading follows the plugin exactly: <c>script.&lt;file&gt;=0|false|off</c> disables the script, anything
    /// else means nothing, and names compare case-sensitively - the plugin keys a script by the file name as
    /// the directory listing spells it.
    ///
    /// The host edits the affected script and approval lines or the order, preserving comments and other keys.
    /// A complete snapshot is written through a temporary file. Both readers prefer the committed pending
    /// snapshot while Windows prevents the final replacement of scripts.cfg.
    /// </summary>
    public sealed class ScriptsConfig
    {
        public const string FileName = "scripts.cfg";
        public const string PendingFileName = FileName + ".pending";
        public const string ConfigFolderName = "Config";

        private const string ScriptKeyPrefix = "script.";
        private const string ApprovalKeyPrefix = "approval.";
        private const string OrderKey = "order";

        // Word for word what the plugin writes above its order= lines (lua_config.cxx, save), so a file the host wrote
        // and one the plugin wrote read the same.
        private static readonly string[] OrderHeader =
        {
            "# The order scripts run in, top first. Set by dragging rows in the Scripts tab;",
            "# scripts not listed run after these, by file name."
        };

        private static readonly string[] Header =
        {
            "# Disabled scripts and approvals for individual versions of scripts."
        };

        private readonly string _path;
        private readonly List<string> _lines;

        private ScriptsConfig(string path, List<string> lines)
        {
            _path = path;
            _lines = lines;
        }

        public static string PathFor(string engineDirectory)
        {
            return Path.Combine(engineDirectory, PluginInstall.PluginInstallation.StuffFolderName, ConfigFolderName, FileName);
        }

        /// <summary>A missing file is the normal first run: every script enabled.</summary>
        public static ScriptsConfig Load(string engineDirectory)
        {
            var path = PathFor(engineDirectory);
            var pending = Path.Combine(Path.GetDirectoryName(path), PendingFileName);
            List<string> lines;
            try
            {
                lines = File.ReadAllLines(pending, new UTF8Encoding(false)).ToList();
            }
            catch (Exception exception) when (exception is FileNotFoundException || exception is DirectoryNotFoundException)
            {
                lines = File.Exists(path) ? File.ReadAllLines(path, new UTF8Encoding(false)).ToList() : new List<string>();
            }
            return new ScriptsConfig(path, lines);
        }

        public bool IsEnabled(string scriptFileName)
        {
            return !_lines.Any(line => Parse(line, out var name, out var value) && name == scriptFileName && Disables(value));
        }

        /// <summary>Null for no record, empty for an invalid or ambiguous record.</summary>
        public string Approval(string scriptFileName)
        {
            string hash = null;
            foreach (var line in _lines)
            {
                if (!ParseApproval(line, out var name, out var value) || name != scriptFileName)
                    continue;
                if (hash != null || !ScriptSnapshot.IsSha256(value))
                    return "";
                hash = value;
            }
            return hash;
        }

        /// <summary>Names with an approval entry, including entries that need to be revoked.</summary>
        public IEnumerable<string> ApprovedFiles => _lines
            .Select(line => ParseApproval(line, out var name, out _) ? name : null)
            .Where(name => name != null).Distinct(StringComparer.Ordinal);

        /// <summary>
        /// Clears stale or disabled approvals and switches off enabled scripts with restricted metadata
        /// until their current bytes have been approved.
        /// </summary>
        public bool NeedsRevocation(string file, ScriptSnapshot snapshot)
        {
            var enabled = IsEnabled(file);
            var saved = Approval(file);
            var restricted = snapshot.Header.Dangerous || snapshot.Header.RequirementError != null;
            var matches = restricted && saved != null && saved == snapshot.Hash;
            var staleApproval = saved != null && (!enabled || !matches);
            var enabledWithoutApproval = enabled && restricted && !matches;
            return staleApproval || enabledWithoutApproval;
        }

        /// <summary>The file names this config switches off, in file order.</summary>
        public IReadOnlyList<string> Disabled
        {
            get
            {
                var result = new List<string>();
                foreach (var line in _lines)
                {
                    if (Parse(line, out var name, out var value) && Disables(value) && !result.Contains(name))
                        result.Add(name);
                }
                return result;
            }
        }

        /// <summary>Changes the config in memory; <see cref="Save"/> writes it.</summary>
        public void SetEnabled(string scriptFileName, bool enabled, string approvedHash = null)
        {
            if (approvedHash != null && (!enabled || !ScriptSnapshot.IsSha256(approvedHash)))
                throw new ArgumentException("Approval requires enabling a script with its SHA-256.", nameof(approvedHash));

            _lines.RemoveAll(line => ParseApproval(line, out var name, out _) && name == scriptFileName);
            if (enabled)
            {
                _lines.RemoveAll(line => Parse(line, out var name, out _) && name == scriptFileName);
                if (approvedHash != null)
                {
                    if (_lines.Count == 0)
                        _lines.AddRange(Header);
                    _lines.Add(ApprovalKeyPrefix + Uri.EscapeDataString(scriptFileName) + "=" + approvedHash);
                }
                return;
            }

            if (!IsEnabled(scriptFileName))
                return;
            if (_lines.Count == 0)
                _lines.AddRange(Header);

            // After the last script line, so the list stays together above the engine.* block the plugin writes.
            var at = _lines.FindLastIndex(line => Parse(line, out _, out _));
            _lines.Insert(at < 0 ? LastHeaderComment() + 1 : at + 1, ScriptKeyPrefix + scriptFileName + "=0");
        }

        /// <summary>
        /// The run order the user set (Docs/Internal/script-coexistence.md §3): the <c>order=</c> lines, top
        /// first, read the way the plugin reads them - an empty value is skipped, a name given twice keeps its first
        /// place. Empty until somebody reordered: then the order is by file name (<see cref="ScriptOrder.Arrange"/>).
        /// </summary>
        public IReadOnlyList<string> Order
        {
            get
            {
                var result = new List<string>();
                foreach (var line in _lines)
                {
                    if (ParseOrder(line, out var name) && !result.Contains(name))
                        result.Add(name);
                }
                return result;
            }
        }

        /// <summary>
        /// Replaces the order in memory; <see cref="Save"/> writes it. The new lines go where the old ones were, so
        /// the plugin's comment above them stays with them; a file that had none gets the plugin's block at the end.
        /// </summary>
        public void SetOrder(IEnumerable<string> fileNames)
        {
            var at = _lines.FindIndex(line => ParseOrder(line, out _));
            _lines.RemoveAll(line => ParseOrder(line, out _));

            var block = fileNames.Select(name => OrderKey + "=" + name).ToList();
            if (block.Count == 0)
                return;

            if (at < 0)
            {
                if (_lines.Count == 0)
                    _lines.AddRange(Header);
                _lines.Add("");
                _lines.AddRange(OrderHeader);
                at = _lines.Count;
            }

            _lines.InsertRange(Math.Min(at, _lines.Count), block);
        }

        public void Save()
        {
            Directory.CreateDirectory(Path.GetDirectoryName(_path));
            var text = new StringBuilder();
            foreach (var line in _lines)
                text.Append(line).Append('\n');
            var temporary = _path + "." + Guid.NewGuid().ToString("N") + ".tmp";
            var pending = Path.Combine(Path.GetDirectoryName(_path), PendingFileName);
            try
            {
                File.WriteAllText(temporary, text.ToString(), new UTF8Encoding(false));
                File.Move(temporary, pending, overwrite: true);
            }
            finally
            {
                File.Delete(temporary);
            }

            try
            {
                File.Move(pending, _path, overwrite: true);
            }
            catch (Exception exception) when (exception is IOException || exception is UnauthorizedAccessException)
            {
                // The committed snapshot remains readable even when the destination is locked.
            }
        }

        /// <summary>Where a first script line goes when there is none: after the leading comment block.</summary>
        private int LastHeaderComment()
        {
            var last = -1;
            for (var i = 0; i < _lines.Count && _lines[i].TrimStart().StartsWith('#'); i++)
                last = i;
            return last;
        }

        /// <summary>The plugin's reading of one line: trimmed, <c>#</c> comments, <c>key=value</c>, both halves trimmed.</summary>
        private static bool Parse(string line, out string name, out string value)
        {
            name = null;
            value = null;

            var text = line.AsSpan().Trim(" \t\r");
            if (text.IsEmpty || text[0] == '#')
                return false;

            // This parser handles only script.* keys, whose file names can contain '='.
            var eq = text.LastIndexOf('=');
            if (eq < 0)
                return false;

            var key = text.Slice(0, eq).Trim(" \t\r");
            if (!key.StartsWith(ScriptKeyPrefix, StringComparison.Ordinal) || key.Length == ScriptKeyPrefix.Length)
                return false;

            name = key.Slice(ScriptKeyPrefix.Length).ToString();
            value = text.Slice(eq + 1).Trim(" \t\r").ToString();
            return true;
        }

        private static bool ParseApproval(string line, out string name, out string hash)
        {
            name = null;
            hash = null;

            var text = line.AsSpan().Trim(" \t\r");
            var eq = text.IndexOf('=');
            if (eq < 0)
                return false;
            var key = text.Slice(0, eq).Trim(" \t\r");
            if (!key.StartsWith(ApprovalKeyPrefix, StringComparison.Ordinal) || key.Length == ApprovalKeyPrefix.Length)
                return false;

            name = Uri.UnescapeDataString(key.Slice(ApprovalKeyPrefix.Length).ToString());
            if (!name.EndsWith(".lua", StringComparison.Ordinal) || name.AsSpan().IndexOfAny("<>:\"/\\|?*") >= 0
                || name.Any(ch => ch < 32))
                return false;

            hash = text.Slice(eq + 1).Trim(" \t\r").ToString();
            return true;
        }

        /// <summary>One <c>order=&lt;file&gt;</c> line, read like <see cref="Parse"/>. An empty name is not an order line.</summary>
        private static bool ParseOrder(string line, out string name)
        {
            name = null;

            var text = line.AsSpan().Trim(" \t\r");
            if (text.IsEmpty || text[0] == '#')
                return false;

            var eq = text.IndexOf('=');
            if (eq < 0 || !text.Slice(0, eq).Trim(" \t\r").SequenceEqual(OrderKey))
                return false;

            var value = text.Slice(eq + 1).Trim(" \t\r");
            if (value.IsEmpty)
                return false;

            name = value.ToString();
            return true;
        }

        private static bool Disables(string value)
        {
            return value == "0" || value == "false" || value == "off";
        }
    }
}
