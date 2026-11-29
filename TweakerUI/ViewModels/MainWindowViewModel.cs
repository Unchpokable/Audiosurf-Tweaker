using System;
using System.Collections.ObjectModel;
using System.Threading.Tasks;
using Avalonia.Media;
using Avalonia.Threading;
using AudiosurfInterface;
using CommunityToolkit.Mvvm.ComponentModel;
using CommunityToolkit.Mvvm.Input;
using TweakerUI.Core;

namespace TweakerUI.ViewModels
{
    public partial class MainWindowViewModel : ViewModelBase, IDisposable
    {
        public MainWindowViewModel()
        {
            // Mirrors the donor MainViewModel's constructor order exactly: config has to be loaded into
            // SettingsProvider before any child VM is built, since several of them (SkinChangerViewModel
            // among them) read SettingsProvider.* values straight from their own constructors. This was
            // never actually wired up in TweakerUI before now - every SettingsProvider field has been
            // sitting at its C# default (false/null) through every phase-4 smoke test to date.
            ConfigurationManager.InitializationFaultCallback += OnConfigurationFault;
            ConfigurationManager.SetUpDefaultSettings();
            ConfigurationManager.InitializeEnvironment();

            SkinChangerVM = new SkinChangerViewModel();
            ColorsVM = new ColorsConfiguratorViewModel();
            TweakerVM = new TweakerViewModel();
            QuickPlayerVM = new QuickPlayerViewModel();
            ScriptsVM = new ScriptsViewModel();
            ScriptDevVM = new ScriptDevViewModel();
            SkyboxesVM = new SkyboxesViewModel();
            SettingsVM = new SettingViewModel();
            // Fast Previews changes what Skin Changer holds in memory, not just a flag it reads later -
            // the switch has to reach it (the flag alone left the two out of step, KnownBugs #5).
            SettingsVM.PropertyChanged += (_, e) =>
            {
                if (e.PropertyName == nameof(SettingViewModel.IsFastPreview))
                    SkinChangerVM.SetFastPreview(SettingsVM.IsFastPreview);
            };

            currentView = SkinChangerVM;

            _asHandle = AudiosurfHandle.Instance;
            _asHandle.StateChanged += OnAudiosurfStateChanged;

            SkyboxOverlayBridge.Initialize();
            OverlayHelper.Initialize();
            ScriptsOverlayBridge.Initialize();
            OverlayHelper.LinkStateChanged += OnPluginStateChanged;
            PluginService.Changed += OnPluginStateChanged;
        }

        public SkinChangerViewModel SkinChangerVM { get; }
        public ColorsConfiguratorViewModel ColorsVM { get; }
        public TweakerViewModel TweakerVM { get; }
        public QuickPlayerViewModel QuickPlayerVM { get; }
        public ScriptsViewModel ScriptsVM { get; }
        public ScriptDevViewModel ScriptDevVM { get; }
        public SkyboxesViewModel SkyboxesVM { get; }
        public SettingViewModel SettingsVM { get; }

        [ObservableProperty]
        private ViewModelBase currentView;

        // The Scripts tab watches the game folder and polls for the game only while it is on screen; Script Dev
        // re-reads its project list when shown (its rebuild-on-save watcher is the user's switch, not the tab's).
        partial void OnCurrentViewChanged(ViewModelBase value)
        {
            ScriptsVM.SetActive(value == ScriptsVM);
            ScriptDevVM.SetActive(value == ScriptDevVM);
            SkyboxesVM.SetActive(value == SkyboxesVM);
        }

        public string AudiosurfStatusMessage => _asHandle.StateMessage;

        public IBrush AudiosurfStatusBrush => Brush.Parse(_asHandle.StateColor ?? "#ff0000");

        // Passthrough to the StatusService singleton - bound from MainWindow.axaml's status bar row.
        // Every View binds through its ViewModel rather than a static directly, same as everywhere
        // else in this codebase.
        public ObservableCollection<StatusEntry> ActiveStatuses => StatusService.Manager.ActiveStatuses;

        private readonly AudiosurfHandle _asHandle;

        [RelayCommand]
        private void ShowSkinChanger() => CurrentView = SkinChangerVM;

        [RelayCommand]
        private void ShowColors() => CurrentView = ColorsVM;

        [RelayCommand]
        private void ShowTweaker() => CurrentView = TweakerVM;

        [RelayCommand]
        private void ShowQuickPlayer() => CurrentView = QuickPlayerVM;

        [RelayCommand]
        private void ShowScripts() => CurrentView = ScriptsVM;

        [RelayCommand]
        private void ShowScriptDev() => CurrentView = ScriptDevVM;

        [RelayCommand]
        private void ShowSkyboxes() => CurrentView = SkyboxesVM;

        [RelayCommand]
        private void ShowSettings() => CurrentView = SettingsVM;

        // ReinitializeWndProcMessageService disposes the old bridge connection synchronously (up to a
        // 2s Thread.Join plus a blocking Process.Kill) - running it inline on the UI thread froze the
        // whole window for that long every time the user hit Reset.
        [RelayCommand]
        private Task ResetBridge() => Task.Run(() => _asHandle.ReinitializeWndProcMessageService());

        /// <summary>
        /// Application-exit teardown, driven from App's IClassicDesktopStyleApplicationLifetime.Exit.
        /// Only the Quick Player tab owns anything worth releasing deterministically (playback,
        /// overlay bridge, cover bitmaps); the rest of the tabs are pure view state.
        /// </summary>
        public void Dispose()
        {
            SettingsVM.CancelUpdate();

            // Before anything tears the bridge down: HOST_DISCONNECT has to travel through it, and a plugin
            // that misses it sits in the game for another second before its own watchdog notices (§5.1).
            OverlayHelper.Disconnect();

            _asHandle.StateChanged -= OnAudiosurfStateChanged;
            OverlayHelper.LinkStateChanged -= OnPluginStateChanged;
            PluginService.Changed -= OnPluginStateChanged;
            QuickPlayerVM.Dispose();
            ScriptsVM.Dispose();
            ScriptDevVM.Dispose();
            SkyboxesVM.Dispose();

            _asHandle.Dispose();
        }

        private void OnAudiosurfStateChanged(object sender, EventArgs e)
        {
            OnPropertyChanged(nameof(AudiosurfStatusMessage));
            OnPropertyChanged(nameof(AudiosurfStatusBrush));
        }

        /// <summary>Where the in-game plugin stands (§6.6) - the status row's tooltip, next to the game's own state.</summary>
        public string PluginStatusMessage => "Plugin: " + PluginService.StatusText;

        private void OnPluginStateChanged(object sender, EventArgs e) =>
            Dispatcher.UIThread.Post(() => OnPropertyChanged(nameof(PluginStatusMessage)));

        // Fires from ConfigurationManager's own constructor-time call above, when the window/its
        // TopLevel-attached notification host don't exist yet (AppShell.MainWindow is still null at
        // this point in startup) - DispatcherPriority.Loaded defers it past that window, the same
        // priority already relied on elsewhere in this codebase for "after the window is actually up"
        // timing (see SkinChangerView's rename-focus handling).
        private static void OnConfigurationFault(Exception exception)
        {
            // Previously this only showed an ephemeral toast/dialog - once the window closed there was
            // no record of what actually went wrong (which path OpenExeConfiguration resolved to, what
            // the underlying exception was), making exactly this class of bug (config silently missing
            // under some publish mode) unreachable without a debugger. See SkinChangerViewModel's
            // LoadSkinsCoreAsync logging for the same reasoning applied to the Skins folder lookup.
            Logger.Log("ConfigurationManager", exception.ToString());
            Dispatcher.UIThread.Post(() => ApplicationNotificationManager.Manager.ShowError(
                "Settings initialization error",
                "Could not detect the Audiosurf installation. Check the Settings tab, set the game textures path manually, then restart Audiosurf Tweaker."),
                DispatcherPriority.Loaded);
        }
    }
}
