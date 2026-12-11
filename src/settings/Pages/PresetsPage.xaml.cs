using System.Collections.ObjectModel;
using System.ComponentModel;
using System.Runtime.CompilerServices;
using Microsoft.UI;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Media;
using Roundly.Settings.Models;
using Roundly.Settings.Services;
using Windows.Foundation;
using Windows.UI;

namespace Roundly.Settings.Pages;

public sealed class PresetCardViewModel : INotifyPropertyChanged
{
    private bool _isActive;

    public uint Index { get; }
    public string Name { get; }
    public string Subtitle { get; }
    public string MaterialBadge { get; }
    public string LayoutBadge { get; }
    public Brush PreviewBackdropBrush { get; }
    public Brush PreviewGlassBrush { get; }
    public CornerRadius PreviewBarCornerRadius { get; }

    public PresetCardViewModel(PresetDescriptor desc)
    {
        Index = desc.Index;
        Name = desc.Name;
        Subtitle = desc.Subtitle;
        MaterialBadge = desc.MaterialBadge;
        LayoutBadge = desc.LayoutBadge;

        Color c1 = ParseHexColor(desc.AccentHex);
        Color c2 = ParseHexColor(desc.SecondaryHex);
        PreviewBackdropBrush = new LinearGradientBrush
        {
            StartPoint = new Point(0, 0),
            EndPoint = new Point(1, 1),
            GradientStops =
            {
                new GradientStop { Color = c1, Offset = 0.0 },
                new GradientStop { Color = c2, Offset = 1.0 }
            }
        };

        PreviewGlassBrush = new SolidColorBrush(ParseHexColor(desc.GlassTintHex));
        PreviewBarCornerRadius = desc.Index switch
        {
            2 or 6 => new CornerRadius(3),
            3 or 7 => new CornerRadius(11),
            _ => new CornerRadius(8)
        };
    }

    public bool IsActive
    {
        get => _isActive;
        set
        {
            if (_isActive != value)
            {
                _isActive = value;
                OnPropertyChanged();
                OnPropertyChanged(nameof(ActiveBadgeVisibility));
                OnPropertyChanged(nameof(ActionButtonText));
                OnPropertyChanged(nameof(CardBorderBrush));
                OnPropertyChanged(nameof(CardBorderThickness));
            }
        }
    }

    public Visibility ActiveBadgeVisibility => _isActive ? Visibility.Visible : Visibility.Collapsed;
    public string ActionButtonText => _isActive ? "Применён" : "Применить";

    public Brush CardBorderBrush => _isActive
        ? new SolidColorBrush(Color.FromArgb(255, 76, 194, 255))
        : new SolidColorBrush(Color.FromArgb(40, 128, 128, 128));

    public Thickness CardBorderThickness => _isActive ? new Thickness(2) : new Thickness(1);

    public event PropertyChangedEventHandler? PropertyChanged;

    private void OnPropertyChanged([CallerMemberName] string? propertyName = null)
        => PropertyChanged?.Invoke(this, new PropertyChangedEventArgs(propertyName));

    private static Color ParseHexColor(string hex)
    {
        string clean = hex.TrimStart('#');
        if (clean.Length == 6)
        {
            return Color.FromArgb(
                255,
                Convert.ToByte(clean.Substring(0, 2), 16),
                Convert.ToByte(clean.Substring(2, 2), 16),
                Convert.ToByte(clean.Substring(4, 2), 16));
        }
        if (clean.Length == 8)
        {
            return Color.FromArgb(
                Convert.ToByte(clean.Substring(0, 2), 16),
                Convert.ToByte(clean.Substring(2, 2), 16),
                Convert.ToByte(clean.Substring(4, 2), 16),
                Convert.ToByte(clean.Substring(6, 2), 16));
        }
        return Colors.SlateGray;
    }
}

public sealed partial class PresetsPage : Page
{
    public ObservableCollection<PresetCardViewModel> PresetCards { get; } = new();

    public PresetsPage()
    {
        InitializeComponent();
        foreach (var preset in PresetCatalog.Presets)
        {
            PresetCards.Add(new PresetCardViewModel(preset));
        }

        Loaded += PresetsPage_Loaded;
        Unloaded += PresetsPage_Unloaded;
    }

    private void PresetsPage_Loaded(object sender, RoutedEventArgs e)
    {
        AppStateService.Current.ConfigChanged += OnConfigChanged;
        SyncActivePreset();
    }

    private void PresetsPage_Unloaded(object sender, RoutedEventArgs e)
    {
        AppStateService.Current.ConfigChanged -= OnConfigChanged;
    }

    private void OnConfigChanged()
    {
        DispatcherQueue.TryEnqueue(SyncActivePreset);
    }

    private void SyncActivePreset()
    {
        uint activeIdx = AppStateService.Current.GetConfig().ActivePresetIndex;
        foreach (var card in PresetCards)
        {
            card.IsActive = card.Index == activeIdx;
        }
    }

    private async void ApplyPresetButton_Click(object sender, RoutedEventArgs e)
    {
        if (sender is not Button btn || btn.Tag is not uint index)
        {
            return;
        }

        var result = await AppStateService.Current.ApplyPresetAsync(index);
        SyncActivePreset();

        StatusInfoBar.Severity = result.Success
            ? InfoBarSeverity.Success
            : (result.IsOffline ? InfoBarSeverity.Warning : InfoBarSeverity.Error);
        StatusInfoBar.Title = result.Success ? "Пресет применён" : "Сохранено локально";
        StatusInfoBar.Message = result.Message;
        StatusInfoBar.IsOpen = true;
    }
}
