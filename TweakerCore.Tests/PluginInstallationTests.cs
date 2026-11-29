namespace TweakerCore.Tests
{
    using NUnit.Framework;
    using System;
    using System.IO;
    using System.Linq;
    using System.Text.Json;

    using TweakerCore.PluginInstall;
    using TweakerCore.Scripting;
    using TweakerCore.Skyboxes;

    /// <summary>
    /// The table in Docs/Internal/plugin-offline-mode.md §6.3, one test per row, plus the rules around it:
    /// files dropped from the bundle, repeat installs, uninstall, and what happens without a usable manifest.
    ///
    /// No real DLL takes part: the "plugin" here is a text file, so FileVersionInfo finds no version and the
    /// comparison falls through to the hash - which is the path a same-version rebuild takes anyway.
    /// </summary>
    [TestFixture]
    public class PluginInstallationTests
    {
        private const string ScriptPath = "TweakerStuff/Scripts/puzzlepro_hud.lua";

        private const string BundledScriptPath = "TweakerStuff/Scripts/puzzlepro_hud (bundled).lua";

        private string _root;
        private string _engine;
        private string _payload;

        [SetUp]
        public void SetUp()
        {
            _root = Path.Combine(Path.GetTempPath(), "TweakerCoreTests", "PluginInstall", Guid.NewGuid().ToString("N"));
            _engine = Path.Combine(_root, "engine");
            _payload = Path.Combine(_root, "PluginPayload");

            // A folder only counts as the engine folder with both of these in it.
            Directory.CreateDirectory(Path.Combine(_engine, PluginInstallation.ChannelsFolderName));
            File.WriteAllText(Path.Combine(_engine, PluginInstallation.GameExecutableName), "not really the game");

            WritePayload(PluginInstallation.PluginRelativePath, "plugin v1");
            WritePayload(ScriptPath, "-- shipped script v1");
        }

        [TearDown]
        public void TearDown()
        {
            if (Directory.Exists(_root))
                Directory.Delete(_root, recursive: true);
        }

        [Test]
        public void Install_FreshGame_CopiesEverythingAndRecordsIt()
        {
            var report = PluginInstallation.Install(_engine, _payload);

            Assert.That(report.Success, Is.True);
            Assert.That(report.Added, Is.EquivalentTo(new[] { PluginInstallation.PluginRelativePath, ScriptPath }));
            Assert.That(InstalledText(PluginInstallation.PluginRelativePath), Is.EqualTo("plugin v1"));
            Assert.That(InstalledText(ScriptPath), Is.EqualTo("-- shipped script v1"));
            Assert.That(PluginInstallation.IsInstalled(_engine), Is.True);

            var manifest = PluginDeployManifest.Load(_engine);
            Assert.That(manifest.Exists, Is.True);
            Assert.That(manifest.Files.Keys, Is.EquivalentTo(new[] { PluginInstallation.PluginRelativePath, ScriptPath }));
        }

        [Test]
        public void Install_ShippedFileUntouchedByUser_IsOverwrittenSilently()
        {
            PluginInstallation.Install(_engine, _payload);
            WritePayload(ScriptPath, "-- shipped script v2");

            var report = PluginInstallation.Install(_engine, _payload);

            Assert.That(report.Success, Is.True);
            Assert.That(report.Updated, Does.Contain(ScriptPath));
            Assert.That(report.UpdatedWithBackup, Is.Empty);
            Assert.That(InstalledText(ScriptPath), Is.EqualTo("-- shipped script v2"));
            Assert.That(BackupsOf(ScriptPath), Is.Empty);
        }

        [Test]
        public void NeedsUpdate_LocalScriptEditAloneDoesNotTriggerAStartupUpdate()
        {
            PluginInstallation.Install(_engine, _payload);
            WriteInstalled(ScriptPath, "-- local changes");

            Assert.That(PluginInstallation.NeedsUpdate(_engine, _payload), Is.False);
            Assert.That(File.Exists(InstalledPath(BundledScriptPath)), Is.False);
        }

        [Test]
        public void Install_EditedScript_KeepsItsNameAndAddsDisabledBundledPair()
        {
            WritePayload(ScriptPath + ".map", "map v1");
            PluginInstallation.Install(_engine, _payload);
            WriteInstalled(ScriptPath, "-- my own tweaks");
            WritePayload(ScriptPath, "-- shipped script v2");
            WritePayload(ScriptPath + ".map", "map v2");

            var report = PluginInstallation.Install(_engine, _payload);

            Assert.That(report.Success, Is.True);
            Assert.That(report.InstalledAlongside.Single(), Is.EqualTo(new PluginContentVariant(ScriptPath, BundledScriptPath)));
            Assert.That(InstalledText(ScriptPath), Is.EqualTo("-- my own tweaks"));
            Assert.That(InstalledText(ScriptPath + ".map"), Is.EqualTo("map v1"));
            Assert.That(InstalledText(BundledScriptPath), Is.EqualTo("-- shipped script v2"));
            Assert.That(InstalledText(BundledScriptPath + ".map"), Is.EqualTo("map v2"));
            Assert.That(ScriptsConfig.Load(_engine).IsEnabled(Path.GetFileName(BundledScriptPath)), Is.False);
            Assert.That(ScriptsConfig.Load(_engine).IsEnabled(Path.GetFileName(ScriptPath)), Is.True);
            Assert.That(PluginInstallation.NeedsUpdate(_engine, _payload), Is.False);

            File.Delete(InstalledPath(BundledScriptPath));

            var missing = GameScripts.Scan(_engine, _payload).Single(script => script.IsMissing);

            Assert.That(missing.FileName, Is.EqualTo(Path.GetFileName(BundledScriptPath)));
            Assert.That(PluginInstallation.RestoreScripts(_engine, _payload, new[] { missing.FileName }).Success, Is.True);
            Assert.That(InstalledText(BundledScriptPath), Is.EqualTo("-- shipped script v2"));
            Assert.That(InstalledText(ScriptPath), Is.EqualTo("-- my own tweaks"));
        }

        [Test]
        public void Install_EditedBundledVariant_NumbersTheNextOneAndReusesIt()
        {
            PluginInstallation.Install(_engine, _payload);
            WriteInstalled(ScriptPath, "-- edit one");
            WritePayload(ScriptPath, "-- shipped script v2");
            PluginInstallation.Install(_engine, _payload);

            WriteInstalled(BundledScriptPath, "-- edit two");
            WritePayload(ScriptPath, "-- shipped script v3");

            var report = PluginInstallation.Install(_engine, _payload);

            var next = "TweakerStuff/Scripts/puzzlepro_hud (bundled 2).lua";
            Assert.That(report.InstalledAlongside.Single().BundledPath, Is.EqualTo(next));
            Assert.That(InstalledText(ScriptPath), Is.EqualTo("-- edit one"));
            Assert.That(InstalledText(BundledScriptPath), Is.EqualTo("-- edit two"));

            WritePayload(ScriptPath, "-- shipped script v4");

            Assert.That(PluginInstallation.Install(_engine, _payload).InstalledAlongside, Is.Empty);
            Assert.That(InstalledText(next), Is.EqualTo("-- shipped script v4"));
        }

        [Test]
        public void Install_ShippedFileDeletedByUser_IsNotBroughtBack()
        {
            PluginInstallation.Install(_engine, _payload);
            File.Delete(InstalledPath(ScriptPath));
            WritePayload(ScriptPath, "-- shipped script v2");

            var report = PluginInstallation.Install(_engine, _payload);

            Assert.That(report.SkippedDeleted, Does.Contain(ScriptPath));
            Assert.That(File.Exists(InstalledPath(ScriptPath)), Is.False);

            Assert.That(PluginInstallation.MissingBundledContent(_engine, _payload), Is.EquivalentTo(new[] { ScriptPath }));
            // Still remembered, so the next update leaves it alone as well rather than treating it as new.
            var manifest = PluginDeployManifest.Load(_engine);
            Assert.That(manifest.Files.ContainsKey(ScriptPath), Is.True);
        }

        [Test]
        public void Install_FileAlreadyIdenticalToPayload_IsLeftAloneAndAdopted()
        {
            WriteInstalled(ScriptPath, "-- shipped script v1"); // same content, put there by hand

            var report = PluginInstallation.Install(_engine, _payload);

            Assert.That(report.Updated, Does.Not.Contain(ScriptPath));
            Assert.That(report.UpdatedWithBackup, Is.Empty);
            Assert.That(BackupsOf(ScriptPath), Is.Empty);

            var manifest = PluginDeployManifest.Load(_engine);
            Assert.That(manifest.Files.ContainsKey(ScriptPath), Is.True);
        }

        [Test]
        public void Install_UserFileUnderAShippedName_IsTreatedAsTheirs()
        {
            WriteInstalled(ScriptPath, "-- a script of my own that happens to share the name");

            var report = PluginInstallation.Install(_engine, _payload);
            Assert.That(report.InstalledAlongside.Single().BundledPath, Is.EqualTo(BundledScriptPath));
            Assert.That(InstalledText(ScriptPath), Is.EqualTo("-- a script of my own that happens to share the name"));
            Assert.That(InstalledText(BundledScriptPath), Is.EqualTo("-- shipped script v1"));
        }

        [Test]
        public void Install_FileDroppedFromBundle_Unmodified_IsRemoved()
        {
            PluginInstallation.Install(_engine, _payload);
            File.Delete(PayloadPath(ScriptPath));

            var report = PluginInstallation.Install(_engine, _payload);

            Assert.That(report.Removed, Does.Contain(ScriptPath));
            Assert.That(File.Exists(InstalledPath(ScriptPath)), Is.False);
            Assert.That(PluginDeployManifest.Load(_engine).Files.ContainsKey(ScriptPath), Is.False);
        }

        [Test]
        public void Install_FileDroppedFromBundle_Modified_IsKeptAndReleased()
        {
            PluginInstallation.Install(_engine, _payload);
            WriteInstalled(ScriptPath, "-- my own tweaks");
            File.Delete(PayloadPath(ScriptPath));

            var report = PluginInstallation.Install(_engine, _payload);

            Assert.That(report.Released, Does.Contain(ScriptPath));
            Assert.That(report.Removed, Does.Not.Contain(ScriptPath));
            Assert.That(InstalledText(ScriptPath), Is.EqualTo("-- my own tweaks"));
            Assert.That(PluginDeployManifest.Load(_engine).Files.ContainsKey(ScriptPath), Is.False);
        }

        [Test]
        public void Install_RunAgainWithTheSameBundle_DoesNothing()
        {
            PluginInstallation.Install(_engine, _payload);

            var report = PluginInstallation.Install(_engine, _payload);

            Assert.That(report.Success, Is.True);
            Assert.That(report.ChangedAnything, Is.False);
            Assert.That(BackupsOf(ScriptPath), Is.Empty);
        }

        [Test]
        public void Install_PluginItself_IsNeverBackedUp()
        {
            PluginInstallation.Install(_engine, _payload);
            WriteInstalled(PluginInstallation.PluginRelativePath, "someone replaced the dll");
            WritePayload(PluginInstallation.PluginRelativePath, "plugin v2");

            var report = PluginInstallation.Install(_engine, _payload);

            Assert.That(report.Updated, Does.Contain(PluginInstallation.PluginRelativePath));
            Assert.That(report.UpdatedWithBackup, Is.Empty);
            Assert.That(InstalledText(PluginInstallation.PluginRelativePath), Is.EqualTo("plugin v2"));
            Assert.That(BackupsOf(PluginInstallation.PluginRelativePath), Is.Empty);
        }

        [Test]
        public void Install_WithoutAManifest_TreatsWhatIsThereAsTheUsers()
        {
            PluginInstallation.Install(_engine, _payload);
            File.Delete(PluginDeployManifest.PathFor(_engine));
            WritePayload(ScriptPath, "-- shipped script v2");

            var report = PluginInstallation.Install(_engine, _payload);
            Assert.That(report.InstalledAlongside.Single().BundledPath, Is.EqualTo(BundledScriptPath));
            Assert.That(InstalledText(ScriptPath), Is.EqualTo("-- shipped script v1"));
        }

        [Test]
        public void Install_CorruptManifest_IsTreatedAsNoManifest()
        {
            PluginInstallation.Install(_engine, _payload);

            var path = PluginDeployManifest.PathFor(_engine);
            File.WriteAllText(path, "{ this is not json");
            WritePayload(ScriptPath, "-- shipped script v2");

            string context = null;
            Exception error = null;

            void RecordWarning(string message, Exception exception)
            {
                context = message;
                error = exception;
            }

            PluginDeployManifest.LoadWarning += RecordWarning;

            try
            {
                var report = PluginInstallation.Install(_engine, _payload);

                Assert.That(report.Success, Is.True);
                Assert.That(report.InstalledAlongside.Single().BundledPath, Is.EqualTo(BundledScriptPath));
                Assert.That(PluginDeployManifest.Load(_engine).Files.ContainsKey(BundledScriptPath), Is.True);
                Assert.That(context, Does.Contain(path));
                Assert.That(error, Is.InstanceOf<JsonException>());
            }
            finally
            {
                PluginDeployManifest.LoadWarning -= RecordWarning;
            }
        }

        [Test]
        public void Load_InvalidVariantReportsThePathAndReason()
        {
            var manifest = new PluginDeployManifest();
            var invalidVariant = "TweakerStuff/Scripts/CON.lua";
            manifest.Variants[ScriptPath] = invalidVariant;
            manifest.Save(_engine);

            string context = null;
            Exception error = null;

            void RecordWarning(string message, Exception exception)
            {
                context = message;
                error = exception;
            }

            PluginDeployManifest.LoadWarning += RecordWarning;

            try
            {
                var loaded = PluginDeployManifest.Load(_engine);

                Assert.That(loaded.Exists, Is.True);
                Assert.That(loaded.Variants, Is.Empty);
                Assert.That(context, Does.Contain(PluginDeployManifest.PathFor(_engine)));
                Assert.That(error?.Message, Does.Contain(invalidVariant));
            }
            finally
            {
                PluginDeployManifest.LoadWarning -= RecordWarning;
            }
        }

        [Test]
        public void Install_EditedSkyDirectory_KeepsAllOfTheLocalPackageTogether()
        {
            var sky = SkyPaths.SkyboxesRelativeFolder + "Canvas.sky";
            var bundled = SkyPaths.SkyboxesRelativeFolder + "Canvas (bundled).sky";

            WritePayload(sky + "/Config.json", "config one");
            WritePayload(sky + "/shaders/sky.hlsl", "shader one");
            PluginInstallation.Install(_engine, _payload);

            WriteInstalled(sky + "/shaders/sky.hlsl", "local shader");
            WritePayload(sky + "/Config.json", "config two");
            WritePayload(sky + "/shaders/sky.hlsl", "shader two");

            var report = PluginInstallation.Install(_engine, _payload);

            Assert.That(report.Success, Is.True);
            Assert.That(report.InstalledAlongside.Single().BundledPath, Is.EqualTo(bundled));
            Assert.That(InstalledText(sky + "/Config.json"), Is.EqualTo("config one"));
            Assert.That(InstalledText(sky + "/shaders/sky.hlsl"), Is.EqualTo("local shader"));
            Assert.That(InstalledText(bundled + "/Config.json"), Is.EqualTo("config two"));
            Assert.That(InstalledText(bundled + "/shaders/sky.hlsl"), Is.EqualTo("shader two"));
        }

        [Test]
        public void Install_IntoSomethingThatIsNotTheEngineFolder_Fails()
        {
            var notTheGame = Path.Combine(_root, "somewhere else");
            Directory.CreateDirectory(notTheGame);

            var report = PluginInstallation.Install(notTheGame, _payload);

            Assert.That(report.Success, Is.False);
            Assert.That(report.ChangedAnything, Is.False);
        }

        [Test]
        public void Install_WithoutAPayloadFolder_Fails()
        {
            var report = PluginInstallation.Install(_engine, Path.Combine(_root, "no payload here"));

            Assert.That(report.Success, Is.False);
            Assert.That(PluginInstallation.IsInstalled(_engine), Is.False);
        }

        [Test]
        public void Uninstall_TakesTheDllAndNothingElse()
        {
            PluginInstallation.Install(_engine, _payload);
            var skybox = Path.Combine(_engine, "TweakerStuff", "SkyboxReplacer", "Skyboxes", "mine.sky");
            Directory.CreateDirectory(Path.GetDirectoryName(skybox));
            File.WriteAllText(skybox, "a sky the user downloaded");

            var report = PluginInstallation.Uninstall(_engine);

            Assert.That(report.Success, Is.True);
            Assert.That(report.Removed, Does.Contain(PluginInstallation.PluginRelativePath));
            Assert.That(PluginInstallation.IsInstalled(_engine), Is.False);

            // Everything under TweakerStuff survives - scripts included, even though Tweaker put them there.
            Assert.That(File.Exists(InstalledPath(ScriptPath)), Is.True);
            Assert.That(File.Exists(skybox), Is.True);

            var manifest = PluginDeployManifest.Load(_engine);
            Assert.That(manifest.Files.ContainsKey(PluginInstallation.PluginRelativePath), Is.False);
            Assert.That(manifest.Files.ContainsKey(ScriptPath), Is.True);
        }

        [Test]
        public void Uninstall_WithNothingInstalled_DoesNotCreateAnything()
        {
            var report = PluginInstallation.Uninstall(_engine);

            Assert.That(report.Success, Is.True);
            Assert.That(report.ChangedAnything, Is.False);
            Assert.That(Directory.Exists(Path.Combine(_engine, PluginInstallation.StuffFolderName)), Is.False);
        }

        [Test]
        public void InstallThenUninstallThenInstall_PutsThePluginBack()
        {
            PluginInstallation.Install(_engine, _payload);
            PluginInstallation.Uninstall(_engine);

            var report = PluginInstallation.Install(_engine, _payload);

            Assert.That(report.Added, Does.Contain(PluginInstallation.PluginRelativePath));
            Assert.That(PluginInstallation.IsInstalled(_engine), Is.True);
        }

        [Test]
        public void EngineFolderFromTexturesPath_AnswersOnlyForTheRealThing()
        {
            var textures = Path.Combine(_engine, "textures");
            Directory.CreateDirectory(textures);

            Assert.That(PluginInstallation.EngineFolderFromTexturesPath(textures), Is.EqualTo(_engine));
            Assert.That(PluginInstallation.EngineFolderFromTexturesPath(textures + Path.DirectorySeparatorChar), Is.EqualTo(_engine));
            Assert.That(PluginInstallation.EngineFolderFromTexturesPath(Path.Combine(_root, "elsewhere", "textures")), Is.Null);
            Assert.That(PluginInstallation.EngineFolderFromTexturesPath(null), Is.Null);
            Assert.That(PluginInstallation.EngineFolderFromTexturesPath("   "), Is.Null);
        }

        /// <summary>
        /// The shape a hand-assembled bundle takes when the DLL is dropped at its top instead of into channels\.
        /// Left to run, it would install the DLL to engine\TweakerPlugin.dll - where the game never looks - and
        /// claim every other file it carries in the manifest, which is a licence to delete those later.
        /// </summary>
        [Test]
        public void Install_PayloadWithoutThePluginInChannels_RefusesAndChangesNothing()
        {
            File.Delete(PayloadPath(PluginInstallation.PluginRelativePath));
            WritePayload("TweakerPlugin.dll", "plugin v1, in the wrong place");

            var report = PluginInstallation.Install(_engine, _payload);

            Assert.That(report.Success, Is.False);
            Assert.That(report.Errors.Single().RelativePath, Is.EqualTo(PluginInstallation.PluginRelativePath));
            Assert.That(report.ChangedAnything, Is.False);
            Assert.That(File.Exists(InstalledPath("TweakerPlugin.dll")), Is.False);
            Assert.That(File.Exists(InstalledPath(ScriptPath)), Is.False);
            Assert.That(PluginDeployManifest.Load(_engine).Exists, Is.False);
            Assert.That(PluginInstallation.HasPlugin(_payload), Is.False);
        }

        /// <summary>A bundle Install would refuse can have no update pending, or startup keeps proposing one.</summary>
        [Test]
        public void NeedsUpdate_PayloadWithoutThePlugin_IsFalse()
        {
            File.Delete(PayloadPath(PluginInstallation.PluginRelativePath));

            Assert.That(PluginInstallation.NeedsUpdate(_engine, _payload), Is.False);
        }

        [Test]
        public void NeedsUpdate_NothingInstalledYet_IsTrue()
        {
            Assert.That(PluginInstallation.NeedsUpdate(_engine, _payload), Is.True);
        }

        [Test]
        public void NeedsUpdate_RightAfterInstall_IsFalse()
        {
            PluginInstallation.Install(_engine, _payload);

            Assert.That(PluginInstallation.NeedsUpdate(_engine, _payload), Is.False);
        }

        [Test]
        public void NeedsUpdate_NewerBundle_IsTrue()
        {
            PluginInstallation.Install(_engine, _payload);
            WritePayload(ScriptPath, "-- shipped script v2");

            Assert.That(PluginInstallation.NeedsUpdate(_engine, _payload), Is.True);
        }

        /// <summary>
        /// A shipped file the user deleted stays deleted (§6.3), so an update that would only "restore" it is not
        /// an update at all - and must not be a reason to ask them to close the game.
        /// </summary>
        [Test]
        public void NeedsUpdate_UserDeletedAShippedFile_IsFalse()
        {
            PluginInstallation.Install(_engine, _payload);
            File.Delete(InstalledPath(ScriptPath));

            Assert.That(PluginInstallation.NeedsUpdate(_engine, _payload), Is.False);
        }

        /// <summary>
        /// A file the user edited and the bundle no longer ships is only forgotten by the manifest - nothing on
        /// disk moves, so nothing needs the game closed.
        /// </summary>
        [Test]
        public void NeedsUpdate_DroppedButUserModifiedFile_IsFalse()
        {
            PluginInstallation.Install(_engine, _payload);
            File.Delete(PayloadPath(ScriptPath));
            WriteInstalled(ScriptPath, "-- my own version");

            Assert.That(PluginInstallation.NeedsUpdate(_engine, _payload), Is.False);
        }

        [Test]
        public void NeedsUpdate_DroppedAndUntouchedFile_IsTrue()
        {
            PluginInstallation.Install(_engine, _payload);
            File.Delete(PayloadPath(ScriptPath));

            Assert.That(PluginInstallation.NeedsUpdate(_engine, _payload), Is.True);
        }

        [Test]
        public void NeedsUpdate_NoEngineOrNoPayload_IsFalse()
        {
            Assert.That(PluginInstallation.NeedsUpdate(Path.Combine(_root, "nowhere"), _payload), Is.False);
            Assert.That(PluginInstallation.NeedsUpdate(_engine, Path.Combine(_root, "nowhere")), Is.False);
        }

        /// <summary>
        /// Both readers go through FileVersionInfo, which has nothing to say about the plain text files these
        /// tests ship - the point being that "no version" is a null, not a throw.
        /// </summary>
        [Test]
        public void Versions_AreNullForFilesWithoutAVersionResource()
        {
            Assert.That(PluginInstallation.InstalledVersion(_engine), Is.Null);
            PluginInstallation.Install(_engine, _payload);

            Assert.That(PluginInstallation.InstalledVersion(_engine), Is.Null);
            Assert.That(PluginInstallation.PayloadVersion(_payload), Is.Null);
            Assert.That(PluginInstallation.PayloadVersion(Path.Combine(_root, "nowhere")), Is.Null);
            Assert.That(PluginInstallation.PayloadVersion(null), Is.Null);
        }

        private string PayloadPath(string relativePath)
        {
            return Path.Combine(_payload, relativePath.Replace('/', Path.DirectorySeparatorChar));
        }

        private string InstalledPath(string relativePath)
        {
            return Path.Combine(_engine, relativePath.Replace('/', Path.DirectorySeparatorChar));
        }

        private string InstalledText(string relativePath)
        {
            return File.ReadAllText(InstalledPath(relativePath));
        }

        private void WritePayload(string relativePath, string content)
        {
            var path = PayloadPath(relativePath);
            Directory.CreateDirectory(Path.GetDirectoryName(path));
            File.WriteAllText(path, content);
        }

        private void WriteInstalled(string relativePath, string content)
        {
            var path = InstalledPath(relativePath);
            Directory.CreateDirectory(Path.GetDirectoryName(path));
            File.WriteAllText(path, content);
        }

        /// <summary>Every ".old*" file sitting next to the given installed file.</summary>
        private string[] BackupsOf(string relativePath)
        {
            var path = InstalledPath(relativePath);
            var directory = Path.GetDirectoryName(path);
            if (!Directory.Exists(directory))
                return Array.Empty<string>();

            return Directory.GetFiles(directory, Path.GetFileName(path) + ".old*").ToArray();
        }
    }
}
