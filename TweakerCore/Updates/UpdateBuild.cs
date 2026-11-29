using System;
using System.Globalization;

namespace TweakerCore.Updates
{
    /// <summary>The build identifiers used in release tags and bundle manifests.</summary>
    public static class UpdateBuild
    {
        public static bool IsValid(UpdateChannel channel, string build)
        {
            if (string.IsNullOrEmpty(build))
                return false;

            if (channel == UpdateChannel.Stable)
            {
                if (build[0] != 'v' || !Version.TryParse(build[1..], out var version))
                    return false;

                var hasThreeComponents = version.Build >= 0 && version.Revision < 0;
                return hasThreeComponents && build == "v" + version;
            }

            var parts = build.Split('-');
            if (parts.Length != 3 || parts[0] != "nightly")
                return false;

            var hasDate = DateOnly.TryParseExact(parts[1], "yyyyMMdd", CultureInfo.InvariantCulture, DateTimeStyles.None, out _);
            var hasRun = long.TryParse(parts[2], NumberStyles.None, CultureInfo.InvariantCulture, out var run);

            return hasDate && hasRun && run > 0;
        }

        public static int Compare(UpdateChannel channel, string left, string right)
        {
            if (channel == UpdateChannel.Stable)
                return Version.Parse(left[1..]).CompareTo(Version.Parse(right[1..]));

            var leftRun = long.Parse(left.Split('-')[2], CultureInfo.InvariantCulture);
            var rightRun = long.Parse(right.Split('-')[2], CultureInfo.InvariantCulture);

            return leftRun.CompareTo(rightRun);
        }
    }
}
