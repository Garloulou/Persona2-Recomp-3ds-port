using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Drawing;
using System.IO;
using System.Text;
using System.Text.RegularExpressions;
using System.Threading;
using System.Windows.Forms;

internal sealed class AndroidLauncher : Form
{
    private static readonly string Package = AppDomain.CurrentDomain.BaseDirectory;
    private static readonly string Source = Path.Combine(Package, "source");
    private static readonly string Inspector = Path.Combine(Package, "DiscInspector.exe");
    private static readonly string Bootstrap = Path.Combine(Source, "profiles/p2_common/packaging/android/android_bootstrap.ps1");
    private static readonly string Work = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData), "Persona2Recompiler");
    private static readonly Color Background = Color.FromArgb(20, 24, 33);
    private static readonly Color PanelColor = Color.FromArgb(32, 39, 53);
    private static readonly Color Foreground = Color.FromArgb(240, 242, 248);
    private static readonly Color Secondary = Color.FromArgb(184, 195, 212);
    private static readonly Color Accent = Color.FromArgb(233, 191, 117);

    private readonly TextBox dump = new TextBox();
    private readonly TextBox saves = new TextBox();
    private readonly TextBox sdkBox = new TextBox();
    private string decryptScript = "";
    private string decryptPython = "";
    private readonly TextBox log = new TextBox();
    private readonly Label status = new Label();
    private readonly ProgressBar progress = new ProgressBar();
    private readonly Button build = new Button();
    private readonly Button deploy = new Button();
    private readonly Button folder = new Button();
    private readonly CheckBox installUsb = new CheckBox();
    private readonly CheckBox optimizeRelease = new CheckBox();
    private readonly List<Button> inputButtons = new List<Button>();
    private readonly List<CheckBox> patches = new List<CheckBox>();
    private string profile = "";
    private string disc = "";
    private Process worker;
    private StreamWriter buildLog;
    private bool deployingOnly;

    [STAThread]
    private static int Main(string[] args)
    {
        if (args.Length == 1 && args[0] == "--check")
        {
            try
            {
                foreach (string image in new[] { "p2is", "p2ep" })
                    using (Image.FromFile(CoverPath(image))) { }
                return File.Exists(Inspector) && File.Exists(Bootstrap) ? 0 : 1;
            }
            catch (Exception) { return 1; }
        }
        if (args.Length == 2 && args[0] == "--inspect-iso")
        {
            string result;
            bool recognized = Inspect(args[1], out result);
            Console.Write(result);
            return recognized ? 0 : 1;
        }
        Application.EnableVisualStyles();
        Application.SetCompatibleTextRenderingDefault(false);
        bool acquired;
        using (var single = new Mutex(true, @"Local\Persona2AndroidRecompilerSetup", out acquired))
        {
            if (!acquired)
            {
                MessageBox.Show("The Persona 2 Android Recompiler is already open.", "Persona 2 Android Recompiler");
                return 1;
            }
            Application.Run(new AndroidLauncher(args.Length == 1 && args[0] == "--smoke-ui"));
            return 0;
        }
    }

    private AndroidLauncher(bool smoke)
    {
        Text = "Persona 2 PSP Android Recompiler";
        if (File.Exists(Inspector)) Icon = Icon.ExtractAssociatedIcon(Inspector);
        BackColor = Background;
        ForeColor = Foreground;
        Font = new Font("Segoe UI", 10);
        StartPosition = FormStartPosition.CenterScreen;
        MinimumSize = new Size(850, 790);
        ClientSize = new Size(940, 790);
        AutoScaleMode = AutoScaleMode.Dpi;

        var root = new TableLayoutPanel { Dock = DockStyle.Fill, Padding = new Padding(25), ColumnCount = 2, RowCount = 2 };
        root.ColumnStyles.Add(new ColumnStyle(SizeType.Absolute, 255));
        root.ColumnStyles.Add(new ColumnStyle(SizeType.Percent, 100));
        root.RowStyles.Add(new RowStyle(SizeType.Absolute, 82));
        root.RowStyles.Add(new RowStyle(SizeType.Percent, 100));
        Controls.Add(root);

        var header = new Panel { Dock = DockStyle.Fill };
        header.Controls.Add(Title("Persona 2 Android Recompiler", 27, Foreground, 0, 0, 760));
        header.Controls.Add(Title("Build an ARM64 Android APK from your Persona 2 PSP disc.", 11, Secondary, 0, 51, 760));
        root.Controls.Add(header, 0, 0);
        root.SetColumnSpan(header, 2);

        var art = new FlowLayoutPanel { Dock = DockStyle.Fill, FlowDirection = FlowDirection.TopDown, WrapContents = false };
        AddCover(art, "p2is", "Innocent Sin");
        AddCover(art, "p2ep", "Eternal Punishment");
        root.Controls.Add(art, 0, 1);

        var form = new TableLayoutPanel { Dock = DockStyle.Fill, ColumnCount = 1 };
        form.ColumnStyles.Add(new ColumnStyle(SizeType.Percent, 100));
        root.Controls.Add(form, 1, 1);

        AddPicker(form, "PSP game dump", dump, "Choose ISO", ChooseDump);
        AddPicker(form, "PSP saves or memory stick (optional)", saves, "Choose folder", ChooseSaves);
        AddPicker(form, "Android SDK folder (optional - auto-detected or downloaded)", sdkBox, "Choose SDK", ChooseSdk);

        var decryptor = new Button();
        ConfigureButton(decryptor, "Decryptor: pspdecrypt (default)", 300, false);
        var decryptOptions = new ContextMenuStrip();
        decryptOptions.Items.Add("Use pspdecrypt (default)", null, delegate {
            decryptScript = "";
            decryptPython = "";
            decryptor.Text = "Decryptor: pspdecrypt (default)";
        });
        decryptOptions.Items.Add("Use a trusted local Python script...", null, delegate {
            using (var script = new OpenFileDialog { Filter = "Python script (*.py)|*.py", Title = "Select your trusted local decryptor script" })
            using (var python = new OpenFileDialog { Filter = "Python interpreter (python.exe;python3.exe)|python.exe;python3.exe",
                                                     Title = "Select Python with the script's dependencies installed" })
            {
                if (script.ShowDialog(this) != DialogResult.OK || python.ShowDialog(this) != DialogResult.OK) return;
                decryptScript = script.FileName;
                decryptPython = python.FileName;
                decryptor.Text = "Decryptor: " + Path.GetFileName(decryptScript);
            }
        });
        decryptor.Click += delegate { decryptOptions.Show(decryptor, 0, decryptor.Height); };
        inputButtons.Add(decryptor);
        form.Controls.Add(decryptor);

        form.Controls.Add(new Label { Text = "Optional patches", AutoSize = true, Font = new Font(Font, FontStyle.Bold), Margin = new Padding(0, 8, 0, 2) });
        var choices = new FlowLayoutPanel { Dock = DockStyle.Top, Height = 96, BackColor = PanelColor, Padding = new Padding(8), AutoScroll = true };
        AddPatch(choices, "undub", "Japanese voices (undub)", "ULUS10584");
        AddPatch(choices, "theatre", "Climax Theatre", "ULUS10584|ULES01557");
        AddPatch(choices, "is-hd", "HD interface", "ULUS10584");
        AddPatch(choices, "portraits", "Upscaled portraits", "ULUS10584");
        AddPatch(choices, "is-prompts", "Xbox button prompts", "ULUS10584");
        AddPatch(choices, "english", "English translation", "NPJH50581");
        AddPatch(choices, "ep-hd", "PPSSPP HD textures", "p2ep");
        AddPatch(choices, "ep-prompts", "Xbox button prompts", "p2ep");
        AddPatch(choices, "ep-opening", "Restored opening", "p2ep");
        AddPatch(choices, "autosave", "Auto-Save & Quick-Resume", "p2is|p2ep");
        form.Controls.Add(choices);

        var optionsPanel = new FlowLayoutPanel { Dock = DockStyle.Top, Height = 58, Padding = new Padding(0, 6, 0, 2) };
        installUsb.Text = "Install APK and game files to phone via USB (ADB) after build";
        installUsb.AutoSize = true;
        installUsb.ForeColor = Foreground;
        optimizeRelease.Text = "Full ARM64 optimization (-O2, recommended for smooth mobile FPS)";
        optimizeRelease.AutoSize = true;
        optimizeRelease.Checked = true;
        optimizeRelease.ForeColor = Foreground;
        optionsPanel.Controls.Add(optimizeRelease);
        optionsPanel.Controls.Add(installUsb);
        form.Controls.Add(optionsPanel);

        var actions = new FlowLayoutPanel { Dock = DockStyle.Top, Height = 50, Padding = new Padding(0, 4, 0, 1) };
        ConfigureButton(build, "Build Android APK", 160, true);
        ConfigureButton(deploy, "Install last build (USB)", 185, false);
        ConfigureButton(folder, "Open APK folder", 150, false);
        actions.Controls.AddRange(new Control[] { build, deploy, folder });
        build.Click += StartBuild;
        deploy.Click += StartDeployOnly;
        folder.Click += delegate {
            if (worker == null) OpenLastBuildFolder();
            else CancelBuild();
        };
        build.EnabledChanged += delegate {
            folder.Text = worker == null ? "Open APK folder" : "Cancel build";
        };
        form.Controls.Add(actions);

        status.Dock = DockStyle.Top;
        status.Height = 28;
        status.Text = "Choose a PSP ISO to build an Android APK.";
        form.Controls.Add(status);
        progress.Dock = DockStyle.Top;
        progress.Height = 8;
        form.Controls.Add(progress);

        log.Multiline = true;
        log.ReadOnly = true;
        log.ScrollBars = ScrollBars.Vertical;
        log.Font = new Font("Consolas", 9);
        log.BackColor = PanelColor;
        log.ForeColor = Secondary;
        log.BorderStyle = BorderStyle.None;
        log.Height = 88;
        log.Margin = new Padding(0, 8, 0, 0);
        log.Dock = DockStyle.Top;
        form.Controls.Add(log);

        RefreshState();
        FormClosing += delegate(object sender, FormClosingEventArgs e)
        {
            if (worker == null) return;
            e.Cancel = true;
            status.Text = "The build is still running. Use Cancel build to stop it.";
        };
        if (smoke)
        {
            var timer = new System.Windows.Forms.Timer { Interval = 700 };
            timer.Tick += delegate { timer.Stop(); timer.Dispose(); Close(); };
            Shown += delegate { timer.Start(); };
        }
    }

    private static Label Title(string text, int size, Color color, int x, int y, int width)
    {
        return new Label { Text = text, Font = new Font("Segoe UI", size), ForeColor = color, Left = x, Top = y, Width = width, Height = 47 };
    }

    private static string CoverPath(string name)
    {
        return Path.Combine(Source, "docs", "images", name + "_cover.jpg");
    }

    private static void AddCover(FlowLayoutPanel art, string name, string caption)
    {
        var card = new Panel { Width = 229, Height = 270, BackColor = PanelColor, Margin = new Padding(0, 0, 0, 12) };
        var image = new PictureBox { Left = 8, Top = 8, Width = 213, Height = 220, SizeMode = PictureBoxSizeMode.Zoom };
        try { image.Image = Image.FromFile(CoverPath(name)); }
        catch (FileNotFoundException) { image.BackColor = Background; }
        card.Controls.Add(image);
        card.Controls.Add(Title(caption, 12, Foreground, 10, 236, 210));
        art.Controls.Add(card);
    }

    private static void ConfigureButton(Button button, string text, int width, bool primary)
    {
        button.Text = text;
        button.Width = width;
        button.Height = 34;
        button.BackColor = primary ? Accent : PanelColor;
        button.ForeColor = primary ? Background : Foreground;
        button.FlatStyle = FlatStyle.Flat;
        button.FlatAppearance.BorderSize = 0;
    }

    private void AddPicker(TableLayoutPanel form, string label, TextBox field, string action, EventHandler choose)
    {
        form.Controls.Add(new Label { Text = label, AutoSize = true, Font = new Font(Font, FontStyle.Bold) });
        var line = new TableLayoutPanel { Dock = DockStyle.Top, ColumnCount = 2, Height = 40, Margin = new Padding(0) };
        line.ColumnStyles.Add(new ColumnStyle(SizeType.Percent, 100));
        line.ColumnStyles.Add(new ColumnStyle(SizeType.Absolute, 135));
        field.Dock = DockStyle.Fill;
        field.ReadOnly = true;
        field.BackColor = PanelColor;
        field.ForeColor = Foreground;
        field.BorderStyle = BorderStyle.FixedSingle;
        field.Margin = new Padding(0, 4, 9, 0);
        line.Controls.Add(field, 0, 0);
        var button = new Button();
        ConfigureButton(button, action, 128, false);
        button.Click += choose;
        inputButtons.Add(button);
        line.Controls.Add(button, 1, 0);
        form.Controls.Add(line);
        if (field == saves)
        {
            var clear = new Button();
            ConfigureButton(clear, "Clear saves", 112, false);
            clear.Click += delegate { saves.Clear(); };
            inputButtons.Add(clear);
            form.Controls.Add(clear);
        }
    }

    private void AddPatch(FlowLayoutPanel panel, string key, string label, string supported)
    {
        var patch = new CheckBox { Name = key, Text = label, Tag = supported, Width = 222, Height = 26, Margin = new Padding(3, 0, 3, 0) };
        patches.Add(patch);
        panel.Controls.Add(patch);
    }

    private void RefreshState()
    {
        bool idle = worker == null;
        foreach (CheckBox patch in patches)
        {
            string[] tags = ((string)patch.Tag).Split('|');
            patch.Visible = (Array.IndexOf(tags, disc) >= 0 || Array.IndexOf(tags, profile) >= 0) && profile != "";
            patch.Enabled = idle;
        }
        installUsb.Enabled = idle;
        optimizeRelease.Enabled = idle;
        build.Enabled = profile != "" && idle;
        bool hasLast = LastApk() != null;
        deploy.Enabled = idle && hasLast;
        if (idle) folder.Enabled = hasLast;
        else folder.Enabled = true;
    }

    private void ChooseDump(object sender, EventArgs e)
    {
        using (var dialog = new OpenFileDialog { Filter = "PSP disc image (*.iso)|*.iso", Title = "Choose your PSP game dump" })
        {
            if (dialog.ShowDialog(this) != DialogResult.OK) return;
            dump.Text = dialog.FileName;
        }
        string result;
        profile = "";
        disc = "";
        foreach (CheckBox patch in patches) patch.Checked = false;
        if (Inspect(dump.Text, out result))
        {
            disc = Regex.Match(result, @"disc_id=([A-Z0-9]+)").Groups[1].Value;
            profile = Regex.Match(result, @"profile=(p2is|p2ep)").Groups[1].Value;
            status.Text = (profile == "p2is" ? "Innocent Sin" : "Eternal Punishment") + "  /  " + disc;
            foreach (CheckBox patch in patches) if (patch.Name == "autosave") patch.Checked = true;
        }
        else status.Text = "This ISO could not be recognized as a supported Persona 2 disc.";
        log.Text = result.Trim();
        progress.Value = 0;
        RefreshState();
    }

    private void ChooseSaves(object sender, EventArgs e)
    {
        using (var dialog = new FolderBrowserDialog { Description = "Choose a PSP memory-stick copy, SAVEDATA folder or save slot.", ShowNewFolderButton = false })
        {
            if (dialog.ShowDialog(this) == DialogResult.OK) saves.Text = dialog.SelectedPath;
        }
    }

    private void ChooseSdk(object sender, EventArgs e)
    {
        using (var dialog = new FolderBrowserDialog { Description = "Choose an Android SDK directory containing ndk, platforms, and build-tools.", ShowNewFolderButton = false })
        {
            if (dialog.ShowDialog(this) == DialogResult.OK) sdkBox.Text = dialog.SelectedPath;
        }
    }

    private static string Quote(string argument)
    {
        return "\"" + Regex.Replace(argument, @"(\\*)""|(\\+)$", match =>
            match.Groups[1].Success ? match.Groups[1].Value + match.Groups[1].Value + "\\\"" : match.Value + match.Value) + "\"";
    }

    private static ProcessStartInfo Command(string program, string arguments)
    {
        return new ProcessStartInfo(program, arguments) {
            UseShellExecute = false, CreateNoWindow = true,
            RedirectStandardOutput = true, RedirectStandardError = true,
            StandardOutputEncoding = Encoding.UTF8, StandardErrorEncoding = Encoding.UTF8
        };
    }

    private static bool Inspect(string path, out string result)
    {
        try
        {
            using (Process inspector = Process.Start(Command(Inspector, "--inspect-iso " + Quote(path))))
            {
                result = inspector.StandardOutput.ReadToEnd();
                result = Regex.Replace(result, @"\bdisc_id=([A-Z0-9]+)-([0-9]+)\b", "disc_id=$1$2");
                inspector.WaitForExit();
                return inspector.ExitCode == 0 && result.StartsWith("valid=1", StringComparison.Ordinal);
            }
        }
        catch (Exception exc) { result = exc.Message; return false; }
    }

    private void StartBuild(object sender, EventArgs e)
    {
        var selected = new List<string>();
        foreach (CheckBox patch in patches)
            if (patch.Visible && patch.Checked) selected.Add(patch.Name);
        string arguments = "-NoLogo -NoProfile -NonInteractive -ExecutionPolicy Bypass -File " +
            Quote(Bootstrap) + " -Dump " + Quote(dump.Text) +
            " -Optimization " + (optimizeRelease.Checked ? "2" : "0");
        if (saves.Text.Length != 0) arguments += " -Saves " + Quote(saves.Text);
        if (sdkBox.Text.Length != 0) arguments += " -Sdk " + Quote(sdkBox.Text);
        if (decryptScript.Length != 0)
            arguments += " -PythonDecryptScript " + Quote(decryptScript) + " -PythonDecryptInterpreter " + Quote(decryptPython);
        if (selected.Count != 0) arguments += " -Patches " + Quote(string.Join(",", selected.ToArray()));
        if (installUsb.Checked) arguments += " -Install";
        deployingOnly = false;
        RunBootstrap(arguments, "Starting Android build");
    }

    private void StartDeployOnly(object sender, EventArgs e)
    {
        string arguments = "-NoLogo -NoProfile -NonInteractive -ExecutionPolicy Bypass -File " +
            Quote(Bootstrap) + " -DeployOnly";
        if (sdkBox.Text.Length != 0) arguments += " -Sdk " + Quote(sdkBox.Text);
        deployingOnly = true;
        RunBootstrap(arguments, "Installing APK and game files via USB");
    }

    private void RunBootstrap(string arguments, string initialStatus)
    {
        try
        {
            string powershell = Path.Combine(Environment.SystemDirectory, "WindowsPowerShell", "v1.0", "powershell.exe");
            worker = new Process { StartInfo = Command(powershell, arguments), EnableRaisingEvents = true };
            worker.OutputDataReceived += ReadBuildOutput;
            worker.ErrorDataReceived += ReadBuildOutput;
            worker.Exited += BuildExited;
            Directory.CreateDirectory(Work);
            buildLog = new StreamWriter(Path.Combine(Work, "AndroidSetup.log"), false, Encoding.UTF8);
            log.Clear();
            progress.Value = 0;
            status.Text = initialStatus;
            worker.Start();
            worker.BeginOutputReadLine();
            worker.BeginErrorReadLine();
            foreach (Button button in inputButtons) button.Enabled = false;
            RefreshState();
        }
        catch (Exception exc)
        {
            if (worker != null) worker.Dispose();
            if (buildLog != null) { buildLog.Dispose(); buildLog = null; }
            worker = null;
            status.Text = "Android build could not start.";
            log.AppendText(exc.Message);
            RefreshState();
        }
    }

    private void CancelBuild()
    {
        try
        {
            if (worker.HasExited) return;
            string taskkill = Path.Combine(Environment.SystemDirectory, "taskkill.exe");
            using (Process.Start(new ProcessStartInfo(taskkill, "/F /T /PID " + worker.Id) {
                UseShellExecute = false, CreateNoWindow = true
            })) { }
            status.Text = "Stopping Android build";
        }
        catch (Exception exc) { status.Text = exc.Message; }
    }

    private void ReadBuildOutput(object sender, DataReceivedEventArgs e)
    {
        if (e.Data == null || IsDisposed) return;
        BeginInvoke(new Action(delegate
        {
            if (buildLog != null) buildLog.WriteLine(e.Data);
            if (e.Data.StartsWith("##step|", StringComparison.Ordinal))
            {
                string[] fields = e.Data.Split(new[] { '|' }, 3);
                int value;
                if (fields.Length == 3 && int.TryParse(fields[1], out value) && value >= 0 && value <= 100)
                {
                    progress.Value = value;
                    status.Text = fields[2];
                }
            }
            else
            {
                if (progress.Value >= 66 && progress.Value < 90)
                {
                    Match ninja = Regex.Match(e.Data, @"^\[(\d+)/(\d+)\]");
                    int done, total;
                    if (ninja.Success && int.TryParse(ninja.Groups[1].Value, out done) &&
                        int.TryParse(ninja.Groups[2].Value, out total) && total > 0 && done <= total)
                    {
                        progress.Value = Math.Max(progress.Value, 66 + done * 23 / total);
                        status.Text = "Compiling Android ARM64 library (" + done + " of " + total + ")";
                    }
                }
                if (log.TextLength > 65000)
                {
                    log.Select(0, 12000);
                    log.SelectedText = "";
                }
                log.AppendText(e.Data + Environment.NewLine);
            }
        }));
    }

    private void BuildExited(object sender, EventArgs e)
    {
        var process = (Process)sender;
        process.WaitForExit();
        int code = process.ExitCode;
        BeginInvoke(new Action(delegate {
            process.Dispose();
            if (buildLog != null) { buildLog.Dispose(); buildLog = null; }
            worker = null;
            foreach (Button button in inputButtons) button.Enabled = true;
            RefreshState();
            if (code == 0)
                status.Text = deployingOnly ? "Installed APK and game files to device." : "Android APK ready. Use Install last build or Open APK folder.";
            else
                status.Text = "Android build stopped. The log shows where it failed.";
        }));
    }

    private static string LastApk()
    {
        try
        {
            string jsonPath = Path.Combine(Work, "LastAndroidBuild.json");
            if (!File.Exists(jsonPath)) return null;
            Match m = Regex.Match(File.ReadAllText(jsonPath), "\"apk\"\\s*:\\s*\"([^\"]+)\"");
            if (!m.Success) return null;
            string apk = m.Groups[1].Value.Replace("\\\\", "\\");
            string home = Path.GetFullPath(Work) + Path.DirectorySeparatorChar;
            return Path.GetFullPath(apk).StartsWith(home, StringComparison.OrdinalIgnoreCase) && File.Exists(apk) ? apk : null;
        }
        catch (IOException) { return null; }
        catch (ArgumentException) { return null; }
    }

    private void OpenLastBuildFolder()
    {
        string apk = LastApk();
        if (apk == null) return;
        string folderPath = Path.GetDirectoryName(apk);
        try { Process.Start(new ProcessStartInfo(folderPath) { WorkingDirectory = folderPath, UseShellExecute = true }); }
        catch (Exception exc) { status.Text = exc.Message; }
    }
}
