using System;
using System.Threading;
using System.Threading.Tasks;

namespace TweakerCore.Updates
{
    public enum UpdateChannel
    {
        Stable,
        Nightly
    }

    public record UpdateRelease(UpdateChannel Channel, string Build, Uri ReleasePage, long Size);

    public interface IUpdateProvider
    {
        Task<UpdateRelease> FindLatestAsync(UpdateChannel channel, CancellationToken cancellationToken);

        Task DownloadAsync(UpdateRelease release, string destination, IProgress<long> progress, CancellationToken cancellationToken);

        Task VerifyAsync(UpdateRelease release, string archive, CancellationToken cancellationToken);
    }
}
