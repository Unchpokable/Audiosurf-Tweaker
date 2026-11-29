using System;
using System.IO;
using System.Linq;
using System.Security.Cryptography;

namespace TweakerCore.Updates
{
    internal static class UpdateFiles
    {
        internal static bool IsHash(string hash) => hash?.Length == 64 && hash.All(Uri.IsHexDigit);

        internal static bool SameHash(string left, string right) =>
            string.Equals(left, right, StringComparison.OrdinalIgnoreCase);

        internal static string Hash(string path)
        {
            using var input = File.OpenRead(path);

            return Convert.ToHexString(SHA256.HashData(input));
        }

        internal static string HashIfExists(string path) => File.Exists(path) ? Hash(path) : null;

        internal static bool IsUserFile(string current, string shipped, string previous)
        {
            if (current == null)
                return false;

            return !SameHash(current, shipped) && !SameHash(current, previous);
        }

        internal static string SiblingName(string original, int number)
        {
            var suffix = number == 1 ? " (bundled)" : $" (bundled {number})";

            return Path.ChangeExtension(original, null) + suffix + Path.GetExtension(original);
        }

        internal static string Within(string root, string relative)
        {
            if (string.IsNullOrEmpty(relative) || relative.Contains('\\'))
                throw new InvalidDataException($"Invalid bundle path '{relative}'.");

            var path = root;
            RejectLink(path);

            foreach (var part in relative.Split('/'))
            {
                var partPathValid = part.Length != 0;
                partPathValid = partPathValid && part is not ("." or "..");
                partPathValid = partPathValid && !part.EndsWith('.') && !part.EndsWith(' ');
                partPathValid = partPathValid && !part.Any(character => character < 32 || "<>:\"|?*".Contains(character));
                partPathValid = partPathValid && !IsDeviceName(part);

                if (!partPathValid)
                    throw new InvalidDataException($"Invalid bundle path '{relative}'.");

                path = Path.Combine(path, part);
                RejectLink(path);
            }

            return path;
        }

        private static bool IsDeviceName(string name)
        {
            var prefix = name.Split('.')[0].TrimEnd().ToUpperInvariant();

            if (prefix is "CON" or "PRN" or "AUX" or "NUL" or "CONIN$" or "CONOUT$")
                return true;

            if (prefix.Length != 4)
                return false;

            var isPort = prefix.StartsWith("COM") || prefix.StartsWith("LPT");
            return isPort && "123456789¹²³".Contains(prefix[3]);
        }

        private static void RejectLink(string path)
        {
            try
            {
                var isLink = (File.GetAttributes(path) & FileAttributes.ReparsePoint) != 0;
                if (isLink)
                    throw new IOException($"Update path '{path}' is a link.");
            }
            catch (FileNotFoundException)
            {
            }
            catch (DirectoryNotFoundException)
            {
            }
        }

        internal static void CopyOver(string source, string destination)
        {
            Directory.CreateDirectory(Path.GetDirectoryName(destination));

            var temporary = destination + "." + Guid.NewGuid().ToString("N") + ".partial";

            try
            {
                File.Copy(source, temporary);
                File.Move(temporary, destination, true);
            }
            finally
            {
                File.Delete(temporary);
            }
        }

        internal static void WriteAtomically(string path, string text)
        {
            var temporary = path + ".partial";

            using (var file = new FileStream(temporary, FileMode.Create, FileAccess.Write, FileShare.None))
            {
                using (var writer = new StreamWriter(file, leaveOpen: true))
                    writer.Write(text);

                file.Flush(flushToDisk: true);
            }

            File.Move(temporary, path, true);
        }
    }
}
