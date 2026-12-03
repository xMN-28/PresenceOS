using System.Diagnostics;
using Microsoft.UI;
using Microsoft.UI.Windowing;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Automation;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Input;
using Microsoft.UI.Xaml.Media;
using Microsoft.UI.Xaml.Media.Animation;
using Microsoft.UI.Xaml.Media.Imaging;
using Microsoft.UI.Xaml.Shapes;
using System.Runtime.InteropServices.WindowsRuntime;
using Windows.Foundation;
using Windows.UI;
using WinRT.Interop;

namespace PresenceOS.Fluent;

public sealed class SettingsWindow : Window
{
    private static readonly (string Name, string Icon)[] Pages =
    [
        ("Overview", "\uE80F"), ("Face enrollment", "\uE77B"), ("Camera & seating", "\uE114"),
        ("Protection", "\uEA18"), ("Performance", "\uE9D9"), ("Recovery & remote", "\uE8F8"),
        ("Session history", "\uE81C"), ("General", "\uE713"), ("About", "\uE946")
    ];
    private static readonly string[] Enrollment =
    [
        "Look directly at the camera.", "Look at your main monitor.", "Turn slightly toward the monitor.",
        "Lean back slightly.", "Look slightly downward.", "Capture a view in your usual room lighting."
    ];
    private static readonly uint[] RecoveryKeys = [190,188,110,116,117,118,119,120,121,122];
    private readonly nint _hwnd;
    private readonly Engine _engine;
    private readonly ListView _navigation = new() { SelectionMode = ListViewSelectionMode.Single };
    private readonly ScrollViewer _scroll = new() { HorizontalScrollBarVisibility = ScrollBarVisibility.Disabled };
    private readonly Microsoft.UI.Dispatching.DispatcherQueueTimer _timer;
    private readonly Dictionary<Field, Func<uint>> _edits = [];
    private readonly bool _animate = new Windows.UI.ViewManagement.UISettings().AnimationsEnabled;
    private Snapshot _status = new();
    private int _page = -1;
    private bool _ready, _leased, _selectingSeat;
    private DateTime _lastLease;
    private uint _frameWidth, _frameHeight;
    private float[]? _editedSeat;
    private Point _seatAnchor;
    private StackPanel _pageContent = new();
    private TextBlock? _state, _detail, _metrics, _event, _identity, _cameraDetails, _setup, _notice;
    private Button? _pause, _lock, _retry, _sample, _begin, _cancel, _delete, _test;
    private ToggleSwitch? _gaming;
    private ProgressRing? _spinner;
    private FontIcon? _shield;
    private ComboBox? _devices;
    private string _deviceList = "";
    private Border? _previewBorder;
    private Canvas? _previewCanvas;
    private Image? _image;
    private TextBlock? _waitingPreview;
    private WriteableBitmap? _bitmap;

    public SettingsWindow()
    {
        Title = "PresenceOS";
        SystemBackdrop = new MicaBackdrop { Kind = Microsoft.UI.Composition.SystemBackdrops.MicaKind.BaseAlt };
        _hwnd = WindowNative.GetWindowHandle(this);
        _engine = new Engine(_hwnd);
        _engine.Bind();
        AppWindow.Resize(new Windows.Graphics.SizeInt32(1080, 760));
        var icon = System.IO.Path.GetFullPath(System.IO.Path.Combine(AppContext.BaseDirectory, "..", "presence.ico"));
        if (File.Exists(icon)) AppWindow.SetIcon(icon);
        var shell = new SplitView { DisplayMode = SplitViewDisplayMode.Inline, OpenPaneLength = 224,
            CompactPaneLength = 57, IsPaneOpen = true, Content = _scroll };
        var pane = Column(12);
        pane.Padding = new Thickness(7, 16, 7, 12);
        var brand = Text("PresenceOS", "SubtitleTextBlockStyle");
        brand.Margin = new Thickness(9, 0, 0, 8);
        pane.Children.Add(brand);
        var labels = new List<TextBlock>();
        foreach (var page in Pages)
        {
            var row = Row(12);
            var iconElement = Icon(page.Icon);
            iconElement.Width = 24;
            row.Children.Add(iconElement);
            var textElement = Text(page.Name);
            labels.Add(textElement);
            row.Children.Add(textElement);
            var item = new ListViewItem { Content = row, MinHeight = 41, Padding = new Thickness(9, 6, 9, 6),
                HorizontalContentAlignment = HorizontalAlignment.Stretch };
            AutomationProperties.SetName(item, page.Name);
            _navigation.Items.Add(item);
        }
        _navigation.SelectionChanged += (_, _) =>
        {
            if (_navigation.SelectedIndex >= 0) Navigate(_navigation.SelectedIndex);
        };
        pane.Children.Add(_navigation);
        shell.Pane = pane;
        bool compact = false;
        shell.SizeChanged += (_, e) =>
        {
            bool nextCompact = e.NewSize.Width < 740;
            if (compact == nextCompact) return;
            compact = nextCompact;
            DispatcherQueue.TryEnqueue(() =>
            {
                shell.DisplayMode = compact ? SplitViewDisplayMode.CompactInline : SplitViewDisplayMode.Inline;
                shell.IsPaneOpen = !compact;
                brand.Visibility = compact ? Visibility.Collapsed : Visibility.Visible;
                foreach (var label in labels) label.Visibility = compact ? Visibility.Collapsed : Visibility.Visible;
            });
        };
        Content = shell;
        _navigation.SelectedIndex = 0;
        if (_page < 0) Navigate(0);
        _timer = DispatcherQueue.CreateTimer();
        _timer.Interval = TimeSpan.FromMilliseconds(240);
        _timer.IsRepeating = true;
        _timer.Tick += (_, _) => Refresh();
        _timer.Start();
        Closed += (_, _) =>
        {
            _timer.Stop();
            EndPreview();
            if (_ready && _status.Get(Field.CloseToTray) == 0) _engine.Send(ActionId.Exit);
        };
    }

    private static FontIcon Icon(string glyph) => new() { Glyph = glyph,
        FontFamily = new FontFamily("Segoe Fluent Icons") };
    private static TextBlock Text(string text, string? style = null)
    {
        var block = new TextBlock { Text = text, TextWrapping = TextWrapping.Wrap };
        if (style != null && Application.Current.Resources.TryGetValue(style, out var value) && value is Style resource)
            block.Style = resource;
        else if (style is "TitleTextBlockStyle" or "SubtitleTextBlockStyle")
        {
            block.FontSize = style == "TitleTextBlockStyle" ? 33 : 21;
            block.FontWeight = Microsoft.UI.Text.FontWeights.SemiBold;
        }
        return block;
    }
    private static SolidColorBrush Brush(byte r, byte g, byte b) => new(Color.FromArgb(255, r, g, b));
    private static void Resource(FrameworkElement element, DependencyProperty property, string key)
    {
        if (Application.Current.Resources.TryGetValue(key, out var value)) element.SetValue(property, value);
    }
    private static Border Card(UIElement child, int padding = 22)
    {
        var border = new Border { Child = child, CornerRadius = new CornerRadius(14), Padding = new Thickness(padding),
            BorderThickness = new Thickness(1) };
        Resource(border, Border.BackgroundProperty, "CardBackgroundFillColorDefaultBrush");
        Resource(border, Border.BorderBrushProperty, "CardStrokeColorDefaultBrush");
        return border;
    }
    private static StackPanel Column(double spacing = 10) => new() { Spacing = spacing };
    private static StackPanel Row(double spacing = 9) => new() { Orientation = Orientation.Horizontal, Spacing = spacing };
    private Button Button(string label, Action click, bool accent = false)
    {
        var button = new Button { Content = label };
        if (accent) Resource(button, FrameworkElement.StyleProperty, "AccentButtonStyle");
        button.Click += (_, _) => click();
        return button;
    }
    private void Describe(string title, string description)
    {
        _pageContent.Children.Add(Text(title, "TitleTextBlockStyle"));
        var summary = Text(description, "BodyTextBlockStyle");
        Resource(summary, TextBlock.ForegroundProperty, "TextFillColorSecondaryBrush");
        _pageContent.Children.Add(summary);
    }

    private void Navigate(int page)
    {
        if (_page == page) return;
        EndPreview();
        _page = page;
        _pageContent = Column(14);
        _pageContent.Padding = new Thickness(28, 25, 28, 30);
        _pageContent.MaxWidth = 1140;
        _pageContent.HorizontalAlignment = HorizontalAlignment.Stretch;
        if (_animate) _pageContent.ChildrenTransitions = new TransitionCollection { new EntranceThemeTransition() };
        _scroll.Content = _pageContent;
        if (_scroll.VerticalOffset > 0)
            DispatcherQueue.TryEnqueue(() => _scroll.ChangeView(null, 0, null, true));
        _edits.Clear();
        _editedSeat = null;
        _deviceList = "";
        _state = _detail = _metrics = _event = _identity = _cameraDetails = _setup = _notice = null;
        _pause = _lock = _retry = _sample = _begin = _cancel = _delete = _test = null;
        _gaming = null; _spinner = null; _shield = null; _devices = null;
        _previewBorder = null; _previewCanvas = null; _image = null; _waitingPreview = null; _bitmap = null;
        switch (page)
        {
            case 0: Overview(); break;
            case 1: PreviewPage(true); break;
            case 2: PreviewPage(false); break;
            case 3: Protection(); break;
            case 4: Performance(); break;
            case 5: Recovery(); break;
            case 6: History(); break;
            case 7: General(); break;
            case 8: About(); break;
        }
        _notice = Text("");
        _pageContent.Children.Add(_notice);
        Render();
    }

    private void Overview()
    {
        Describe("Overview", "Desktop protection for this Windows session.");
        var hero = new Grid { ColumnSpacing = 18 };
        hero.ColumnDefinitions.Add(new ColumnDefinition { Width = GridLength.Auto });
        hero.ColumnDefinitions.Add(new ColumnDefinition { Width = new GridLength(1, GridUnitType.Star) });
        var emblem = new Grid { Width = 66, Height = 66, CornerRadius = new CornerRadius(19),
            VerticalAlignment = VerticalAlignment.Center };
        Resource(emblem, Panel.BackgroundProperty, "SubtleFillColorSecondaryBrush");
        _shield = Icon("\uEA18"); _shield.FontSize = 30;
        Resource(_shield, IconElement.ForegroundProperty, "AccentTextFillColorPrimaryBrush");
        _spinner = new ProgressRing { Width = 35, Height = 35 };
        emblem.Children.Add(_shield); emblem.Children.Add(_spinner);
        hero.Children.Add(emblem);
        var status = Column(4);
        status.Children.Add(Text("Protection", "CaptionTextBlockStyle"));
        _state = Text("", "SubtitleTextBlockStyle"); status.Children.Add(_state);
        _detail = Text(""); status.Children.Add(_detail);
        Grid.SetColumn(status, 1); hero.Children.Add(status);
        _pageContent.Children.Add(Card(hero));

        var actions = Row();
        _pause = Button("Pause protection", () => Send(_status.Paused ? ActionId.Resume : ActionId.Pause), true);
        _lock = Button("Soft lock now", ConfirmLock);
        _retry = Button("Retry camera", () => Send(ActionId.Retry));
        actions.Children.Add(_pause); actions.Children.Add(_lock); actions.Children.Add(_retry);
        _pageContent.Children.Add(actions);
        var grid = new Grid { ColumnSpacing = 12, RowSpacing = 12 };
        var session = Column();
        session.Children.Add(Text("Session", "SubtitleTextBlockStyle"));
        _identity = Text(""); session.Children.Add(_identity);
        _gaming = new ToggleSwitch { Header = "Gaming mode" };
        _gaming.Toggled += (_, _) => { if (_ready && _gaming.IsOn != (_status.Get(Field.GameMode) != 0))
            Send(ActionId.ToggleGame); };
        session.Children.Add(_gaming);
        var usage = Column();
        usage.Children.Add(Text("Engine performance", "SubtitleTextBlockStyle"));
        _metrics = Text(""); usage.Children.Add(_metrics);
        TwoCards(grid, Card(session), Card(usage));
        _pageContent.Children.Add(grid);
        var history = Column(6); history.Children.Add(Text("Recent events", "SubtitleTextBlockStyle"));
        _event = Text(""); history.Children.Add(_event);
        _pageContent.Children.Add(Card(history));
    }

    private static void TwoCards(Grid grid, FrameworkElement left, FrameworkElement right)
    {
        grid.ColumnDefinitions.Add(new ColumnDefinition { Width = new GridLength(1, GridUnitType.Star) });
        grid.ColumnDefinitions.Add(new ColumnDefinition { Width = new GridLength(1, GridUnitType.Star) });
        grid.RowDefinitions.Add(new RowDefinition { Height = GridLength.Auto });
        grid.RowDefinitions.Add(new RowDefinition { Height = GridLength.Auto });
        grid.Children.Add(left); grid.Children.Add(right);
        bool vertical = true;
        void Arrange()
        {
            Grid.SetColumnSpan(left, vertical ? 2 : 1);
            Grid.SetColumn(right, vertical ? 0 : 1);
            Grid.SetRow(right, vertical ? 1 : 0);
            Grid.SetColumnSpan(right, vertical ? 2 : 1);
        }
        grid.SizeChanged += (_, e) =>
        {
            bool nextVertical = e.NewSize.Width < 585;
            if (vertical == nextVertical) return;
            vertical = nextVertical;
            grid.DispatcherQueue.TryEnqueue(Arrange);
        };
        Arrange();
    }

    private void PreviewPage(bool enrollment)
    {
        Describe(enrollment ? "Face enrollment" : "Camera & seating", enrollment
            ? "Capture six face views from your usual seat and lighting."
            : "Draw around your usual seating area. A trusted body can move beyond it.");
        var preview = new Grid { MinHeight = 225 };
        _previewBorder = new Border { Background = Brush(16, 22, 31), CornerRadius = new CornerRadius(9), Child = preview };
        _previewBorder.SizeChanged += (_, _) => DispatcherQueue.TryEnqueue(DrawPreview);
        _waitingPreview = Text("Waiting for the camera");
        _waitingPreview.Foreground = Brush(225, 232, 241);
        _waitingPreview.HorizontalAlignment = HorizontalAlignment.Center;
        _waitingPreview.VerticalAlignment = VerticalAlignment.Center;
        _previewCanvas = new Canvas { HorizontalAlignment = HorizontalAlignment.Center,
            VerticalAlignment = VerticalAlignment.Center, Background = new SolidColorBrush(Colors.Transparent) };
        _image = new Image { Stretch = Stretch.Fill, IsHitTestVisible = false };
        preview.Children.Add(_previewCanvas); preview.Children.Add(_waitingPreview);
        if (!enrollment)
        {
            _previewCanvas.PointerPressed += StartSeat;
            _previewCanvas.PointerMoved += MoveSeat;
            _previewCanvas.PointerReleased += (_, e) =>
            {
                MoveSeat(_previewCanvas, e);
                _selectingSeat = false; _previewCanvas.ReleasePointerCapture(e.Pointer);
            };
            _previewCanvas.PointerCaptureLost += (_, _) => _selectingSeat = false;
        }
        var side = Column(12);
        if (enrollment)
        {
            _setup = Text("", "SubtitleTextBlockStyle"); side.Children.Add(_setup);
            _detail = Text(""); side.Children.Add(_detail);
            _begin = Button("Start enrollment", () => Send(ActionId.Enroll), true);
            _sample = Button("Capture sample", () => Send(ActionId.Sample), true);
            _cancel = Button("Cancel enrollment", () => Send(ActionId.CancelEnroll));
            _delete = Button("Delete samples", ConfirmDelete);
            side.Children.Add(_begin); side.Children.Add(_sample); side.Children.Add(_cancel); side.Children.Add(_delete);
        }
        else
        {
            _devices = Select("Camera", ["First available camera"], 0);
            side.Children.Add(_devices);
            side.Children.Add(Choice("Capture size", ["320 × 240", "640 × 480", "1280 × 720"],
                _status.Get(Field.Width) == 320 ? 0 : _status.Get(Field.Width) == 1280 ? 2 : 1,
                selection => { _edits[Field.Width] = () => selection() == 0 ? 320u : selection() == 2 ? 1280u : 640u;
                               _edits[Field.Height] = () => selection() == 0 ? 240u : selection() == 2 ? 720u : 480u; }));
            side.Children.Add(Choice("Rotation", ["0°", "90°", "180°", "270°"], (int)_status.Get(Field.Rotation),
                selection => _edits[Field.Rotation] = () => (uint)selection()));
            side.Children.Add(Toggle("Mirror the preview", Field.Mirror));
            side.Children.Add(Button("Save camera settings", Save, true));
            _test = Button("Test recognition", () => Send(ActionId.Test)); side.Children.Add(_test);
        }
        var grid = new Grid { ColumnSpacing = 14, RowSpacing = 14 };
        TwoCards(grid, Card(_previewBorder, 8), Card(side, 17));
        _pageContent.Children.Add(grid);
        var detail = Column(7);
        detail.Children.Add(Text("Inference diagnostics", "SubtitleTextBlockStyle"));
        _cameraDetails = Text(""); detail.Children.Add(_cameraDetails);
        _pageContent.Children.Add(Card(detail, 18));
    }

    private void Protection()
    {
        Describe("Protection", "Choose the lock behavior and configure authentication.");
        var options = Column(14);
        options.Children.Add(Choice("Display protection", ["Black overlay", "Power off monitors"],
            (int)_status.Get(Field.PowerOff), value => _edits[Field.PowerOff] = () => (uint)value()));
        options.Children.Add(Number("Absence tolerance (ms)", Field.Absence, 500, 10000, 100));
        options.Children.Add(Number("Native Windows lock timeout (minutes, 0 to disable)", Field.NativeTimeout, 0, 240, 1));
        options.Children.Add(Toggle("Mute audio during soft lock", Field.Mute));
        var similarity = new Slider { Header = "Face similarity threshold (%)", Minimum = 36, Maximum = 85,
            StepFrequency = 1, Value = _status.Get(Field.Similarity) };
        AutomationProperties.SetName(similarity, "Face similarity threshold");
        _edits[Field.Similarity] = () => (uint)similarity.Value;
        options.Children.Add(similarity);
        options.Children.Add(Toggle("Offer a head-turn challenge when passive liveness is inconclusive", Field.Challenge));
        SaveCard(options, "Save protection");
    }
    private void Performance()
    {
        Describe("Performance", "Actual engine measurements and CPU inference rate limits.");
        _metrics = Text(""); _pageContent.Children.Add(Card(_metrics));
        var options = Column(12);
        options.Children.Add(Number("Normal presence rate", Field.NormalRate, 1, 8, 1));
        options.Children.Add(Number("Gaming presence rate", Field.GameRate, 1, 8, 1));
        options.Children.Add(Number("Authentication rate limit", Field.AuthRate, 4, 15, 1));
        options.Children.Add(Toggle("Enable gaming mode", Field.GameMode));
        options.Children.Add(Toggle("Detect fullscreen games", Field.AutoGame));
        SaveCard(options, "Save performance");
    }
    private void Recovery()
    {
        Describe("Recovery & remote", "Recover the desktop and pause protection with a key sequence.");
        var options = Column(12);
        options.Children.Add(Text("Ctrl+Alt+F12 is an alternate shortcut. During soft lock, repeat the chosen key just under a second apart."));
        options.Children.Add(Text("Use black overlay when testing Sunshine, Apollo, Moonlight or a virtual display. Use Windows security recovery if the remote client cannot send the shortcut."));
        var key = Array.IndexOf(RecoveryKeys, _status.Get(Field.RecoveryKey));
        options.Children.Add(Choice("Recovery key", ["Period", "Comma", "Numpad decimal", "F5", "F6", "F7", "F8", "F9", "F10", "F11"],
            Math.Max(0, key), get => _edits[Field.RecoveryKey] = () => RecoveryKeys[get()]));
        options.Children.Add(Number("Consecutive presses", Field.RecoveryCount, 3, 12, 1));
        _lock = Button("Test soft lock", ConfirmLock);
        options.Children.Add(_lock);
        SaveCard(options, "Save recovery");
    }
    private void History()
    {
        Describe("Session history", "Recent protection changes and their causes.");
        _event = Text(""); _pageContent.Children.Add(Card(_event));
        _pageContent.Children.Add(Button("Clear history", () => Send(ActionId.ClearHistory)));
    }
    private void General()
    {
        Describe("General", "Control startup and settings-window behavior.");
        var options = Column(12);
        options.Children.Add(Toggle("Start with Windows", Field.Startup));
        options.Children.Add(Toggle("Start minimized to the tray", Field.StartHidden));
        options.Children.Add(Toggle("Keep running when settings closes", Field.CloseToTray));
        options.Children.Add(Toggle("Enable automatic protection", Field.Automatic));
        options.Children.Add(Toggle("Keep local session history", Field.History));
        SaveCard(options, "Save preferences");
    }
    private void About()
    {
        Describe("About", "PresenceOS 0.2.1 · Windows 11");
        var help = Column();
        help.Children.Add(Text("Your camera frames and face templates are processed locally. Use Windows lock for operating-system authentication."));
        help.Children.Add(Text("RGB liveness reduces presentation risk. Hardware and lighting can affect results."));
        var docs = Button("Open guide", () =>
        {
            var path = System.IO.Path.GetFullPath(System.IO.Path.Combine(AppContext.BaseDirectory, "..", "docs", "README.md"));
            if (File.Exists(path)) Process.Start(new ProcessStartInfo("notepad.exe", $"\u0022{path}\u0022") { UseShellExecute = true });
        });
        var flyout = new Flyout { Content = help };
        var extra = new Button { Content = "Privacy details", Flyout = flyout };
        var presenter = new Style(typeof(FlyoutPresenter));
        if (Application.Current.Resources.TryGetValue("AcrylicInAppFillColorDefaultBrush", out var material))
            presenter.Setters.Add(new Setter(Control.BackgroundProperty, material));
        flyout.FlyoutPresenterStyle = presenter;
        _pageContent.Children.Add(docs); _pageContent.Children.Add(extra);
    }
    private void SaveCard(StackPanel options, string caption)
    {
        options.Children.Add(Button(caption, Save, true));
        _pageContent.Children.Add(Card(options));
    }
    private ToggleSwitch Toggle(string label, Field field)
    {
        var control = new ToggleSwitch { Header = label, IsOn = _status.Get(field) != 0 };
        _edits[field] = () => control.IsOn ? 1u : 0u;
        return control;
    }
    private NumberBox Number(string label, Field field, double min, double max, double step)
    {
        var control = new NumberBox { Header = label, Value = _status.Get(field), Minimum = min, Maximum = max,
            SmallChange = step, LargeChange = step * 2, SpinButtonPlacementMode = NumberBoxSpinButtonPlacementMode.Compact,
            HorizontalAlignment = HorizontalAlignment.Left, MinWidth = 218 };
        _edits[field] = () => (uint)Math.Clamp(double.IsNaN(control.Value) ? _status.Get(field) : control.Value, min, max);
        return control;
    }
    private static ComboBox Select(string label, string[] values, int index)
    {
        var control = new ComboBox { Header = label, ItemsSource = values, SelectedIndex = index, MinWidth = 218 };
        AutomationProperties.SetName(control, label);
        return control;
    }
    private static ComboBox Choice(string label, string[] values, int index, Action<Func<int>> bind)
    {
        var control = Select(label, values, index);
        bind(() => Math.Max(0, control.SelectedIndex));
        return control;
    }
    private void Save()
    {
        if (!_ready) { Notice("Connect to the engine first."); return; }
        var camera = _status.CameraId;
        if (_devices?.SelectedIndex == 0) camera = "";
        else if (_devices is { SelectedIndex: > 0 } && _devices.SelectedIndex <= _status.Devices.Length)
            camera = _status.Devices[_devices.SelectedIndex - 1].Id;
        var values = _edits.ToDictionary(x => x.Key, x => x.Value());
        if (values.TryGetValue(Field.NormalRate, out var normal) && values.TryGetValue(Field.GameRate, out var gaming) && gaming > normal)
        { Notice("Gaming rate must be at or below the normal rate."); return; }
        Notice(_engine.Apply(_status, values, camera, _editedSeat ?? _status.Seat)
            ? "Settings saved." : "Could not apply settings. Check the current protection state.");
    }
    private void Notice(string message) { if (_notice != null) _notice.Text = message; }
    private void Send(ActionId action)
    {
        Notice(_engine.Send(action) ? "" : "This action is unavailable for the current protection state.");
    }
    private async void ConfirmLock()
    {
        var dialog = new ContentDialog { XamlRoot = _pageContent.XamlRoot, Title = "Activate soft lock?",
            Content = "Look toward the camera to return. Use Ctrl+Alt+F12 or your recovery sequence to pause protection.",
            PrimaryButtonText = "Soft lock", CloseButtonText = "Cancel", DefaultButton = ContentDialogButton.Close };
        if (await dialog.ShowAsync() == ContentDialogResult.Primary) Send(ActionId.Lock);
    }
    private async void ConfirmDelete()
    {
        var dialog = new ContentDialog { XamlRoot = _pageContent.XamlRoot, Title = "Delete enrolled face samples?",
            Content = "You’ll need to enroll again to use face authentication.", PrimaryButtonText = "Delete",
            CloseButtonText = "Cancel", DefaultButton = ContentDialogButton.Close };
        if (await dialog.ShowAsync() == ContentDialogResult.Primary) Send(ActionId.Delete);
    }
    private bool PreviewPageOpen => _page is 1 or 2;
    private void EndPreview()
    {
        if (_leased) _engine.Send(ActionId.PreviewOff);
        _leased = false; _lastLease = default;
        _frameWidth = _frameHeight = 0;
    }
    private void Refresh()
    {
        if (Engine.IsIconic(_hwnd)) { EndPreview(); return; }
        var now = DateTime.UtcNow;
        if (PreviewPageOpen && (now - _lastLease).TotalMilliseconds > 890)
        {
            _leased = _engine.Send(ActionId.PreviewOn);
            _lastLease = now;
        }
        var current = _engine.Read(PreviewPageOpen, out _frameWidth, out _frameHeight);
        if (current != null)
        {
            var first = !_ready;
            _ready = true; _status = current;
            if (first) App.Trace($"Engine snapshot connected; synthetic source: {_status.Synthetic}.");
            if (first && _page > 0) { var page = _page; _page = -1; Navigate(page); }
        }
        else if (!_ready) _status = new Snapshot();
        Render();
        if (PreviewPageOpen) DrawPreview();
    }
    internal void InitializeSession()
    {
        Refresh();
        var resultFile = Environment.GetEnvironmentVariable("PRESENCEOS_UI_TEST_RESULT");
        if (!_status.Synthetic || string.IsNullOrWhiteSpace(resultFile)) return;
        try
        {
            void SelectPage(int page)
            {
                _navigation.SelectedIndex = page;
                if (_navigation.SelectedIndex != page || _navigation.SelectedItems.Count != 1 || _page != page)
                    throw new InvalidOperationException($"Navigation did not select page {page} exactly once.");
            }
            void WaitFor(Func<bool> predicate, string error)
            {
                var clock = Stopwatch.StartNew();
                while (clock.Elapsed < TimeSpan.FromSeconds(6))
                {
                    Refresh();
                    if (predicate()) return;
                    Thread.Sleep(100);
                }
                throw new InvalidOperationException(error);
            }
            SelectPage(0);
            SelectPage(3);
            var theme = Application.Current.RequestedTheme;
            var requested = Environment.GetEnvironmentVariable("PRESENCEOS_DIAGNOSTIC_THEME");
            bool controls = _pageContent.Children.OfType<Border>().Any(card =>
                card.Child is StackPanel options && options.Children.OfType<ComboBox>().Any() &&
                options.Children.OfType<ToggleSwitch>().Any() && options.Children.OfType<Slider>().Any() &&
                options.Children.OfType<NumberBox>().Any());
            if (!controls || (requested == "Dark" && theme != ApplicationTheme.Dark) ||
                (requested == "Light" && theme != ApplicationTheme.Light))
                throw new InvalidOperationException("The expected WinUI theme and native controls did not initialize.");
            if (!_engine.Send(ActionId.Pause)) throw new InvalidOperationException("Pause command failed.");
            WaitFor(() => _status.Paused, "Pause did not propagate.");
            if (!_engine.Send(ActionId.Resume)) throw new InvalidOperationException("Resume command failed.");
            WaitFor(() => !_status.Paused, "Resume did not propagate.");
            var measurements = new List<double[]>();
            for (int i = 0; i < 2; ++i)
            {
                SelectPage(2);
                WaitFor(() => _status.Camera && _frameWidth > 0, "Synthetic preview did not start.");
                if (i == 0) for (int j = 0; j < 4; ++j)
                {
                    var sample = Stopwatch.StartNew();
                    while (sample.ElapsedMilliseconds < 2050) { Refresh(); Thread.Sleep(100); }
                    measurements.Add((double[])_status.Metrics.Clone());
                }
                if (i == 1) break;
                SelectPage(0);
                WaitFor(() => !_status.Camera, "Leaving the preview did not stop synthetic capture.");
                Thread.Sleep(500);
                Refresh();
                if (_status.Camera) throw new InvalidOperationException("A stale preview restarted camera status.");
            }
            var uiMemory = Process.GetCurrentProcess().WorkingSet64 / 1048576d;
            File.WriteAllText(resultFile, FormattableString.Invariant(
                $"PASS {theme}; {measurements.Average(m => m[0]):F2}% engine CPU; {measurements.Average(m => m[1]):F2} MiB engine; {measurements.Average(m => m[2]):F2} FPS; {uiMemory:F1} MiB UI"));
        }
        catch (Exception error)
        {
            File.WriteAllText(resultFile, $"FAIL {error.Message}");
        }
        finally { Close(); }
    }
    private void Render()
    {
        if (_state != null) _state.Text = _status.Label;
        if (_detail != null) _detail.Text = string.IsNullOrEmpty(_status.Detail)
            ? _status.Enrolled ? $"Latest transition · {_status.Reason}" : "Enroll your face to enable protection."
            : _status.Detail;
        if (_pause != null) { _pause.IsEnabled = _ready; _pause.Content = _status.Paused ? "Resume protection" : "Pause protection"; }
        if (_lock != null) _lock.Visibility = _status.CanLock ? Visibility.Visible : Visibility.Collapsed;
        if (_retry != null) _retry.Visibility = _status.State is 11 or 13 ? Visibility.Visible : Visibility.Collapsed;
        if (_identity != null) _identity.Text = $"Identity · {(_status.TrustedTrack > 0 ? $"Trusted, track {_status.TrustedTrack}" : _status.Enrolled ? "Face enrolled" : "Enrollment needed")}\n" +
            $"Camera · {(_status.Camera ? "Active" : "Idle")}\nScheduling · {(_status.Gaming ? "Gaming" : "Normal")}";
        if (_gaming != null) _gaming.IsOn = _status.Get(Field.GameMode) != 0;
        if (_spinner != null && _shield != null)
        {
            var busy = _animate && _status.State is 3 or 5 or 7 or 8;
            _spinner.IsActive = busy; _spinner.Visibility = busy ? Visibility.Visible : Visibility.Collapsed;
            _shield.Visibility = busy ? Visibility.Collapsed : Visibility.Visible;
        }
        if (_metrics != null)
        {
            var m = _status.Metrics;
            _metrics.Text = m[1] > 0 ? $"{m[0]:F2}% CPU  ·  {m[1]:F1} MiB\n" +
                $"{Measurement(m[2], " FPS")}  ·  Last auth {Measurement(m[3], " ms")}\n" +
                (_page == 4 ? $"Inference {Measurement(m[4], " ms")}  ·  Body {Measurement(m[5], " ms")}  ·  Association {Measurement(m[6], " ms")}" : "")
                : "Waiting for measurements";
        }
        if (_event != null)
            _event.Text = _status.History.Length == 0 ? "No session events recorded." :
                string.Join("\n", _status.History.Reverse().Take(_page == 0 ? 3 : 24));
        if (_setup != null) _setup.Text = _status.State == 2
            ? $"Sample {_status.EnrollmentStep + 1} of 6\n{Enrollment[Math.Clamp(_status.EnrollmentStep, 0, 5)]}"
            : _status.Enrolled ? "Face enrolled" : "Ready to enroll";
        if (_begin != null) _begin.IsEnabled = _ready && !_status.Paused && _status.State != 2;
        if (_sample != null) _sample.IsEnabled = _status.SampleReady;
        if (_cancel != null) _cancel.IsEnabled = _status.State == 2;
        if (_delete != null) _delete.IsEnabled = _status.Enrolled && _status.State != 2;
        if (_test != null) _test.IsEnabled = _status.Enrolled && !_status.Paused;
        if (_devices != null)
        {
            var list = string.Join("|", _status.Devices.Select(x => x.Id));
            if (list != _deviceList || _devices.Items.Count <= 1 && _status.Devices.Length > 0)
            {
                _deviceList = list;
                var selected = Array.FindIndex(_status.Devices, item => item.Id == _status.CameraId) + 1;
                var names = new[] { "First available camera" }.Concat(_status.Devices.Select(x => x.Name)).ToList();
                if (selected == 0 && _status.CameraId.Length > 0) { selected = names.Count; names.Add("Selected camera unavailable"); }
                _devices.ItemsSource = names;
                _devices.SelectedIndex = selected;
            }
        }
        if (_cameraDetails != null)
        {
            var live = _status.Liveness switch { 1 => "Inconclusive", 2 => "Accepted", 3 => "Rejected", 4 => "Challenge accepted", _ => "Unavailable" };
            var models = new[] { "NanoDet body", "YuNet face", "SFace identity", "MobileNetV3 liveness" }
                .Where((_, i) => (_status.Models & (1u << i)) != 0);
            var list = string.Join(" · ", models);
            var people = _status.People.Select(p => $"Track {p.Id}{(p.Id == _status.TrustedTrack ? " (trusted)" : "")}  " +
                $"detection {p.Detection:P0}  ·  continuity {(p.Continuity > 0 ? p.Continuity.ToString("P0") : "Unavailable")}");
            _cameraDetails.Text = $"{_status.Label}  ·  {_status.Reason}\nActive models  { (list.Length == 0 ? "Unavailable" : list) }\n" +
                $"Face similarity  {(_status.Similarity >= -1 ? _status.Similarity.ToString("F2") : "Unavailable")}  ·  " +
                $"Liveness  {live}{(_status.LiveScore >= 0 ? $" ({_status.LiveScore:P0})" : "")}\n" +
                string.Join("\n", people);
        }
    }
    private static string Measurement(double value, string unit) => value > 0 ? $"{value:F1}{unit}" : "—";
    private void DrawPreview()
    {
        if (_previewCanvas == null || _image == null || _previewBorder == null || _waitingPreview == null) return;
        _previewCanvas.Children.Clear();
        var active = _frameWidth > 0 && _frameHeight > 0;
        _waitingPreview.Visibility = active ? Visibility.Collapsed : Visibility.Visible;
        if (!active)
        {
            _waitingPreview.Text = _status.Paused ? "Resume protection to open the camera" : "Waiting for the camera";
            return;
        }
        var scale = Math.Min(Math.Max(140, _previewBorder.ActualWidth - 2) / _frameWidth, 325d / _frameHeight);
        var width = scale * _frameWidth;
        var height = scale * _frameHeight;
        _previewCanvas.Width = _image.Width = width;
        _previewCanvas.Height = _image.Height = height;
        if (_bitmap == null || _bitmap.PixelWidth != (int)_frameWidth || _bitmap.PixelHeight != (int)_frameHeight)
            _image.Source = _bitmap = new WriteableBitmap((int)_frameWidth, (int)_frameHeight);
        using (var stream = _bitmap.PixelBuffer.AsStream())
        {
            stream.Position = 0;
            stream.Write(_engine.Pixels, 0, (int)(_frameWidth * _frameHeight * 4));
        }
        _bitmap.Invalidate();
        _previewCanvas.Children.Add(_image);
        Outline(_editedSeat ?? _status.Seat, Brush(130, 205, 255), "", width, height);
        foreach (var p in _status.People)
            Outline(p.Bounds, p.Id == _status.TrustedTrack ? Brush(117, 236, 169) : Brush(220, 225, 232),
                $"#{p.Id}", width, height);
        if ((_status.Models & 2) != 0)
            foreach (var box in _status.Faces) Outline(box, Brush(255, 203, 118), "", width, height);
    }
    private void Outline(float[] box, SolidColorBrush color, string tag, double width, double height)
    {
        if (_previewCanvas == null || box.Length < 4) return;
        var x = (_status.Get(Field.Mirror) != 0 ? 1 - box[0] - box[2] : box[0]) * width;
        var y = box[1] * height;
        var border = new Rectangle { Width = box[2] * width, Height = box[3] * height,
            Stroke = color, StrokeThickness = 2, IsHitTestVisible = false };
        Canvas.SetLeft(border, x); Canvas.SetTop(border, y); _previewCanvas.Children.Add(border);
        if (tag.Length == 0) return;
        var name = new Border { Background = Brush(20, 27, 36), Padding = new Thickness(5, 2, 5, 2),
            CornerRadius = new CornerRadius(4), Child = new TextBlock { Text = tag, Foreground = color }, IsHitTestVisible = false };
        Canvas.SetLeft(name, x + 3); Canvas.SetTop(name, y + 3); _previewCanvas.Children.Add(name);
    }
    private void StartSeat(object sender, PointerRoutedEventArgs e)
    {
        if (_previewCanvas == null || _frameWidth == 0) return;
        _seatAnchor = e.GetCurrentPoint(_previewCanvas).Position;
        _selectingSeat = _previewCanvas.CapturePointer(e.Pointer);
    }
    private void MoveSeat(object? sender, PointerRoutedEventArgs e)
    {
        if (!_selectingSeat || _previewCanvas == null) return;
        var current = e.GetCurrentPoint(_previewCanvas).Position;
        var width = _previewCanvas.Width; var height = _previewCanvas.Height;
        var x = Math.Clamp(current.X, 0, width); var y = Math.Clamp(current.Y, 0, height);
        var left = Math.Min(x, _seatAnchor.X) / width;
        var top = Math.Min(y, _seatAnchor.Y) / height;
        var w = Math.Abs(x - _seatAnchor.X) / width;
        var h = Math.Abs(y - _seatAnchor.Y) / height;
        if (w < .15 || h < .15) return;
        _editedSeat = [(float)(_status.Get(Field.Mirror) != 0 ? 1 - left - w : left), (float)top, (float)w, (float)h];
    }
}
