using System;
using System.Globalization;
using System.IO;
using System.Security.Cryptography;
using System.Text;

namespace TweakerCore.Scripting
{
    /// <summary>Capabilities recognized in a script header. Values are also sent by the plugin over IPC.</summary>
    [Flags]
    public enum ScriptRequirements : uint
    {
        None = 0,
        Direct3D = 1u << 0
    }

    /// <summary>A parsed header and the lowercase SHA-256 of the same file bytes. An unreadable file has no hash.</summary>
    public sealed record ScriptSnapshot(ScriptHeader Header, string Hash)
    {
        /// <summary>The first plugin API that checks Direct3D approval before loading a script.</summary>
        public const int Direct3DAdmissionApi = 5;

        internal const string ApprovalRequired = "Direct3D 9 access requires approval for this version of the script.";
        internal const string ApprovalChanged = "The approved script changed. It was switched off.";

        /// <summary>An offline admission error, or null when the snapshot can proceed to approval.</summary>
        public string Problem
        {
            get
            {
                if (Hash == null)
                    return "Cannot read the script file.";
                if (Header.RequirementError != null)
                    return Header.RequirementError;
                if (Header.Dangerous && Header.Api < Direct3DAdmissionApi)
                    return $"@requires {ScriptHeader.Direct3DCapability} needs @api {Direct3DAdmissionApi} or higher.";
                return null;
            }
        }

        /// <summary>Whether the value is a 64-digit lowercase hexadecimal SHA-256.</summary>
        public static bool IsSha256(string hash) =>
            hash?.Length == 64 && hash.AsSpan().IndexOfAnyExcept("0123456789abcdef") < 0;
    }

    /// <summary>
    /// The <c>-- @key value</c> lines at the top of a script, read without running it - a port of the plugin's
    /// <c>read_header</c> (TweakerPlugin/src/lua/lua_script.cxx), and deliberately a faithful one: the Scripts
    /// tab of TweakerUI and the Scripts tab of the overlay must call a script by the same name.
    ///
    /// The quirks that come with that are the plugin's, kept on purpose: scanning stops at the first line that is
    /// neither blank nor a comment. A UTF-8 BOM is skipped for parsing and included in the hash.
    /// </summary>
    public sealed class ScriptHeader
    {
        internal const string Direct3DCapability = "direct3d";

        /// <summary><c>@name</c>, or the file name without .lua when the header does not say.</summary>
        public string Name { get; private set; }

        public string Author { get; private set; } = "";
        public string Version { get; private set; } = "";
        public string Description { get; private set; } = "";

        /// <summary><c>@api</c>: the scripting API the script needs; 0 when it does not say.</summary>
        public int Api { get; private set; }

        /// <summary>Recognized capabilities requested by the header.</summary>
        public ScriptRequirements Requirements { get; private set; }
        /// <summary>Whether running the script requires user approval.</summary>
        public bool Dangerous => Requirements != ScriptRequirements.None;
        /// <summary>The first malformed or unknown capability, or null if every requirement was recognized.</summary>
        public string RequirementError { get; private set; }

        /// <summary>
        /// <c>@bundle</c>, which twllink writes into every script it builds ("twllink 1.1, 17 modules"); empty
        /// for a script written by hand. The plugin does not read it - it is for tools.
        /// </summary>
        public string Bundle { get; private set; } = "";

        /// <summary>Whether twllink built this script from a project.</summary>
        public bool IsBundle => Bundle.Length > 0;

        /// <summary>
        /// Reads the header of the script at <paramref name="path"/>. An unreadable file gives a header with only
        /// the name, which is what the plugin shows for it too.
        /// </summary>
        public static ScriptHeader Read(string path) => ReadSnapshot(path).Header;

        /// <summary>Reads the header and hashes the same bytes, including any UTF-8 BOM.</summary>
        public static ScriptSnapshot ReadSnapshot(string path)
        {
            var header = new ScriptHeader { Name = Path.GetFileNameWithoutExtension(path) };

            byte[] bytes;
            try
            {
                bytes = File.ReadAllBytes(path);
            }
            catch (Exception exception) when (exception is IOException || exception is UnauthorizedAccessException)
            {
                return new ScriptSnapshot(header, null);
            }

            var start = bytes.AsSpan().StartsWith("\uFEFF"u8) ? 3 : 0;
            using var reader = new StringReader(Encoding.UTF8.GetString(bytes.AsSpan(start)));
            while (reader.ReadLine() is { } line && header.Take(line))
            {
            }

            return new ScriptSnapshot(header, Convert.ToHexString(SHA256.HashData(bytes)).ToLowerInvariant());
        }

        /// <summary>One line of the file; false once the header is over.</summary>
        private bool Take(string line)
        {
            var text = line.AsSpan().Trim(" \t\r");
            if (text.IsEmpty)
                return true;
            if (!text.StartsWith("--", StringComparison.Ordinal))
                return false;

            text = text.Slice(2).TrimStart(" \t-");
            if (text.IsEmpty || text[0] != '@')
                return true;
            text = text.Slice(1);

            var space = text.IndexOfAny(' ', '\t');
            var key = space < 0 ? text : text.Slice(0, space);
            var value = space < 0 ? ReadOnlySpan<char>.Empty : text.Slice(space + 1).Trim(" \t");
            if (key.SequenceEqual("requires"))
            {
                if (value.SequenceEqual(Direct3DCapability))
                    Requirements |= ScriptRequirements.Direct3D;
                else
                    RequirementError ??= value.IsEmpty ? "@requires must name a capability" : $"Unknown script capability '{value.ToString()}'";
                return true;
            }

            if (value.IsEmpty)
                return true;

            if (key.SequenceEqual("name"))
                Name = value.ToString();
            else if (key.SequenceEqual("author"))
                Author = value.ToString();
            else if (key.SequenceEqual("version"))
                Version = value.ToString();
            else if (key.SequenceEqual("description"))
                Description = value.ToString();
            else if (key.SequenceEqual("bundle"))
                Bundle = value.ToString();
            else if (key.SequenceEqual("api") && int.TryParse(value, NumberStyles.None, CultureInfo.InvariantCulture, out var api) && api > 0)
                Api = api;
            return true;
        }
    }
}
