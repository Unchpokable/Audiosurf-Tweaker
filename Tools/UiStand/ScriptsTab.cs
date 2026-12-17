using System;
using System.Diagnostics;
using System.IO;
using System.Linq;
using System.Reflection;
using System.Security.Cryptography;
using Avalonia.Controls;
using Avalonia.Controls.ApplicationLifetimes;
using Avalonia.Headless;
using Avalonia.Interactivity;
using Avalonia.Styling;
using Avalonia.Threading;
using Avalonia.VisualTree;
using TweakerCore.Scripting;
using TweakerUI.Core;
using TweakerUI.Models;
using TweakerUI.ViewModels;
using TweakerUI.Views.Dialogs;
using Application = Avalonia.Application;

// The Scripts tab (script-manager.md §5) with its REAL view model over a fake game folder: every kind
// of row (bundled, edited, yours, project build with and without its map, not installed, with .old copies),
// the notices, the empty states - both themes, both module widths. Then the switch: flipping one must write
// scripts.cfg the way the plugin reads it.
//
// The bundle is PluginPayload\ next to UiStand.exe (PluginService looks there, like the app does next to
// TweakerUI.exe), created for the run and removed after it.
static class ScriptsTab
{
    const string QuickProbe = "-- @api 6\n-- @requires direct3d\nlocal x = 1\n";
    static readonly Type Settings = typeof(ScriptsViewModel).Assembly.GetType("TweakerUI.Core.SettingsProvider");

    static void SetTexturesPath(string path) =>
        Settings.GetProperty("GameTexturesPath", BindingFlags.Static | BindingFlags.NonPublic).SetValue(null, path);

    public static int Run(string outDir)
    {
        Directory.CreateDirectory(outDir);
        var root = Path.Combine(Path.GetTempPath(), "UiStand-scripts-" + Guid.NewGuid().ToString("N"));
        var engine = Path.Combine(root, "Audiosurf", "engine");
        var payload = Path.Combine(Path.GetDirectoryName(Environment.ProcessPath)!, "PluginPayload");
        var failures = 0;

        try
        {
            BuildGame(engine, payload);
            SetTexturesPath(Path.Combine(engine, "textures"));

            foreach (var theme in new[] { ThemeVariant.Light, ThemeVariant.Dark })
            {
                Application.Current!.RequestedThemeVariant = theme;
                foreach (var width in new[] { 738, 1658 })
                    Shoot(outDir, $"{theme}-scripts-{width}", width, vm => { }, 1000);
                Shoot(outDir, $"{theme}-scripts-game-running", 738, vm =>
                {
                    vm.GameRunning = true;
                    foreach (var row in vm.Scripts)
                        { row.CanToggle = false; row.CanReorder = false; }
                    typeof(ScriptsViewModel).GetMethod("UpdateNotice", BindingFlags.Instance | BindingFlags.NonPublic)!.Invoke(vm, null);
                });
            }

            Application.Current!.RequestedThemeVariant = ThemeVariant.Light;

            // No plugin in the game: the notice says so, the list is still there.
            File.Move(Path.Combine(engine, "channels", "TweakerPlugin.dll"), Path.Combine(engine, "channels", "TweakerPlugin.dll.off"));
            Shoot(outDir, "Light-scripts-no-plugin", 738, vm => { });
            File.Move(Path.Combine(engine, "channels", "TweakerPlugin.dll.off"), Path.Combine(engine, "channels", "TweakerPlugin.dll"));

            // No game folder at all.
            SetTexturesPath(null);
            Shoot(outDir, "Light-scripts-no-game", 738, vm => { });
            SetTexturesPath(Path.Combine(engine, "textures"));

            failures += CheckToggle(engine);
            failures += CheckOrder(engine);
            failures += CheckLive(outDir, engine);
            failures += CheckApproval(outDir, engine);
        }
        finally
        {
            ScriptsOverlayBridge.UseTransport(_ => false, () => false);
            try { Directory.Delete(root, true); } catch (IOException) { }
            try { Directory.Delete(payload, true); } catch (IOException) { }
        }

        Console.WriteLine(failures == 0 ? $"scripts: ok, snapshots in {outDir}" : $"scripts: {failures} check(s) FAILED");
        return failures == 0 ? 0 : 1;
    }

    static ScriptsViewModel Load()
    {
        var vm = new ScriptsViewModel();
        vm.SetActive(true);
        var clock = Stopwatch.StartNew();
        // The scan runs on the thread pool and lands back through the dispatcher.
        while (clock.ElapsedMilliseconds < 5000)
        {
            Dispatcher.UIThread.RunJobs();
            if (vm.Summary != null || vm.EmptyText != null)
                break;
            System.Threading.Thread.Sleep(10);
        }
        Dispatcher.UIThread.RunJobs();
        return vm;
    }

    static void Shoot(string outDir, string name, int width, Action<ScriptsViewModel> arrange, int height = 665)
    {
        var vm = Load();
        arrange(vm);
        var w = new Window { Width = width, Height = height, Content = new TweakerUI.Views.ScriptsView { DataContext = vm } };
        w.Show();
        for (var i = 0; i < 5; i++)
            Dispatcher.UIThread.RunJobs();
        using (var frame = w.CaptureRenderedFrame())
            frame!.Save(Path.Combine(outDir, name + ".png"));
        w.Close();
        vm.SetActive(false);
        vm.Dispose();
    }

    static int CheckToggle(string engine)
    {
        var failures = 0;
        var vm = Load();
        var row = vm.Scripts.Single(r => r.FileName == "my_hud.lua");
        var cfg = Path.Combine(engine, "TweakerStuff", "Config", "scripts.cfg");
        var before = File.ReadAllText(cfg);
        row.Enabled = false;
        var text = File.ReadAllText(cfg);

        // A real Audiosurf running on this machine is a real reason to refuse - the plugin owns the file then.
        // The stand checks the refusal instead; the write path needs the game closed.
        if (vm.GameRunning)
        {
            Dispatcher.UIThread.RunJobs();
            if (text != before || row.Enabled == false)
            {
                Console.WriteLine("FAIL with Audiosurf running, switching wrote scripts.cfg or the switch stayed moved");
                failures++;
            }
            Console.WriteLine("note: Audiosurf is running - checked that switching is refused; close it to check the write");
            vm.SetActive(false);
            vm.Dispose();
            return failures;
        }

        if (!text.Contains("script.my_hud.lua=0\n") || !text.Contains("engine.settle_ms=900"))
        {
            Console.WriteLine("FAIL switching off did not write script.my_hud.lua=0 while keeping engine.settle_ms:\n" + text);
            failures++;
        }
        if (vm.Summary != "4 of 6 enabled")
        {
            Console.WriteLine($"FAIL summary after switching off: '{vm.Summary}'");
            failures++;
        }

        row.Enabled = true;
        text = File.ReadAllText(cfg);
        if (text.Contains("my_hud"))
        {
            Console.WriteLine("FAIL switching on left a line for the script:\n" + text);
            failures++;
        }
        vm.SetActive(false);
        vm.Dispose();
        return failures;
    }

    // --- П2: the run order, no game (script-coexistence.md §3) ------------------------------------------
    //
    // The rows follow scripts.cfg's order= lines, and a drag writes them - and only them - the way the plugin reads
    // them. The view's drag handlers only turn a drop into MoveScript's index, the same arithmetic as Quick Player's.

    static readonly string[] ByName =
        { "lost_map.lua", "my_hud.lua", "old_thing.lua", "puzzlepro_hud.lua", "quick_probe.lua", "ring_pulse.lua", "song_meter.lua" };

    static int CheckOrder(string engine)
    {
        var failures = 0;
        void Check(bool ok, string what)
        {
            if (ok)
                return;
            Console.WriteLine("FAIL " + what);
            failures++;
        }

        var cfg = Path.Combine(engine, "TweakerStuff", "Config", "scripts.cfg");
        var before = File.ReadAllText(cfg);
        var vm = Load();
        string[] Rows() => vm.Scripts.Select(r => r.FileName).ToArray();
        ScriptRowViewModel Row(string file) => vm.Scripts.Single(r => r.FileName == file);

        Check(Rows().SequenceEqual(ByName), "with no order= lines the rows are by name, the uninstalled one last: " + string.Join(", ", Rows()));
        Check(!Row("song_meter.lua").HasPlace && !vm.MoveScript(Row("song_meter.lua"), 0), "a script that is not installed has no place and cannot be moved");

        if (vm.GameRunning)
        {
            Check(!vm.MoveScript(Row("ring_pulse.lua"), 0) && File.ReadAllText(cfg) == before, "with Audiosurf running and no link, a drag is refused");
            Console.WriteLine("note: Audiosurf is running - checked that reordering is refused; close it to check the write");
            vm.SetActive(false);
            vm.Dispose();
            return failures;
        }

        Check(Row("ring_pulse.lua").CanReorder, "with no game, rows can be dragged");
        Check(vm.MoveScript(Row("ring_pulse.lua"), 0), "a drag to the top is taken");
        Check(Rows().First() == "ring_pulse.lua" && Rows().Last() == "song_meter.lua", "the row moves at once: " + string.Join(", ", Rows()));

        var text = File.ReadAllText(cfg);
        Check(text.Contains("order=ring_pulse.lua\norder=lost_map.lua\norder=my_hud.lua\norder=old_thing.lua\norder=puzzlepro_hud.lua\norder=quick_probe.lua\n"),
            "scripts.cfg gets the whole order, the uninstalled one left out:\n" + text);
        Check(text.Contains("script.old_thing.lua=0") && text.Contains("engine.settle_ms=900"), "and keeps everything else:\n" + text);

        Check(vm.MoveScript(Row("lost_map.lua"), 99), "a drop past the end is the end");
        Check(Rows()[^2] == "lost_map.lua" && Rows()[^1] == "song_meter.lua", "- of the scripts that have a place: " + string.Join(", ", Rows()));
        Check(!vm.MoveScript(Row("my_hud.lua"), Array.IndexOf(Rows(), "my_hud.lua")), "a drop where it already is changes nothing");
        vm.SetActive(false);
        vm.Dispose();

        var again = Load();
        Check(again.Scripts.Select(r => r.FileName).SequenceEqual(new[]
              { "ring_pulse.lua", "my_hud.lua", "old_thing.lua", "puzzlepro_hud.lua", "quick_probe.lua", "lost_map.lua", "song_meter.lua" }),
            "a fresh scan reads the same order back: " + string.Join(", ", again.Scripts.Select(r => r.FileName)));
        again.SetActive(false);
        again.Dispose();

        File.WriteAllText(cfg, before);
        return failures;
    }

    // --- С5b: the game connected -------------------------------------------------------------------------------
    //
    // A fake plugin behind ScriptsOverlayBridge: every line the tab sends is recorded, and the plugin's answers
    // are fed in by hand. The game counts as running throughout - that is when the link exists - so the switches
    // move only because of it, and scripts.cfg must not be touched by the host at all.

    static int CheckLive(string outDir, string engine)
    {
        var failures = 0;
        void Check(bool ok, string what)
        {
            if (ok)
                return;
            Console.WriteLine("FAIL " + what);
            failures++;
        }

        void Pump(int ms = 0)
        {
            var clock = Stopwatch.StartNew();
            do
            {
                Dispatcher.UIThread.RunJobs();
                System.Threading.Thread.Sleep(5);
            } while (clock.ElapsedMilliseconds < ms);
            Dispatcher.UIThread.RunJobs();
        }

        var cfg = Path.Combine(engine, "TweakerStuff", "Config", "scripts.cfg");
        var cfgBefore = File.ReadAllText(cfg);
        var sent = new System.Collections.Generic.List<string>();
        var connected = true;
        var timedOut = new System.Collections.Generic.List<string>();
        EventHandler<string> onTimeout = (_, file) => timedOut.Add(file);
        ScriptsOverlayBridge.RequestTimedOut += onTimeout;
        ScriptsOverlayBridge.ConfirmTimeout = TimeSpan.FromSeconds(30);
        ScriptsOverlayBridge.UseTransport(line => { sent.Add(line); return true; }, () => connected);

        // The handshake's list, as lua_remote sends it.
        foreach (var line in new[]
                 {
                     "SCRIPT_STATE lost_map.lua true suspended 5%20errors%20in%2012%20frames%2C%20the%20last%3A%20lost_map.lua%3A1%3A%20attempt%20to%20call%20a%20nil%20value",
                     "SCRIPT_STATE my_hud.lua true running",
                     "SCRIPT_STATE old_thing.lua false off",
                     "SCRIPT_STATE puzzlepro_hud.lua true running",
                     "SCRIPT_STATE quick_probe.lua false missing",
                     "SCRIPT_STATE ring_pulse.lua true failed ring_pulse.lua%3A3%3A%20attempt%20to%20index%20a%20nil%20value%20%28field%20%27rings%27%29",
                     // gone.lua: a script whose file was deleted while the game ran - the plugin keeps its place, the tab has no row for it.
                     "SCRIPT_ORDER ring_pulse.lua my_hud.lua gone.lua lost_map.lua old_thing.lua puzzlepro_hud.lua quick_probe.lua",
                     "SCRIPT_SYNCED 6",
                 })
            ScriptsOverlayBridge.Receive(line);

        var vm = Load();
        // The fake transport controls the session in this test. Letting the real process poll run
        // would clear the simulated game state while the timeout assertions pump the dispatcher.
        vm.SetActive(false);
        vm.GameRunning = true;
        ScriptsOverlayBridge.Receive("SCRIPT_STATE my_hud.lua true running"); // a change, so the tab re-lays everything with the game up
        Pump();

        ScriptRowViewModel Row(string file) => vm.Scripts.Single(r => r.FileName == file);

        Check(vm.Live && ScriptsOverlayBridge.IsSynced, "the tab is live after the list");
        Check(vm.Summary.EndsWith("live from the game"), "the summary says the game is live: " + vm.Summary);
        Check(!vm.HasNotice || !vm.Notice.Contains("not connected"), "no 'not connected' notice while connected: " + vm.Notice);
        Check(Row("ring_pulse.lua").LiveFailed && Row("ring_pulse.lua").LiveText == "Failed: ring_pulse.lua:3: attempt to index a nil value (field 'rings')",
            "a failed script shows its error: " + Row("ring_pulse.lua").LiveText);
        Check(Row("lost_map.lua").LiveSuspended && Row("lost_map.lua").LiveText.StartsWith("Suspended: 5 errors in 12 frames"),
            "a suspended script shows why: " + Row("lost_map.lua").LiveText);
        Check(Row("quick_probe.lua").LiveText.Contains("has not picked this file up"), "a file the game has not seen says so: " + Row("quick_probe.lua").LiveText);
        Check(Row("quick_probe.lua").RequiresDirect3D, "approved Direct3D scripts keep the risk badge");
        Check(!Row("my_hud.lua").HasLiveText, "a running script needs no caption");
        Check(Row("my_hud.lua").CanToggle && !Row("song_meter.lua").CanToggle, "switches move with the game up - except for a script that is not installed");
        string Rows() => string.Join(" ", vm.Scripts.Select(r => r.FileName));
        Check(Rows() == "ring_pulse.lua my_hud.lua lost_map.lua old_thing.lua puzzlepro_hud.lua quick_probe.lua song_meter.lua",
            "the rows follow the game's order, the uninstalled one last: " + Rows());
        Check(Row("my_hud.lua").CanReorder && !Row("song_meter.lua").CanReorder, "rows can be dragged with the game up - except one that is not installed");

        // Pending, as it looks: one row waiting, one failed, one suspended.
        Row("puzzlepro_hud.lua").Enabled = false;
        Pump();
        Check(sent.LastOrDefault() == "SCRIPT_SET puzzlepro_hud.lua false", "the switch asks the plugin: " + sent.LastOrDefault());
        Check(Row("puzzlepro_hud.lua").IsPending && !Row("puzzlepro_hud.lua").Enabled && Row("puzzlepro_hud.lua").LiveText == "Waiting for the game...",
            "and shows the new position, waiting");
        Check(File.ReadAllText(cfg) == cfgBefore, "the host does not write scripts.cfg while the game is connected");
        foreach (var theme in new[] { ThemeVariant.Light, ThemeVariant.Dark })
        {
            Application.Current!.RequestedThemeVariant = theme;
            ShootLive(outDir, $"{theme}-scripts-live", vm);
        }
        Application.Current!.RequestedThemeVariant = ThemeVariant.Light;

        ScriptsOverlayBridge.Receive("SCRIPT_STATE puzzlepro_hud.lua false off");
        Pump();
        Check(!Row("puzzlepro_hud.lua").IsPending && !Row("puzzlepro_hud.lua").Enabled && !Row("puzzlepro_hud.lua").HasLiveText,
            "the plugin's answer settles it");

        // An enable that does not take: the plugin answers "false failed", and the switch goes back with the reason.
        Row("old_thing.lua").Enabled = true;
        Pump();
        ScriptsOverlayBridge.Receive("SCRIPT_STATE old_thing.lua false failed old_thing.lua%3A2%3A%20boom");
        Pump();
        Check(!Row("old_thing.lua").Enabled && Row("old_thing.lua").LiveFailed && Row("old_thing.lua").LiveText == "Failed: old_thing.lua:2: boom",
            "a failed enable springs back with its error: " + Row("old_thing.lua").LiveText);

        var probeHash = Hash(QuickProbe);
        ScriptsOverlayBridge.Receive($"SCRIPT_STATE quick_probe.lua false failed retry 1 {probeHash}");
        Pump();
        Row("quick_probe.lua").Enabled = true;
        Pump();
        Check(sent.LastOrDefault() == "SCRIPT_SET quick_probe.lua true" && Row("quick_probe.lua").IsPending,
            "retry uses existing approval and lets the plugin revalidate the file");
        ScriptsOverlayBridge.Receive($"SCRIPT_STATE quick_probe.lua true running - 1 {probeHash}");
        Pump();

        // No answer at all: back to the last known position after the timeout, and the user is told.
        ScriptsOverlayBridge.ConfirmTimeout = TimeSpan.FromMilliseconds(200);
        Row("my_hud.lua").Enabled = false;
        Pump();
        Check(Row("my_hud.lua").IsPending && !Row("my_hud.lua").Enabled, "an unanswered switch waits");
        Pump(500);
        Check(!Row("my_hud.lua").IsPending && Row("my_hud.lua").Enabled && timedOut.SequenceEqual(new[] { "my_hud.lua" }),
            "and springs back when nobody answers: pending " + Row("my_hud.lua").IsPending + ", enabled " + Row("my_hud.lua").Enabled + ", timed out [" + string.Join(", ", timedOut) + "]");

        // Last click wins: a second click replaces the first, and the first one's clock does not fire on it.
        ScriptsOverlayBridge.ConfirmTimeout = TimeSpan.FromMilliseconds(600);
        Row("my_hud.lua").Enabled = false;
        Pump(300);
        Row("my_hud.lua").Enabled = true;
        Pump(400); // past the first click's deadline, short of the second's
        Check(Row("my_hud.lua").IsPending && Row("my_hud.lua").Enabled, "a second click restarts the wait");
        Check(sent.Skip(sent.Count - 2).SequenceEqual(new[] { "SCRIPT_SET my_hud.lua false", "SCRIPT_SET my_hud.lua true" }), "and both clicks went out");
        ScriptsOverlayBridge.Receive("SCRIPT_STATE my_hud.lua true running");
        Pump();

        // П2: the order. A drag asks the plugin with the whole order - its own, with the row moved in it, so gone.lua
        // keeps its place - shows the new order at once, and waits for the plugin's SCRIPT_ORDER.
        var orderTimedOut = 0;
        EventHandler onOrderTimeout = (_, _) => orderTimedOut++;
        ScriptsOverlayBridge.OrderTimedOut += onOrderTimeout;
        ScriptsOverlayBridge.ConfirmTimeout = TimeSpan.FromSeconds(30);
        sent.Clear();
        Check(vm.MoveScript(Row("quick_probe.lua"), 0), "a drag with the game connected is taken");
        Pump();
        Check(sent.SequenceEqual(new[] { "SCRIPT_ORDER quick_probe.lua ring_pulse.lua my_hud.lua gone.lua lost_map.lua old_thing.lua puzzlepro_hud.lua" }),
            "and asks the plugin with its whole order: [" + string.Join(", ", sent) + "]");
        Check(Rows().StartsWith("quick_probe.lua ring_pulse.lua") && ScriptsOverlayBridge.IsOrderPending, "the rows show it at once, waiting: " + Rows());
        Check(File.ReadAllText(cfg) == cfgBefore, "the host does not write the order to scripts.cfg while the game is connected");

        ScriptsOverlayBridge.Receive("SCRIPT_ORDER quick_probe.lua ring_pulse.lua my_hud.lua gone.lua lost_map.lua old_thing.lua puzzlepro_hud.lua");
        Pump();
        Check(!ScriptsOverlayBridge.IsOrderPending && Rows().StartsWith("quick_probe.lua ring_pulse.lua"), "the plugin's answer settles it");

        ScriptsOverlayBridge.ConfirmTimeout = TimeSpan.FromMilliseconds(200);
        vm.MoveScript(Row("puzzlepro_hud.lua"), 0);
        Pump();
        Check(Rows().StartsWith("puzzlepro_hud.lua"), "an unanswered drag shows its order while it waits");
        Pump(500);
        Check(Rows().StartsWith("quick_probe.lua ring_pulse.lua") && orderTimedOut == 1 && !ScriptsOverlayBridge.IsOrderPending,
            "and goes back to the game's order when nobody answers, telling the user: " + Rows() + ", timed out " + orderTimedOut);

        // A drag in the overlay: the plugin says so on its own, and the rows follow.
        ScriptsOverlayBridge.Receive("SCRIPT_ORDER old_thing.lua quick_probe.lua ring_pulse.lua my_hud.lua gone.lua lost_map.lua puzzlepro_hud.lua");
        Pump();
        Check(Rows() == "old_thing.lua quick_probe.lua ring_pulse.lua my_hud.lua lost_map.lua puzzlepro_hud.lua song_meter.lua",
            "an order from the overlay moves the rows: " + Rows());
        ScriptsOverlayBridge.OrderTimedOut -= onOrderTimeout;
        ScriptsOverlayBridge.ConfirmTimeout = TimeSpan.FromSeconds(30);

        // Refresh is also "rescan in the game".
        sent.Clear();
        vm.RefreshCommand.Execute(null);
        Pump();
        Check(sent.SequenceEqual(new[] { "SCRIPT_RESCAN" }), "Refresh asks the game to rescan: [" + string.Join(", ", sent) + "]");
        Check(!ScriptsOverlayBridge.IsSynced, "and waits for the list again");

        // The link goes: everything the game said is forgotten, and with the game still up the switches lock.
        connected = false;
        ScriptsOverlayBridge.RefreshLink();
        Pump();
        Check(!vm.Live && !Row("ring_pulse.lua").HasLiveText && !Row("my_hud.lua").CanToggle, "losing the link forgets the game's word and locks the switches");
        Check(vm.HasNotice && vm.Notice.Contains("not connected"), "and the notice says why: " + vm.Notice);
        Check(Rows() == string.Join(" ", ByName) && !Row("my_hud.lua").CanReorder && !vm.MoveScript(Row("my_hud.lua"), 0),
            "and the rows go back to scripts.cfg's order, locked: " + Rows());

        ScriptsOverlayBridge.RequestTimedOut -= onTimeout;
        ScriptsOverlayBridge.ConfirmTimeout = TimeSpan.FromSeconds(5);
        vm.SetActive(false);
        vm.Dispose();
        return failures;
    }

    static int CheckApproval(string outDir, string engine)
    {
        const string file = "quick_probe.lua";
        const string initialState = "SCRIPT_STATE quick_probe.lua false off - 1 ";
        var source = Path.Combine(engine, "TweakerStuff", "Scripts", file);
        var hash = Hash(QuickProbe);
        var failures = 0;
        var lifetime = (IClassicDesktopStyleApplicationLifetime)Application.Current!.ApplicationLifetime!;
        var previousOwner = lifetime.MainWindow;
        var owner = new Window { Width = 738, Height = 670 };
        var connected = false;
        var sent = new System.Collections.Generic.List<string>();
        ScriptsOverlayBridge.UseTransport(line => { sent.Add(line); return true; }, () => connected);
        var vm = Load();
        vm.SetActive(false);
        var row = vm.Scripts.Single(item => item.FileName == file);

        void Check(bool success, string message)
        {
            if (!success)
            {
                Console.WriteLine("FAIL " + message);
                failures++;
            }
        }

        void ShowApproval(string expectedHash, Action beforeAccept = null, bool screenshot = false)
        {
            row.Enabled = true;
            Dispatcher.UIThread.RunJobs();
            var dialog = owner.OwnedWindows.OfType<TweakerDialogWindow>().SingleOrDefault();
            Check(dialog != null && dialog.Message.Contains(expectedHash, StringComparison.Ordinal),
                "approval displays the exact candidate SHA-256");
            if (dialog == null)
                return;
            if (screenshot)
            {
                using var frame = dialog.CaptureRenderedFrame();
                frame?.Save(Path.Combine(outDir, "Light-scripts-direct3d-approval.png"));
                Check(frame != null, "approval dialog rendered for capture");
            }
            Check(vm.Scripts.All(item => !item.CanToggle), "script switches are disabled while approval is pending");
            beforeAccept?.Invoke();
            dialog.GetVisualDescendants().OfType<Button>().Single(button => Equals(button.Content, "Enable"))
                .RaiseEvent(new RoutedEventArgs(Button.ClickEvent));
            Dispatcher.UIThread.RunJobs();
            Check(row.CanToggle, "script switches become available after approval closes");
        }

        try
        {
            lifetime.MainWindow = owner;
            owner.Content = new TweakerUI.Views.ScriptsView { DataContext = vm };
            owner.Show();

            if (!vm.GameRunning)
            {
                row.Enabled = false;
                Dispatcher.UIThread.RunJobs();
                ShowApproval(hash, () => File.AppendAllText(source, "-- edited while confirming\n"), screenshot: true);
                var config = ScriptsConfig.Load(engine);
                Check(!config.IsEnabled(file) && config.Approval(file) == null,
                    "offline confirmation refuses a file changed while the dialog is open");
                File.WriteAllText(source, QuickProbe);
                ShowApproval(hash);
                config = ScriptsConfig.Load(engine);
                Check(config.IsEnabled(file) && config.Approval(file) == hash,
                    "offline confirmation saves approval for the unchanged file");
                config.SetEnabled(file, false);
                config.Save();
            }

            connected = true;
            ScriptsOverlayBridge.RefreshLink();
            ScriptsOverlayBridge.Receive(initialState + hash);
            ShowApproval(hash, () => ScriptsOverlayBridge.Receive(initialState + Hash(QuickProbe + "-- edit")));
            Check(!sent.Exists(line => line.StartsWith("SCRIPT_APPROVE", StringComparison.Ordinal)),
                "live confirmation refuses a candidate changed while the dialog is open");

            ScriptsOverlayBridge.Receive(initialState + hash);
            ShowApproval(hash, () =>
            {
                connected = false;
                ScriptsOverlayBridge.RefreshLink();
                connected = true;
                ScriptsOverlayBridge.RefreshLink();
                ScriptsOverlayBridge.Receive(initialState + hash);
            });
            Check(!sent.Exists(line => line.StartsWith("SCRIPT_APPROVE", StringComparison.Ordinal)),
                "live confirmation cannot cross a reconnect even with the same hash");

            ShowApproval(hash);
            Check(sent.Count(line => line == $"SCRIPT_APPROVE {file} {hash}") == 1 && row.IsPending,
                "live confirmation sends the candidate and waits for plugin state");
            ScriptsOverlayBridge.Receive($"SCRIPT_STATE {file} true running - 1 {hash}");
            Check(row.Enabled && !row.IsPending, "the plugin response settles the approved toggle");
        }
        finally
        {
            owner.Close();
            lifetime.MainWindow = previousOwner;
            ScriptsOverlayBridge.UseTransport(_ => false, () => false);
            vm.Dispose();
        }
        return failures;
    }

    static void ShootLive(string outDir, string name, ScriptsViewModel vm)
    {
        var w = new Window { Width = 738, Height = 1000, Content = new TweakerUI.Views.ScriptsView { DataContext = vm } };
        w.Show();
        for (var i = 0; i < 5; i++)
            Dispatcher.UIThread.RunJobs();
        using (var frame = w.CaptureRenderedFrame())
            frame!.Save(Path.Combine(outDir, name + ".png"));
        w.Close();
    }

    // --- the fake game --------------------------------------------------------------------------------------

    static void BuildGame(string engine, string payload)
    {
        Directory.CreateDirectory(Path.Combine(engine, "channels"));
        Directory.CreateDirectory(Path.Combine(engine, "textures"));
        File.WriteAllText(Path.Combine(engine, "QuestViewer.exe"), "not really the game");
        File.WriteAllText(Path.Combine(engine, "channels", "TweakerPlugin.dll"), "plugin");
        var scripts = Path.Combine(engine, "TweakerStuff", "Scripts");
        Directory.CreateDirectory(scripts);

        var bundled = Path.Combine(payload, "TweakerStuff", "Scripts");
        Directory.CreateDirectory(bundled);

        const string hud = "-- @name PuzzlePro HUD\n-- @author Unchpokable\n-- @version 1.4.0\n-- @description Puzzle grid, chain counter and match hints drawn over the track.\n-- @api 1\n-- @bundle twllink 1.1, 17 modules\nlocal x = 1\n";
        const string rings = "-- @name Ring Pulse\n-- @version 0.3.0\n-- @description Pulses the rings with the bass.\nlocal x = 1\n";
        const string meter = "-- @name Song Meter\n-- @description Shows where in the song you are.\nlocal x = 1\n";
        File.WriteAllText(Path.Combine(bundled, "puzzlepro_hud.lua"), hud);
        File.WriteAllText(Path.Combine(bundled, "puzzlepro_hud.lua.map"), "# twllink 1\n");
        File.WriteAllText(Path.Combine(bundled, "ring_pulse.lua"), rings);
        File.WriteAllText(Path.Combine(bundled, "song_meter.lua"), meter);

        // Installed: the HUD as shipped, the ring pulse edited since, the song meter deleted by the user.
        File.WriteAllText(Path.Combine(scripts, "puzzlepro_hud.lua"), hud);
        File.WriteAllText(Path.Combine(scripts, "puzzlepro_hud.lua.map"), "# twllink 1\n");
        File.WriteAllText(Path.Combine(scripts, "ring_pulse.lua"), rings.Replace("0.3.0", "0.3.0-mine"));
        File.WriteAllText(Path.Combine(scripts, "ring_pulse.lua.old"), "-- an older edit\n");
        File.WriteAllText(Path.Combine(scripts, "ring_pulse.lua.old.2"), "-- another\n");
        File.WriteAllText(Path.Combine(engine, "TweakerStuff", ".deploy.json"),
            "{ \"plugin_version\": null, \"files\": {"
            + $" \"TweakerStuff/Scripts/puzzlepro_hud.lua\": {{ \"sha256\": \"{Hash(hud)}\" }},"
            + $" \"TweakerStuff/Scripts/ring_pulse.lua\": {{ \"sha256\": \"{Hash(rings)}\" }},"
            + $" \"TweakerStuff/Scripts/song_meter.lua\": {{ \"sha256\": \"{Hash(meter)}\" }} }} }}");

        // The user's own: one built from a project (with its map), one built but without the map, one by hand
        // with Direct3D approval, one switched off.
        File.WriteAllText(Path.Combine(scripts, "my_hud.lua"), "-- @name My HUD\n-- @author you\n-- @version 0.1.0\n-- @api 1\n-- @bundle twllink 1.1, 3 modules\nlocal x = 1\n");
        File.WriteAllText(Path.Combine(scripts, "my_hud.lua.map"), "# twllink 1\n");
        File.WriteAllText(Path.Combine(scripts, "lost_map.lua"), "-- @name Lost Map\n-- @bundle twllink 1.1, 2 modules\nlocal x = 1\n");
        File.WriteAllText(Path.Combine(scripts, "quick_probe.lua"), QuickProbe);
        File.WriteAllText(Path.Combine(scripts, "old_thing.lua"), "-- @name Old Thing\n-- @description Switched off in the overlay.\nlocal x = 1\n");

        Directory.CreateDirectory(Path.Combine(engine, "TweakerStuff", "Config"));
        File.WriteAllText(Path.Combine(engine, "TweakerStuff", "Config", "scripts.cfg"),
            $"# Scripts the overlay should not run.\nscript.old_thing.lua=0\napproval.quick_probe.lua={Hash(QuickProbe)}\n\nengine.settle_ms=900\n");
    }

    static string Hash(string text) => Convert.ToHexString(SHA256.HashData(System.Text.Encoding.UTF8.GetBytes(text))).ToLowerInvariant();
}
