using System;
using System.Diagnostics;
using System.IO;
using System.Linq;
using System.Net.Http;
using System.Threading;
using System.Threading.Tasks;

using CommunityToolkit.Mvvm.ComponentModel;
using CommunityToolkit.Mvvm.Input;

using TweakerCore.Updates;
using TweakerUI.Core;

namespace TweakerUI.ViewModels
{
    public partial class SettingViewModel
    {
        private static readonly IUpdateProvider UpdateProvider =
            new GitHubUpdateProvider(new HttpClient { Timeout = TimeSpan.FromSeconds(20) });

        private readonly UpdateService _updates = new(AppPaths.AppDirectory);
        private UpdateBundle _installedBuild;
        private CancellationTokenSource _updateOperation;

        [ObservableProperty]
        [NotifyPropertyChangedFor(nameof(CanCheckForUpdates))]
        private bool _updateBusy;

        [ObservableProperty]
        private bool _canCancelUpdate;

        [ObservableProperty]
        [NotifyPropertyChangedFor(nameof(HasUpdateStatus))]
        private string _updateStatus;

        private UpdateChannel SelectedChannel
        {
            get
            {
                if (Enum.TryParse<UpdateChannel>(SettingsProvider.UpdateChannel, out var channel) && Enum.IsDefined(channel))
                    return channel;

                return _installedBuild?.UpdateChannel ?? UpdateChannel.Stable;
            }
        }

        public string UpdateChannelName => SelectedChannel.ToString();

        public string InstalledBuildName
        {
            get
            {
                if (_installedBuild == null)
                    return "Unknown build";

                if (_installedBuild.IsLocal)
                    return $"Local build ({_installedBuild.Commit[..7]})";

                return _installedBuild.Build;
            }
        }

        public bool HasUpdateBuild => _installedBuild != null;
        public bool CanCheckForUpdates => HasUpdateBuild && !UpdateBusy;
        public bool HasUpdateStatus => !string.IsNullOrEmpty(UpdateStatus);

        public bool CheckForUpdatesAtStartup
        {
            get => SettingsProvider.CheckForUpdatesAtStartup;
            set
            {
                if (SettingsProvider.CheckForUpdatesAtStartup == value)
                    return;

                SettingsProvider.CheckForUpdatesAtStartup = value;
                ConfigurationManager.RewriteSettings();
                OnPropertyChanged();
            }
        }

        internal async Task StartUpdatesAsync()
        {
            try
            {
                var (build, error) = _updates.ReadResult();

                if (error != null)
                    ApplicationNotificationManager.Manager.ShowError("Update failed", error);
                else if (build != null)
                    ApplicationNotificationManager.Manager.ShowSuccess("Tweaker updated", build + " is installed.");

                // The previous worker can still be exiting. A later download can retry cleanup.
                if (build != null)
                {
                    try
                    {
                        _updates.CleanFinishedFiles();
                    }
                    catch (IOException cleanupError)
                    {
                        Logger.Log("Updates", cleanupError.Message);
                    }
                }

                _installedBuild = UpdateBundle.Read(AppPaths.AppDirectory);
                OnPropertyChanged(nameof(HasUpdateBuild));
                OnPropertyChanged(nameof(CanCheckForUpdates));
                OnPropertyChanged(nameof(UpdateChannelName));
                OnPropertyChanged(nameof(InstalledBuildName));

                if (!HasUpdateBuild)
                {
                    UpdateStatus = "This installation is missing its update manifest.";
                    return;
                }

                if (CheckForUpdatesAtStartup)
                    await CheckUpdatesAsync(false);
            }
            catch (Exception error)
            {
                Logger.Log("Updates", error.ToString());
                UpdateStatus = error.Message;
            }
        }

        [RelayCommand]
        private async Task ChangeUpdateChannelAsync()
        {
            if (!CanCheckForUpdates)
                return;

            var target = SelectedChannel == UpdateChannel.Stable ? UpdateChannel.Nightly : UpdateChannel.Stable;
            var message = target == UpdateChannel.Nightly
                ? "Nightly includes experimental features and may contain bugs or changes that have not been tested."
                : "Switching from Nightly to Stable may install an older build and remove features available in Nightly.";

            var choice = await ApplicationNotificationManager.Manager.AskForChoice($"Switch to {target}?",
                message, $"Switch to {target}", "Cancel");

            if (choice != 0)
                return;

            SettingsProvider.UpdateChannel = target.ToString();
            ConfigurationManager.RewriteSettings();
            OnPropertyChanged(nameof(UpdateChannelName));

            await CheckUpdatesAsync(true);
        }

        [RelayCommand]
        private Task CheckForUpdatesAsync() => CheckUpdatesAsync(true);

        [RelayCommand]
        internal void CancelUpdate() => _updateOperation?.Cancel();

        private async Task CheckUpdatesAsync(bool manual)
        {
            if (!CanCheckForUpdates)
                return;

            using var operation = new CancellationTokenSource();

            _updateOperation = operation;
            UpdateBusy = true;
            CanCancelUpdate = true;

            var channel = SelectedChannel;
            var isInstalling = false;
            IDisposable installLock = null;

            try
            {
                UpdateStatus = "Checking for updates…";
                var release = await UpdateProvider.FindLatestAsync(channel, operation.Token);
                operation.Token.ThrowIfCancellationRequested();

                if (!UpdateService.IsAvailable(_installedBuild, release))
                {
                    UpdateStatus = release == null
                        ? $"No compatible updates are available on {channel}."
                        : "Tweaker is up to date.";

                    return;
                }

                UpdateStatus = $"{release.Build} is available.";

                var switchWarning = "";
                if (!_installedBuild.IsLocal && _installedBuild.UpdateChannel != channel)
                {
                    switchWarning = channel == UpdateChannel.Stable
                        ? "\n\nThis can roll back features in the installed Nightly build."
                        : "\n\nNightly can contain experimental features and bugs.";
                }

                var choice = await ApplicationNotificationManager.Manager.AskForChoice("Tweaker update available",
                    $"{_installedBuild.Build} → {release.Build}\n{release.Size / (1024d * 1024):N0} MiB download" + switchWarning,
                    "Download", "Release notes", "Later");
                operation.Token.ThrowIfCancellationRequested();

                if (choice == 1)
                {
                    using var browser = Process.Start(new ProcessStartInfo(release.ReleasePage.AbsoluteUri) { UseShellExecute = true });

                    return;
                }

                if (choice != 0)
                    return;

                isInstalling = true;
                installLock = _updates.AcquireInstallLock();

                UpdateStatus = "Downloading update…";
                var progress = new Progress<long>(bytes =>
                {
                    if (_updateOperation != operation || operation.IsCancellationRequested)
                        return;

                    UpdateStatus = bytes < release.Size
                        ? $"Downloading update… {100d * bytes / release.Size:0}%"
                        : "Verifying update…";
                });

                await _updates.DownloadAsync(UpdateProvider, release, progress, operation.Token);
                var preview = await Task.Run(_updates.Preview, operation.Token);
                operation.Token.ThrowIfCancellationRequested();

                var restore = Array.Empty<string>();

                if (preview.MissingSkins.Count != 0)
                {
                    choice = await ApplicationNotificationManager.Manager.AskForChoice("Restore missing bundled skins?",
                        "These files are missing from this installation:\n\n" + string.Join("\n", preview.MissingSkins),
                        "Restore files", "Keep missing", "Cancel update");

                    if (choice != 0 && choice != 1)
                        return;

                    if (choice == 0)
                        restore = preview.MissingSkins.ToArray();
                }

                var preserved = preview.PreservedSkins.Count == 0
                    ? ""
                    : $"\n\n{preview.PreservedSkins.Distinct().Count()} local skin file(s) will be kept alongside the bundled versions.";

                choice = await ApplicationNotificationManager.Manager.AskForChoice("Install Tweaker update?",
                    $"Tweaker will restart to install {release.Build}." + preserved, "Restart and install", "Cancel");
                operation.Token.ThrowIfCancellationRequested();

                if (choice != 0)
                    return;

                CanCancelUpdate = false;
                await Task.Run(() => _updates.Queue(restore, operation.Token), operation.Token);

                // The dispatcher stops inside Close(), so a Dispose in the finally block may never run.
                // Release the lock while the window still exists and the continuation is guaranteed.
                installLock.Dispose();
                installLock = null;

                AppShell.MainWindow?.Close();
            }
            catch (OperationCanceledException) when (operation.IsCancellationRequested)
            {
                UpdateStatus = "Update cancelled.";
            }
            catch (Exception error)
            {
                Logger.Log("Updates", error.ToString());
                UpdateStatus = "Update check or installation failed.";

                if (manual || isInstalling)
                    ApplicationNotificationManager.Manager.ShowError("Tweaker update", error.Message);
            }
            finally
            {
                if (installLock != null)
                {
                    installLock.Dispose();
                    installLock = null;

                    try
                    {
                        await Task.Run(_updates.CleanFinishedFiles);
                    }
                    catch (Exception error)
                    {
                        Logger.Log("Updates", error.Message);
                    }
                }

                _updateOperation = null;
                CanCancelUpdate = false;
                UpdateBusy = false;
            }
        }
    }
}
