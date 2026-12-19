using System;
using System.Diagnostics;
using System.Globalization;
using System.IO;
using System.Threading;

using TweakerCore.Updates;

namespace TweakerUI.Core
{
    internal static class UpdateProcess
    {
        private const string WorkerArgument = "--apply-update";
        private const string InvalidWorkerInvocation = "The update worker must be started by Tweaker.";
        private static readonly TimeSpan HandoffTimeout = TimeSpan.FromSeconds(15);

        internal static bool TryRunWorker(string[] args)
        {
            if (args.Length == 0 || args[0] != WorkerArgument)
                return false;

            try
            {
                var directory = Directory.GetParent(AppPaths.AppDirectory)?.Parent?.FullName;
                var service = new UpdateService(directory);

                if (args.Length != 2 || !int.TryParse(args[1], out var parentId))
                    throw new InvalidOperationException(InvalidWorkerInvocation);

                if (parentId <= 0)
                    throw new InvalidOperationException(InvalidWorkerInvocation);

                var isStagedWorker = string.Equals(Environment.ProcessPath, service.WorkerPath, StringComparison.OrdinalIgnoreCase);
                if (!isStagedWorker)
                    throw new InvalidOperationException(InvalidWorkerInvocation);

                WaitForParent(parentId);

                var timer = Stopwatch.StartNew();

                while (!SingleInstanceGuard.TryAcquire())
                {
                    if (timer.Elapsed > HandoffTimeout)
                        throw new IOException("The update could not acquire the Tweaker instance lock.");

                    Thread.Sleep(100);
                }

                try
                {
                    if (!service.HasPendingUpdate)
                        return true;

                    // The closing UI releases the lock before its window shuts down; give the old
                    // process time to let go of it before treating a busy file as a failed update.
                    using var installLock = service.AcquireInstallLock(HandoffTimeout);

                    service.ApplyOrRecover();
                }
                finally
                {
                    SingleInstanceGuard.Release();
                }

                Start(Path.Combine(directory, UpdateBundle.Executable), directory);
            }
            catch (Exception error)
            {
                ReportFailure(error);
            }

            return true;
        }

        internal static bool StartPending()
        {
            try
            {
                var service = new UpdateService(AppPaths.AppDirectory);
                if (!service.HasPendingUpdate)
                    return false;

                service.VerifyWorker();

                Start(service.WorkerPath, Path.GetDirectoryName(service.WorkerPath),
                    WorkerArgument, Environment.ProcessId.ToString(CultureInfo.InvariantCulture));

                return true;
            }
            catch (Exception error)
            {
                ReportFailure(error);

                return true;
            }
        }

        private static void WaitForParent(int parentId)
        {
            try
            {
                using var parent = Process.GetProcessById(parentId);

                if (!parent.WaitForExit(30_000))
                    throw new IOException("Tweaker did not finish closing.");
            }
            catch (ArgumentException)
            {
                // It may already have exited before Windows scheduled the worker.
            }
        }

        private static void Start(string executable, string directory, params string[] args)
        {
            var info = new ProcessStartInfo(executable) { WorkingDirectory = directory };

            foreach (var argument in args)
                info.ArgumentList.Add(argument);

            using var process = Process.Start(info);
            if (process == null)
                throw new IOException($"Could not start '{executable}'.");
        }

        private static void ReportFailure(Exception error)
        {
            Logger.Log("Updates", error.ToString());
            SingleInstanceGuard.ShowStartupMessage("Tweaker could not finish the update.\n\n" + error.Message);
        }
    }
}
