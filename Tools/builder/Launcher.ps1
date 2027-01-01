# The window of the port: choose the disc image, watch the installation, play, settings, controls, help.
# "Play GTA San Andreas.cmd" starts it. The work is done by Install.ps1 in a process of its own, which tells this window
# how far it is through Logs\builder\status.txt; without a window the same work runs in the console ("... .cmd" /console).
# Only parts of Windows are used (Windows PowerShell 5.1 and WPF). The pictures behind it and the letters of the menu are read from
# the player's own disc (DiscArt.cs); without them, before the installation, the window is plain.
param(
    [string]$Source = $env:GTA_SOURCE, # .iso, or a folder or drive with the files of the disc
    [string]$Shot = '',                # for tests: draws every page into this folder as .png and ends
    [string]$Root = '',                # for tests: another folder than the one this file is in
    [switch]$Away,                    # for tests: the window stands beside the screen and works as usual
    [double]$Scale = 1                 # for tests: draws the pictures as at this screen scale on a screen of 1920 x 1080
)
$ErrorActionPreference = 'Stop'
$builder = $PSScriptRoot
. (Join-Path $builder 'Folder.ps1')
Remove-DeadNames
if (-not $Root) { $Root = [IO.Path]::GetFullPath((Join-Path $builder '..\..')).TrimEnd('\') }
$shell = Join-Path $env:SystemRoot 'System32\WindowsPowerShell\v1.0\powershell.exe'
$cmdFile = Join-Path $Root 'Play GTA San Andreas.cmd'
$logs = Join-Path $Root 'Logs'
$logDir = Join-Path $logs 'builder'
$statusFile = Join-Path $logDir 'status.txt'
$exe = Join-Path $Root 'Builds\native\build\Release\gta_sa_native.exe'
$starter = Join-Path $Root 'Builds\native\Start-GtaSaNative.ps1'
$issues = 'https://github.com/EDINMYERS/gta-sa-native-port/issues'
$saves = if ($env:PS2X_MC0_DIR) { $env:PS2X_MC0_DIR } else { Join-Path ([Environment]::GetFolderPath('MyDocuments')) 'GTA San Andreas User Files\PS2' }

try {
    Add-Type -AssemblyName PresentationFramework, PresentationCore, WindowsBase, System.Windows.Forms, Microsoft.VisualBasic
} catch {
    exit 1 # a PC where scripts may not do this: "Play GTA San Andreas.cmd" runs the setup as text then
}

[xml]$xaml = @'
<Window xmlns="http://schemas.microsoft.com/winfx/2006/xaml/presentation" xmlns:x="http://schemas.microsoft.com/winfx/2006/xaml"
        Title="GTA San Andreas" Width="1180" Height="700" MinWidth="760" MinHeight="460" WindowStartupLocation="CenterScreen" WindowStyle="None"
        Background="#0B0C0E" Foreground="#F2F2F2" FontFamily="Segoe UI" FontSize="17" AllowDrop="True" UseLayoutRounding="True">
  <WindowChrome.WindowChrome><WindowChrome CaptionHeight="44" ResizeBorderThickness="6" GlassFrameThickness="0,0,0,1" CornerRadius="0" UseAeroCaptionButtons="False"/></WindowChrome.WindowChrome>
  <Window.Resources>
    <Style x:Key="Word" TargetType="Button">
      <Setter Property="Cursor" Value="Hand"/><Setter Property="HorizontalAlignment" Value="Left"/><Setter Property="FocusVisualStyle" Value="{x:Null}"/>
      <Setter Property="Template"><Setter.Value><ControlTemplate TargetType="Button">
        <Grid Background="Transparent" RenderTransformOrigin="0,0.5"><Grid.RenderTransform><TranslateTransform x:Name="go"/></Grid.RenderTransform>
          <Image x:Name="n" Source="{Binding Content, RelativeSource={RelativeSource TemplatedParent}}" Stretch="Uniform" HorizontalAlignment="Left" RenderOptions.BitmapScalingMode="HighQuality"/>
          <Image x:Name="h" Source="{Binding Tag, RelativeSource={RelativeSource TemplatedParent}}" Stretch="Uniform" HorizontalAlignment="Left" Visibility="Hidden" RenderOptions.BitmapScalingMode="HighQuality"/></Grid>
        <ControlTemplate.Triggers>
          <MultiTrigger><MultiTrigger.Conditions><Condition Property="IsMouseOver" Value="True"/><Condition Property="IsEnabled" Value="True"/></MultiTrigger.Conditions><Setter TargetName="h" Property="Visibility" Value="Visible"/><Setter TargetName="n" Property="Visibility" Value="Hidden"/>
            <MultiTrigger.EnterActions><BeginStoryboard><Storyboard><DoubleAnimation Storyboard.TargetName="go" Storyboard.TargetProperty="X" To="10" Duration="0:0:0.12"/></Storyboard></BeginStoryboard></MultiTrigger.EnterActions>
            <MultiTrigger.ExitActions><BeginStoryboard><Storyboard><DoubleAnimation Storyboard.TargetName="go" Storyboard.TargetProperty="X" To="0" Duration="0:0:0.2"/></Storyboard></BeginStoryboard></MultiTrigger.ExitActions></MultiTrigger>
          <Trigger Property="IsKeyboardFocused" Value="True"><Setter TargetName="h" Property="Visibility" Value="Visible"/><Setter TargetName="n" Property="Visibility" Value="Hidden"/></Trigger>
          <Trigger Property="IsEnabled" Value="False"><Setter TargetName="n" Property="Opacity" Value="0.45"/></Trigger>
        </ControlTemplate.Triggers></ControlTemplate></Setter.Value></Setter>
    </Style>
    <Style TargetType="ScrollBar"><Setter Property="Width" Value="10"/><Setter Property="Template"><Setter.Value><ControlTemplate TargetType="ScrollBar">
      <Track x:Name="PART_Track" IsDirectionReversed="True"><Track.Thumb><Thumb><Thumb.Template><ControlTemplate TargetType="Thumb"><Border Background="#6A7280" CornerRadius="5" Margin="1"/></ControlTemplate></Thumb.Template></Thumb></Track.Thumb></Track></ControlTemplate></Setter.Value></Setter>
      <Style.Triggers><Trigger Property="Orientation" Value="Horizontal"><Setter Property="Width" Value="Auto"/><Setter Property="Height" Value="10"/><Setter Property="Template"><Setter.Value><ControlTemplate TargetType="ScrollBar">
        <Track x:Name="PART_Track"><Track.Thumb><Thumb><Thumb.Template><ControlTemplate TargetType="Thumb"><Border Background="#6A7280" CornerRadius="5" Margin="1"/></ControlTemplate></Thumb.Template></Thumb></Track.Thumb></Track></ControlTemplate></Setter.Value></Setter></Trigger></Style.Triggers></Style>
    <Style x:Key="Bar" TargetType="Button">
      <Setter Property="Foreground" Value="#E8E8E8"/><Setter Property="Width" Value="46"/><Setter Property="Height" Value="34"/><Setter Property="WindowChrome.IsHitTestVisibleInChrome" Value="True"/><Setter Property="Focusable" Value="False"/>
      <Setter Property="Template"><Setter.Value><ControlTemplate TargetType="Button"><Border x:Name="b" Background="#66000000"><ContentPresenter HorizontalAlignment="Center" VerticalAlignment="Center"/></Border>
        <ControlTemplate.Triggers><Trigger Property="IsMouseOver" Value="True"><Setter TargetName="b" Property="Background" Value="#C8640A"/></Trigger></ControlTemplate.Triggers></ControlTemplate></Setter.Value></Setter>
    </Style>
    <Style TargetType="Button">
      <Setter Property="Foreground" Value="#F2F2F2"/><Setter Property="Background" Value="#2A2E36"/>
      <Setter Property="Padding" Value="17,9"/><Setter Property="Margin" Value="0,0,10,0"/><Setter Property="Cursor" Value="Hand"/>
      <Setter Property="Template"><Setter.Value><ControlTemplate TargetType="Button">
        <Border x:Name="b" Background="{TemplateBinding Background}" CornerRadius="5" Padding="{TemplateBinding Padding}" BorderThickness="2" BorderBrush="Transparent">
          <ContentPresenter HorizontalAlignment="Center" VerticalAlignment="Center" RecognizesAccessKey="True"/></Border>
        <ControlTemplate.Triggers>
          <Trigger Property="IsMouseOver" Value="True"><Setter TargetName="b" Property="Opacity" Value="0.85"/></Trigger>
          <Trigger Property="IsKeyboardFocused" Value="True"><Setter TargetName="b" Property="BorderBrush" Value="#FFFFFF"/></Trigger>
          <Trigger Property="IsEnabled" Value="False"><Setter TargetName="b" Property="Opacity" Value="0.35"/></Trigger>
        </ControlTemplate.Triggers></ControlTemplate></Setter.Value></Setter>
    </Style>
    <Style x:Key="Main" TargetType="Button" BasedOn="{StaticResource {x:Type Button}}">
      <Setter Property="Background" Value="#C8640A"/><Setter Property="FontSize" Value="20"/><Setter Property="FontWeight" Value="SemiBold"/><Setter Property="Padding" Value="34,13"/>
    </Style>
    <Style x:Key="Big" TargetType="TextBlock"><Setter Property="FontSize" Value="27"/><Setter Property="FontWeight" Value="SemiBold"/><Setter Property="Margin" Value="0,0,0,12"/><Setter Property="TextWrapping" Value="Wrap"/></Style>
    <Style x:Key="Text" TargetType="TextBlock"><Setter Property="Foreground" Value="#C9CDD4"/><Setter Property="TextWrapping" Value="Wrap"/><Setter Property="LineHeight" Value="25"/><Setter Property="Margin" Value="0,0,0,12"/></Style>
    <Style x:Key="Label" TargetType="TextBlock"><Setter Property="VerticalAlignment" Value="Center"/><Setter Property="Margin" Value="0,9"/></Style>
    <Style TargetType="ComboBoxItem"><Setter Property="Foreground" Value="#F2F2F2"/><Setter Property="Padding" Value="12,7"/>
      <Setter Property="Template"><Setter.Value><ControlTemplate TargetType="ComboBoxItem"><Border x:Name="b" Background="Transparent" Padding="{TemplateBinding Padding}"><ContentPresenter/></Border>
        <ControlTemplate.Triggers><Trigger Property="IsHighlighted" Value="True"><Setter TargetName="b" Property="Background" Value="#C8640A"/></Trigger></ControlTemplate.Triggers></ControlTemplate></Setter.Value></Setter></Style>
    <Style TargetType="ComboBox"><Setter Property="Margin" Value="0,6"/><Setter Property="Width" Value="360"/><Setter Property="HorizontalAlignment" Value="Left"/><Setter Property="Foreground" Value="#F2F2F2"/>
      <Setter Property="Template"><Setter.Value><ControlTemplate TargetType="ComboBox"><Grid>
        <ToggleButton Focusable="False" ClickMode="Press" IsChecked="{Binding IsDropDownOpen, Mode=TwoWay, RelativeSource={RelativeSource TemplatedParent}}"><ToggleButton.Template><ControlTemplate TargetType="ToggleButton"><Border Background="#2A2E36" CornerRadius="4" BorderBrush="#4A505B" BorderThickness="1"><Path HorizontalAlignment="Right" VerticalAlignment="Center" Margin="0,0,14,0" Data="M0,0 L10,0 5,6 Z" Fill="#ACCBF1"/></Border></ControlTemplate></ToggleButton.Template></ToggleButton>
        <Border x:Name="f" BorderThickness="2" CornerRadius="4" BorderBrush="Transparent" IsHitTestVisible="False"/>
        <ContentPresenter IsHitTestVisible="False" Margin="12,7,36,7" VerticalAlignment="Center" Content="{TemplateBinding SelectionBoxItem}"/>
        <Popup IsOpen="{TemplateBinding IsDropDownOpen}" Placement="Bottom" AllowsTransparency="True" Focusable="False"><Border Background="#1D2026" BorderBrush="#4A505B" BorderThickness="1" MinWidth="{TemplateBinding ActualWidth}" MaxHeight="360"><ScrollViewer VerticalScrollBarVisibility="Auto"><ItemsPresenter/></ScrollViewer></Border></Popup></Grid>
        <ControlTemplate.Triggers><Trigger Property="IsKeyboardFocused" Value="True"><Setter TargetName="f" Property="BorderBrush" Value="#FFFFFF"/></Trigger><Trigger Property="IsEnabled" Value="False"><Setter Property="Opacity" Value="0.4"/></Trigger></ControlTemplate.Triggers></ControlTemplate></Setter.Value></Setter></Style>
    <Style TargetType="CheckBox"><Setter Property="Foreground" Value="#F2F2F2"/><Setter Property="Margin" Value="0,9"/><Setter Property="Cursor" Value="Hand"/>
      <Setter Property="Template"><Setter.Value><ControlTemplate TargetType="CheckBox"><StackPanel Orientation="Horizontal" Background="Transparent">
        <Border x:Name="b" Width="22" Height="22" CornerRadius="4" Background="#2A2E36" BorderBrush="#4A505B" BorderThickness="1" VerticalAlignment="Center"><Path x:Name="m" Data="M4,10 L9,15 17,5" Stroke="#FFFFFF" StrokeThickness="2.6" Visibility="Hidden"/></Border>
        <ContentPresenter Margin="12,0,0,0" VerticalAlignment="Center" RecognizesAccessKey="True"/></StackPanel>
        <ControlTemplate.Triggers>
          <Trigger Property="IsChecked" Value="True"><Setter TargetName="m" Property="Visibility" Value="Visible"/><Setter TargetName="b" Property="Background" Value="#C8640A"/></Trigger>
          <Trigger Property="IsMouseOver" Value="True"><Setter TargetName="b" Property="BorderBrush" Value="#ACCBF1"/></Trigger>
          <Trigger Property="IsKeyboardFocused" Value="True"><Setter TargetName="b" Property="BorderBrush" Value="#FFFFFF"/></Trigger>
          <Trigger Property="IsEnabled" Value="False"><Setter Property="Opacity" Value="0.4"/></Trigger>
        </ControlTemplate.Triggers></ControlTemplate></Setter.Value></Setter></Style>
  </Window.Resources>
  <Grid x:Name="Whole">
    <Grid x:Name="Art" HorizontalAlignment="Right" ClipToBounds="True">
      <Image x:Name="ArtA" Stretch="UniformToFill" HorizontalAlignment="Right" RenderOptions.BitmapScalingMode="HighQuality" RenderTransformOrigin="0.6,0.4"><Image.RenderTransform><ScaleTransform/></Image.RenderTransform></Image>
      <Image x:Name="ArtB" Stretch="UniformToFill" HorizontalAlignment="Right" RenderOptions.BitmapScalingMode="HighQuality" RenderTransformOrigin="0.6,0.4" Opacity="0"><Image.RenderTransform><ScaleTransform/></Image.RenderTransform></Image>
      <Rectangle HorizontalAlignment="Left" Width="240"><Rectangle.Fill><LinearGradientBrush StartPoint="0,0" EndPoint="1,0"><GradientStop Color="#FF0B0C0E" Offset="0"/><GradientStop Color="#B00B0C0E" Offset="0.35"/><GradientStop Color="#000B0C0E" Offset="1"/></LinearGradientBrush></Rectangle.Fill></Rectangle>
      <Rectangle VerticalAlignment="Bottom" Height="90"><Rectangle.Fill><LinearGradientBrush StartPoint="0,0" EndPoint="0,1"><GradientStop Color="#000B0C0E" Offset="0"/><GradientStop Color="#C80B0C0E" Offset="1"/></LinearGradientBrush></Rectangle.Fill></Rectangle>
    </Grid>
    <Grid>
    <Grid.ColumnDefinitions><ColumnDefinition Width="292"/><ColumnDefinition/></Grid.ColumnDefinitions>
    <DockPanel Margin="40,58,0,26">
      <TextBlock x:Name="Sub" DockPanel.Dock="Bottom" Text="PC port of the PS2 version" Foreground="#9AA0AA" FontSize="13"/>
      <StackPanel x:Name="Tabs" VerticalAlignment="Center">
        <Button x:Name="Play" Style="{StaticResource Word}" Height="78" Margin="0,0,0,22"/>
        <Button x:Name="TabHome" Style="{StaticResource Word}" Height="60" Margin="0,0,0,22"/>
        <Button x:Name="TabSettings" Style="{StaticResource Word}" Height="44" Margin="0,0,0,12"/>
        <Button x:Name="TabControls" Style="{StaticResource Word}" Height="44" Margin="0,0,0,12"/>
        <Button x:Name="OpenSaves" Style="{StaticResource Word}" Height="44" Margin="0,0,0,12"/>
        <Button x:Name="TabHelp" Style="{StaticResource Word}" Height="44" Margin="0,0,0,12"/>
        <Button x:Name="Quit" Style="{StaticResource Word}" Height="44"/>
      </StackPanel>
    </DockPanel>
    <Border x:Name="Sheet" Grid.Column="1" Margin="0,52,26,26" Background="#EE101215" CornerRadius="6"/>
    <DockPanel x:Name="Pages" Grid.Column="1" Margin="28,68,54,48">
    <Image x:Name="Head" DockPanel.Dock="Top" Height="62" Margin="-4,0,0,12" HorizontalAlignment="Left" RenderOptions.BitmapScalingMode="HighQuality"/>
    <Grid>
      <Grid x:Name="PageChoose" Visibility="Collapsed">
        <Grid.RowDefinitions><RowDefinition Height="Auto"/><RowDefinition Height="*"/><RowDefinition Height="Auto"/></Grid.RowDefinitions>
        <StackPanel>
          <TextBlock x:Name="ChooseTitle" Style="{StaticResource Big}" Text="Choose your disc image"/>
          <TextBlock Style="{StaticResource Text}" Text="You need the .iso of your own PS2 disc: USA, version 3.00, Greatest Hits (SLUS-20946). Your PC makes the game from it, once. After that this window starts the game."/>
        </StackPanel>
        <Border x:Name="DropBox" Grid.Row="1" Background="#1D2026" CornerRadius="8" BorderBrush="#4A505B" BorderThickness="2" Margin="0,6,0,16">
          <StackPanel VerticalAlignment="Center" HorizontalAlignment="Center">
            <TextBlock x:Name="Found" Visibility="Collapsed" FontSize="20" TextWrapping="Wrap" TextAlignment="Center" MaxWidth="640" HorizontalAlignment="Center" Margin="16,0,16,14"/>
            <StackPanel Orientation="Horizontal" HorizontalAlignment="Center" Margin="0,0,0,14">
              <Button x:Name="Choose" Style="{StaticResource Main}" Content="_Choose your .iso" Margin="0"/>
              <Button x:Name="ChooseOther" Visibility="Collapsed" Content="Choose _another" VerticalAlignment="Center" Margin="12,0,0,0"/>
            </StackPanel>
            <TextBlock x:Name="DropText" Text="or drop the file here" Foreground="#C9CDD4" HorizontalAlignment="Center"/>
            <TextBlock x:Name="DiscNote" Foreground="#F0B060" FontSize="15" TextWrapping="Wrap" TextAlignment="Center" MaxWidth="640" HorizontalAlignment="Center" Margin="16,14,16,0"/>
          </StackPanel>
        </Border>
        <TextBlock Grid.Row="2" Style="{StaticResource Text}" Margin="0" FontSize="15" Text="The .iso is only read. It takes 15 GB of space, and the first time an internet connection for free tools and libraries. Nothing of the game is downloaded."/>
      </Grid>
      <StackPanel x:Name="PageTools" Visibility="Collapsed">
        <TextBlock Style="{StaticResource Big}" Text="Your PC needs free tools from Microsoft"/>
        <TextBlock x:Name="ToolsText" Style="{StaticResource Text}"/>
        <TextBlock Style="{StaticResource Text}" Text="Windows will ask for permission once or twice: choose Yes. Without the administrator password of this PC they cannot be installed."/>
        <TextBlock Style="{StaticResource Text}" Text="With &quot;Install them&quot; you accept their licences: the terms of Microsoft for Visual Studio Build Tools, and the GNU GPL for Git."/>
        <StackPanel Orientation="Horizontal" Margin="0,14,0,0"><Button x:Name="ToolsYes" Style="{StaticResource Main}" Content="_Install them"/><Button x:Name="ToolsNo" Content="_Not now"/><Button x:Name="ToolsTerms" Content="_Read the licences"/></StackPanel>
      </StackPanel>
      <Grid x:Name="PageWork" Visibility="Collapsed">
        <Grid.RowDefinitions><RowDefinition Height="Auto"/><RowDefinition Height="*"/><RowDefinition Height="Auto"/></Grid.RowDefinitions>
        <StackPanel>
          <ProgressBar x:Name="Bar" Height="30" Maximum="100" Foreground="#E0780F" Background="#2A2E36" BorderThickness="0"/>
          <DockPanel Margin="0,10,0,16"><TextBlock x:Name="Left" DockPanel.Dock="Right" FontWeight="SemiBold"/><TextBlock x:Name="WorkText" TextTrimming="CharacterEllipsis"/></DockPanel>
          <TextBlock Style="{StaticResource Text}" Margin="0,0,0,6" Text="You have to do nothing. You can use the PC meanwhile; it is faster without a browser and other large programs. The PC stays awake; do not close the lid of a laptop. You may close this window: what is finished is kept, and it goes on here the next time."/>
          <CheckBox x:Name="Slower" Margin="0,0,0,14" Content="S_lower: keep half of the PC free for other things. You can change this at any time."/>
        </StackPanel>
        <TextBox x:Name="Details" Grid.Row="1" Visibility="Hidden" IsReadOnly="True" Background="#0E1013" Foreground="#9AA0AA" BorderThickness="0" FontFamily="Consolas" FontSize="12" Padding="10" VerticalScrollBarVisibility="Auto" HorizontalScrollBarVisibility="Auto" Margin="0,0,0,14"/>
        <StackPanel Grid.Row="2" Orientation="Horizontal"><Button x:Name="Stop" Content="S_top"/><Button x:Name="ShowDetails" Content="Show _details"/></StackPanel>
      </Grid>
      <Grid x:Name="PageHome" Visibility="Collapsed">
        <Border x:Name="Note" VerticalAlignment="Bottom" HorizontalAlignment="Right" MaxWidth="560" Background="#D8101215" CornerRadius="6" Padding="20,14">
          <StackPanel><TextBlock x:Name="HomeText" Style="{StaticResource Text}" Margin="0" FontSize="15" Text="The first start can stand still for up to two minutes while the graphics driver prepares itself."/>
          <Button x:Name="Update" Style="{StaticResource Main}" Content="_Update the game" Visibility="Collapsed" HorizontalAlignment="Left" Margin="0,12,0,0"/></StackPanel>
        </Border>
      </Grid>
      <ScrollViewer x:Name="PageSettings" Visibility="Collapsed" VerticalScrollBarVisibility="Auto">
        <StackPanel>
          <Grid><Grid.ColumnDefinitions><ColumnDefinition Width="200"/><ColumnDefinition/></Grid.ColumnDefinitions>
            <Grid.RowDefinitions><RowDefinition/><RowDefinition/><RowDefinition/><RowDefinition/><RowDefinition/><RowDefinition/></Grid.RowDefinitions>
            <TextBlock Style="{StaticResource Label}" Text="Resolution"/><ComboBox x:Name="SetResolution" Grid.Column="1" AutomationProperties.Name="Resolution"/>
            <TextBlock Style="{StaticResource Label}" Grid.Row="1" Text="Frame rate"/><ComboBox x:Name="SetFps" Grid.Row="1" Grid.Column="1" AutomationProperties.Name="Frame rate"/>
            <TextBlock Style="{StaticResource Label}" Grid.Row="2" Text="Smooth edges"/><ComboBox x:Name="SetAa" Grid.Row="2" Grid.Column="1" AutomationProperties.Name="Smooth edges"/>
            <TextBlock Style="{StaticResource Label}" Grid.Row="3" Text="Window"/><CheckBox x:Name="SetFull" Grid.Row="3" Grid.Column="1" Content="Full screen (F11 in the game)"/>
            <TextBlock Style="{StaticResource Label}" Grid.Row="4" Text="Slow graphics card"/><CheckBox x:Name="SetUps" Grid.Row="4" Grid.Column="1" Content="Draw smaller and enlarge (FSR)"/>
            <TextBlock Style="{StaticResource Label}" Grid.Row="5" Text="Mods"/><CheckBox x:Name="SetMods" Grid.Row="5" Grid.Column="1" Content="Extras on: F6 sleep, F7 vehicles, F9 phone, F10 first person"/>
          </Grid>
          <TextBlock x:Name="SettingsNote" Style="{StaticResource Text}" Margin="0,16,0,0" FontSize="15" Text="Saved at once, used at the next start. In the game you find them under Esc, Display, Advanced."/>
        </StackPanel>
      </ScrollViewer>
      <Grid x:Name="PageControls" Visibility="Collapsed">
        <Grid.RowDefinitions><RowDefinition Height="*"/><RowDefinition Height="Auto"/></Grid.RowDefinitions>
        <Image x:Name="Poster" Stretch="Uniform"/>
        <TextBlock x:Name="NoPoster" Style="{StaticResource Text}" Visibility="Collapsed" Text="The picture of the controls is not in this folder. The list of all keys opens with the button below."/>
        <StackPanel Grid.Row="1" Orientation="Horizontal" Margin="0,14,0,0"><Button x:Name="OpenPoster" Content="Open the _picture"/><Button x:Name="OpenPdf" Content="_Print (PDF)"/><Button x:Name="OpenKeys" Content="All _keys"/></StackPanel>
      </Grid>
      <Grid x:Name="PageHelp" Visibility="Collapsed">
        <Grid.RowDefinitions><RowDefinition Height="*"/><RowDefinition Height="Auto"/></Grid.RowDefinitions>
        <ScrollViewer VerticalScrollBarVisibility="Auto"><StackPanel x:Name="HelpList"/></ScrollViewer>
        <StackPanel Grid.Row="1" Orientation="Horizontal" Margin="0,14,0,0"><Button x:Name="OpenGuide" Content="Open the _guide"/><Button x:Name="OpenLogs" Content="_Log files"/><Button x:Name="Report" Content="_Ask for help"/><Button x:Name="Again" Content="Install a_gain"/></StackPanel>
      </Grid>
      <Grid x:Name="PageError" Visibility="Collapsed">
        <Grid.RowDefinitions><RowDefinition Height="Auto"/><RowDefinition Height="*"/><RowDefinition Height="Auto"/></Grid.RowDefinitions>
        <TextBlock x:Name="ErrorTitle" Style="{StaticResource Big}" Text="That did not work"/>
        <TextBox x:Name="ErrorText" Grid.Row="1" IsReadOnly="True" TextWrapping="Wrap" Background="#1D2026" Foreground="#F2F2F2" BorderThickness="0" Padding="16" FontSize="18" VerticalScrollBarVisibility="Auto"/>
        <WrapPanel Grid.Row="2" Margin="0,16,0,0"><Button x:Name="Retry" Style="{StaticResource Main}" Content="_Go on"/><Button x:Name="OtherDisc" Style="{StaticResource Main}" Content="_Choose another .iso"/><Button x:Name="CopyError" Content="Copy the te_xt"/><Button x:Name="ErrorLogs" Content="_Log files"/><Button x:Name="ErrorReport" Content="As_k for help"/></WrapPanel>
      </Grid>
    </Grid>
    </DockPanel>
    </Grid>
    <StackPanel Orientation="Horizontal" HorizontalAlignment="Right" VerticalAlignment="Top">
      <Button x:Name="Small" Style="{StaticResource Bar}" AutomationProperties.Name="Minimize"><Path Data="M0,0 H11" Stroke="#E8E8E8" StrokeThickness="1.4"/></Button>
      <Button x:Name="Close" Style="{StaticResource Bar}" AutomationProperties.Name="Close"><Path Data="M0,0 L10,10 M10,0 L0,10" Stroke="#E8E8E8" StrokeThickness="1.4"/></Button>
    </StackPanel>
  </Grid>
</Window>
'@
$window = [Windows.Markup.XamlReader]::Load((New-Object Xml.XmlNodeReader $xaml))
$ui = @{}
foreach ($node in $xaml.SelectNodes('//*[@*[local-name()="Name"]]')) {
    $name = $node.GetAttribute('Name', 'http://schemas.microsoft.com/winfx/2006/xaml')
    if ($name) { $ui[$name] = $window.FindName($name) }
}
$script:setup = $null      # the process of Install.ps1
$script:game = $null       # the process of Start-GtaSaNative.ps1
$script:loading = $false   # the settings are being filled in
$script:stopped = $false
$script:retry = 'home'     # what "Go on" on the page for errors does: home, setup
$script:found = ''         # the disc that Find-Disc has found
$script:search = $null     # looking for it

# ---- the look: the loading screens and the letters of the game, from the player's own disc
$models = Join-Path $Root 'Runtime\run_2026-11-28\MODELS'
$script:letters = $null    # @{ Block; Gothic }, once the files of the disc are there
$script:art = @()          # the loading screens
$script:artAt = 0
$script:words = @{}        # button -> its word now
try { Add-Type -Path (Join-Path $builder 'DiscArt.cs'); [DiscTaskBar]::Own('EDINMYERS.GtaSaNativePort') } catch { } # without it: plain letters, no picture
function New-Picture([int]$width, [int]$height, [byte[]]$bytes, [double]$dpiX = 96, [double]$dpiY = 96) {
    $picture = [Windows.Media.Imaging.BitmapSource]::Create($width, $height, $dpiX, $dpiY, [Windows.Media.PixelFormats]::Bgra32, $null, $bytes, $width * 4)
    $picture.Freeze()
    return $picture
}
# A word as a picture: in the letters of the game, or in those of Windows while the disc is not there.
function New-Word([string]$text, [int]$colour, [switch]$Gothic) {
    if ($script:letters) {
        $size = New-Object int[] 2
        $font = if ($Gothic) { $script:letters.Gothic } else { $script:letters.Block }
        $bytes = $font.Line($text, $colour, 7, $size)
        return New-Picture $size[0] $size[1] $bytes
    }
    $brush = New-Object Windows.Media.SolidColorBrush ([Windows.Media.Color]::FromRgb($colour -shr 16, ($colour -shr 8) -band 255, $colour -band 255))
    $face = New-Object Windows.Media.Typeface (New-Object Windows.Media.FontFamily 'Segoe UI Black, Segoe UI'), 'Normal', 'Bold', 'Normal'
    $line = New-Object Windows.Media.FormattedText $text, ([Globalization.CultureInfo]::InvariantCulture), 'LeftToRight', $face, 72, $brush
    $visual = New-Object Windows.Media.DrawingVisual
    $context = $visual.RenderOpen(); $context.DrawText($line, (New-Object Windows.Point 8, 12)); $context.Close()
    $picture = New-Object Windows.Media.Imaging.RenderTargetBitmap ([int]$line.Width + 16), 120, 96, 96, ([Windows.Media.PixelFormats]::Pbgra32)
    $picture.Render($visual); $picture.Freeze()
    return $picture
}
function Set-Word([string]$name, [string]$text, [int]$colour = 0xACCBF1) {
    $script:words[$name] = @($text, $colour)
    $ui[$name].Content = New-Word $text $colour
    $ui[$name].Tag = New-Word $text 0xF0A030
    [Windows.Automation.AutomationProperties]::SetName($ui[$name], $text)
}
$heads = @{ PageChoose = 'Your disc'; PageTools = 'Tools'; PageWork = 'Installing'; PageSettings = 'Settings'; PageControls = 'Controls'; PageHelp = 'Help'; PageError = 'Mission failed' }
$script:headPictures = @{}
function Read-Look {
    if ($script:letters -or -not ('DiscTexture' -as [type]) -or -not (Test-Path -LiteralPath "$models\FONTS.TXD") -or -not (Test-Path -LiteralPath "$models\TXD\LOADSCS.TXD")) { return }
    try {
        $sheets = @([DiscTexture]::Read("$models\FONTS.TXD"))
        $block = $sheets | Where-Object Name -eq 'font1' | Select-Object -First 1
        $gothic = $sheets | Where-Object Name -eq 'font2' | Select-Object -First 1
        # loadsc0 is the page with the small print. A picture is 512 x 512 and is shown as 4:3.
        $pictures = @([DiscTexture]::Read("$models\TXD\LOADSCS.TXD") | Where-Object Name -ne 'loadsc0')
        if (-not $block -or -not $gothic -or -not $pictures) { return } # still being copied: the next try finds them
        $script:art = @($pictures | Sort-Object { Get-Random } | ForEach-Object { New-Picture $_.Width $_.Height $_.Bgra 96 128 })
        $script:letters = @{ Block = New-Object DiscFont $block, $true; Gothic = New-Object DiscFont $gothic, $false }
        $hud = Join-Path $models 'HUD.TXD'
        $icon = if (Test-Path -LiteralPath $hud) { [DiscTexture]::Read($hud) | Where-Object Name -eq 'fist' | Select-Object -First 1 }
        if ($icon) { $window.Icon = New-Picture $icon.Width $icon.Height $icon.Bgra }
    } catch { $script:letters = $null; $script:art = @(); return }
    $script:headPictures = @{}
    foreach ($name in @($script:words.Keys)) { Set-Word $name $script:words[$name][0] $script:words[$name][1] }
    if ($script:page) { Show-Head $script:page }
    Show-Art -Now
}
function Show-Head([string]$page) {
    $ui.Sheet.Visibility = if ($page -eq 'PageHome') { 'Collapsed' } else { 'Visible' }
    $ui.Head.Visibility = $ui.Sheet.Visibility
    if (-not $heads[$page]) { return }
    if (-not $script:headPictures[$page]) { $script:headPictures[$page] = New-Word $heads[$page] 0xFFFFFF -Gothic }
    $ui.Head.Source = $script:headPictures[$page]
}
# The next loading screen fades in and comes slowly nearer. Without the animations of Windows it only changes.
function Show-Art([switch]$Now) {
    if (-not $script:art) { return }
    $new, $old = if ($script:artAt % 2) { $ui.ArtB, $ui.ArtA } else { $ui.ArtA, $ui.ArtB }
    $new.Source = $script:art[$script:artAt % $script:art.Count]
    $script:artAt++
    $moves = [Windows.SystemParameters]::ClientAreaAnimation -and -not $Shot
    [Windows.Controls.Panel]::SetZIndex($new, 0); [Windows.Controls.Panel]::SetZIndex($old, -1)
    $new.BeginAnimation([Windows.UIElement]::OpacityProperty, $null); $new.Opacity = 1
    foreach ($p in [Windows.Media.ScaleTransform]::ScaleXProperty, [Windows.Media.ScaleTransform]::ScaleYProperty) {
        $new.RenderTransform.BeginAnimation($p, $(if ($moves) { New-Object Windows.Media.Animation.DoubleAnimation 1.0, 1.07, ([TimeSpan]::FromSeconds(11)) }))
    }
    if ($moves -and -not $Now) { $new.BeginAnimation([Windows.UIElement]::OpacityProperty, (New-Object Windows.Media.Animation.DoubleAnimation 0.0, 1.0, ([TimeSpan]::FromSeconds(1.4)))) }
}

$pages = 'PageChoose', 'PageTools', 'PageWork', 'PageHome', 'PageSettings', 'PageControls', 'PageHelp', 'PageError'
function Show-Page([string]$page) {
    foreach ($p in $pages) { $ui[$p].Visibility = if ($p -eq $page) { 'Visible' } else { 'Collapsed' } }
    # While something is installed only the pages that do not touch it can be opened.
    $installed = Test-Installed
    $ui.TabSettings.IsEnabled = $installed
    $ui.Play.Visibility = $ui.OpenSaves.Visibility = if ($installed) { 'Visible' } else { 'Collapsed' }
    $ui.TabHome.Visibility = if ($installed) { 'Collapsed' } else { 'Visible' }
    $last = if ($installed -and $page -notin 'PageHome', 'PageWork') { 'back' } else { 'quit' } # the last word of the menu
    if ($script:words['Quit'][0] -ne $last) { Set-Word 'Quit' $last }
    $ui.Note.Visibility = if ($ui.HomeText.Text -or $ui.Update.Visibility -eq 'Visible') { 'Visible' } else { 'Collapsed' }
    Show-Head $page
    $script:page = $page
}
function Test-Installed {
    return (Test-Path -LiteralPath $exe) -and ((Test-Path -LiteralPath "$logDir\ready.txt") -or -not (Test-Path -LiteralPath "$logDir\finished-steps.txt"))
}
# Files of a new version that are not in the game yet: Compile-Port.ps1 keeps the checksums of what it built. unfinished.txt: building
# it in was stopped.
function Test-Update {
    if (Test-Path -LiteralPath "$logDir\unfinished.txt") { return $true }
    $known = Join-Path $Root 'Builds\native\build\sources.txt'
    # The setup of 23 December 2026 did not write this list yet. A folder that was only copied to this PC has neither.
    if (-not (Test-Path -LiteralPath $known)) { return Test-Path -LiteralPath "$logDir\finished-steps.txt" }
    $old = [IO.File]::ReadAllLines($known)
    $sha = [Security.Cryptography.SHA1]::Create()
    foreach ($file in (New-Object IO.DirectoryInfo (Join-Path $Root 'Builds\native')).GetFiles()) {
        if (("{0} {1}" -f [BitConverter]::ToString($sha.ComputeHash([IO.File]::ReadAllBytes($file.FullName))).Replace('-', ''), $file.Name) -notin $old) { return $true }
    }
    return $false
}
# What may go wrong on this PC, in one or two sentences.
function Get-PcNote {
    $notes = @()
    if (Test-Path -LiteralPath "$logDir\finished-steps.txt") { $notes += 'An installation was begun here. It goes on where it stopped.' }
    try {
        $free = (New-Object IO.DriveInfo $Root.Substring(0, 1)).AvailableFreeSpace / 1GB
        if ($free -lt 15 -and -not $notes) { $notes += ('Drive {0}: has only {1:N0} GB free. The installation needs 15 GB.' -f $Root.Substring(0, 1), [Math]::Floor($free)) }
        $memory = (New-Object Microsoft.VisualBasic.Devices.ComputerInfo).TotalPhysicalMemory / 1GB
        if ($memory -lt 14) { $notes += ('This PC has {0:N0} GB of memory: it works, but it takes longer. Close all other programs.' -f $memory) }
        $control = Get-ItemProperty 'HKLM:\SYSTEM\CurrentControlSet\Control\CI\Policy' -ErrorAction SilentlyContinue
        if ($control -and $control.PSObject.Properties['VerifiedAndReputablePolicyState'] -and $control.VerifiedAndReputablePolicyState -eq 1) {
            $notes += 'Smart App Control of Windows is on. It may block the finished game, because your PC makes it and no company has signed it.'
        }
    } catch { }
    return $notes -join "`n"
}
# It can go on without a question: the files of the disc are copied, or the right disc is still where it was.
function Test-Begun {
    $steps = "$logDir\finished-steps.txt"
    if (-not (Test-Path -LiteralPath $steps)) { return $false }
    $done = [IO.File]::ReadAllLines($steps)
    if ($done -contains '3') { return $true }
    return ($done -contains '2') -and (Test-Path -LiteralPath "$logDir\disc.txt") -and (Test-Path -LiteralPath ([IO.File]::ReadAllText("$logDir\disc.txt").Trim()))
}
# The page before the installation. With a disc that was found one button is enough.
function Show-Choose([string]$note) {
    $begun = Test-Begun
    $disc = if ($begun) { '' } else { $script:found }
    $ui.ChooseTitle.Text = if ($disc) { 'Install from this disc?' } else { 'Choose your disc image' }
    $ui.Found.Text = if ($disc.Length -eq 3) { "The disc in drive $disc" } elseif ($disc) { [IO.Path]::GetFileName($disc) } else { '' }
    $ui.Found.Visibility = $ui.ChooseOther.Visibility = if ($disc) { 'Visible' } else { 'Collapsed' }
    $ui.DropText.Text = if ($disc) { 'or drop another file here' } else { 'or drop the file here' }
    $ui.Choose.Content = if ($begun) { '_Go on' } elseif ($disc) { '_Install' } else { '_Choose your .iso' }
    $ui.DiscNote.Text = $note
    Show-Page 'PageChoose'
}
# Looks for the disc beside the window: a drive can take seconds until it answers.
function Start-Search {
    if ($script:search -or (Test-Begun)) { return }
    $ps = [PowerShell]::Create().AddScript('param($file, $root) . $file; Find-Disc $root').AddArgument((Join-Path $builder 'Folder.ps1')).AddArgument($Root)
    $script:search = @{ Shell = $ps; Result = $ps.BeginInvoke() }
}
function Update-Search {
    if (-not $script:search.Result.IsCompleted) { return }
    $script:found = try { [string]($script:search.Shell.EndInvoke($script:search.Result) | Select-Object -Last 1) } catch { '' }
    $script:search.Shell.Dispose(); $script:search = $null
    if ($script:page -eq 'PageChoose') { Show-Choose $ui.DiscNote.Text }
}
function Test-Running($process) { return $process -and -not $process.HasExited }
function Show-Home {
    if (Test-Running $script:setup) { Show-Page 'PageWork' }
    elseif (Test-Installed) {
        $new = Test-Update
        $ui.Update.Visibility = if ($new) { 'Visible' } else { 'Collapsed' }
        if ($new) {
            # Until 2026-12-26 the game was compiled from other parts (main_0.cpp ...): none of them can be used again.
            $all = Test-Path -LiteralPath (Join-Path $Root 'Builds\native\build\unity\main\main_0.cpp')
            $ui.HomeText.Text = $(if (Test-Path -LiteralPath "$logDir\unfinished.txt") { 'Building in the new version is not finished. Press "Update the game" to go on where it stopped.' }
                else { 'A new version is in this folder. Press "Update the game" to build it in: ' + $(if ($all) { 'this time the whole game is built again, which takes about as long as the first time.' } else { 'only what changed is built again.' }) }) + ' Your saves and settings stay.'
        }
        Show-Page 'PageHome'
    } elseif ($fault = Get-FolderFault $Root) { # before anything is chosen
        $script:retry = 'home'
        $ui.ErrorTitle.Text = 'The game cannot be made in this folder'
        $ui.ErrorText.Text = "$fault`n`nClose this window first. Then open ""Play GTA San Andreas.cmd"" in the new place."
        $ui.OtherDisc.Visibility = 'Collapsed'; $ui.Retry.Visibility = 'Visible'
        Show-Page 'PageError'
    } else {
        Show-Choose (Get-PcNote)
        Start-Search
    }
}
function Open-Path([string]$path) {
    try { Start-Process -FilePath $path } catch { [void][Windows.MessageBox]::Show($window, "Windows could not open this:`n$path", 'GTA San Andreas') }
}

# ---- the installation
function Read-Status {
    $status = @{}
    try {
        foreach ($line in [IO.File]::ReadAllLines($statusFile)) { $key, $value = $line -split '=', 2; if ($value -ne $null) { $status[$key] = $value.Replace([string][char]0x2028, "`n") } }
    } catch { } # being written right now, or not there yet
    return $status
}
function Start-Setup([string]$disc, [switch]$InstallTools) {
    [void][IO.Directory]::CreateDirectory($logDir)
    Remove-Item -LiteralPath $statusFile -ErrorAction SilentlyContinue
    if ($disc) { $script:Source = $disc }
    $info = New-Object Diagnostics.ProcessStartInfo $shell
    $info.Arguments = '-NoLogo -NoProfile -ExecutionPolicy Bypass -File "{0}" -Window{1}' -f (Join-Path $builder 'Install.ps1'), $(if ($InstallTools) { ' -InstallTools' })
    $info.UseShellExecute = $false
    $info.CreateNoWindow = $true
    $info.EnvironmentVariables['GTA_SOURCE'] = [string]$script:Source # a drive such as E:\ would break the quotes
    $info.EnvironmentVariables['GTA_STATUS'] = $statusFile
    $script:stopped = $false
    $script:setup = [Diagnostics.Process]::Start($info)
    $ui.WorkText.Text = 'Starting'; $ui.Left.Text = ''; $ui.Bar.Value = 0
    $ui.Stop.IsEnabled = $true
    Show-Page 'PageWork'
}
function Format-Left([double]$seconds) {
    if ($seconds -le 0) { return '' }
    if ($seconds -lt 90) { return 'about a minute left' }
    return 'about {0} minutes left' -f [Math]::Ceiling($seconds / 60)
}
function Update-Setup {
    $status = Read-Status
    if ($status.text -and $status.state -eq 'work') { $ui.WorkText.Text = $status.text }
    $ui.Bar.IsIndeterminate = -not $status.percent -and $status.state -eq 'work' # the installers of the tools do not say how far they are
    if ($status.percent) { $ui.Bar.Value = [double]::Parse($status.percent, [Globalization.CultureInfo]::InvariantCulture) }
    if ($status.left) { $ui.Left.Text = Format-Left ([double]$status.left) }
    $window.Title = if ($ui.Bar.Value -gt 0) { '{0:N0} % - GTA San Andreas' -f $ui.Bar.Value } else { 'GTA San Andreas' }
    if ($ui.Details.Visibility -eq 'Visible') {
        try {
            $stream = [IO.File]::Open("$logDir\setup-output.txt", 'Open', 'Read', 'ReadWrite')
            try {
                [void]$stream.Seek(-[Math]::Min(6000, $stream.Length), 'End')
                $text = (New-Object IO.StreamReader $stream).ReadToEnd()
            } finally { $stream.Dispose() }
            if ($text -ne $ui.Details.Text) { $ui.Details.Text = $text; $ui.Details.ScrollToEnd() }
        } catch { }
    }
    if (Test-Running $script:setup) { return }
    $code = try { $script:setup.ExitCode } catch { $null } # not known of one that an earlier window started
    if ($null -eq $code) { $code = if (Test-Path -LiteralPath "$logDir\ready.txt") { 0 } else { 1 } }
    $ui.Bar.IsIndeterminate = $false
    $script:setup = $null
    $window.Title = 'GTA San Andreas'
    if ($script:stopped) { Show-Home; return }
    $status = Read-Status
    if ($code -eq 0) {
        $ui.Update.Visibility = 'Collapsed' # it is built in
        $ui.HomeText.Text = 'The game is ready. The first start can stand still for up to two minutes while the graphics driver prepares itself.'
        Show-Page 'PageHome'
        [void]$window.Activate()
    } elseif ($status.state -eq 'tools') {
        $ui.ToolsText.Text = '- ' + ($status.text -replace "`n", "`n- ")
        Show-Page 'PageTools'
        [void]$window.Activate()
    } else {
        $ui.ErrorText.Text = if ($status.state -in 'error', 'disc' -and $status.text) { $status.text } else { "The installation stopped without a message (code $code). What is finished is kept.`n`nPress ""Go on"". If it stops here again, ask for help and add the file:`n$logDir\setup-output.txt" }
        $disc = $status.state -eq 'disc'
        $ui.ErrorTitle.Text = if ($disc) { 'This disc image does not work' } else { 'That did not work' }
        $ui.OtherDisc.Visibility = if ($disc) { 'Visible' } else { 'Collapsed' }
        $ui.Retry.Visibility = if ($disc) { 'Collapsed' } else { 'Visible' }
        $script:retry = 'setup'
        Show-Page 'PageError'
        [void]$window.Activate()
    }
}
function Stop-Setup {
    if (-not (Test-Running $script:setup)) { return }
    $script:stopped = $true
    $ui.Stop.IsEnabled = $false
    $ui.WorkText.Text = 'Stopping'
    # With everything it has started: the compilers. taskkill complains about those that end by themselves meanwhile: not an error.
    $ErrorActionPreference = 'Continue'
    & "$env:SystemRoot\System32\taskkill.exe" /T /F /PID $script:setup.Id 2>&1 | Out-Null
}
function Confirm-Disc([string]$path) {
    if (-not $path) { return }
    if (Test-Running $script:setup) { return }
    $isFolder = Test-Path -LiteralPath $path -PathType Container
    if (-not $isFolder -and [IO.Path]::GetExtension($path) -ne '.iso' -and [IO.Path]::GetFileName($path) -ne 'SLUS_209.46') {
        [void][Windows.MessageBox]::Show($window, "This is not an .iso file:`n$path`n`nUnpack a .zip, .7z or .rar first. A .bin with a .cue has to be converted to .iso.", 'GTA San Andreas')
        return
    }
    Start-Setup $path
}
function Select-Disc {
    $dialog = New-Object Microsoft.Win32.OpenFileDialog -Property @{ Title = 'Your GTA San Andreas disc image'; Filter = 'Disc image (*.iso)|*.iso' }
    if ($dialog.ShowDialog($window)) { Confirm-Disc $dialog.FileName }
}

# ---- the settings: the file the game itself writes, and settings.ini next to the files of the disc for the mods
$frameRates = '30', '60', '120', '144', '0' # as in gta_sa_pcmenu.inc (kFrameRates); 0 = no limit
$resolutions = '640x480', '800x600', '1024x768', '1280x960', '1600x1200', '1280x720', '1366x768', '1600x900', '1920x1080', '2560x1440', '3840x2160'
$portSettings = if ($env:PS2X_MC0_DIR) { Join-Path (Split-Path -Parent $env:PS2X_MC0_DIR) 'gta_sa_port_settings.ini' }
    else { Join-Path ([Environment]::GetFolderPath('MyDocuments')) 'GTA San Andreas User Files\gta_sa_port_settings.ini' }
$playerSettings = Join-Path $Root 'Runtime\run_2026-11-28\settings.ini'
function Read-Ini([string]$path) {
    $values = @{}
    if (Test-Path -LiteralPath $path) {
        foreach ($line in [IO.File]::ReadAllLines($path)) { if ($line -match '^\s*([A-Za-z0-9]+)\s*=\s*([^#;\s]+)') { $values[$Matches[1]] = $Matches[2] } }
    }
    return $values
}
# Changes these lines and leaves all others as they are.
function Write-Ini([string]$path, [Collections.IDictionary]$changes, [string]$first) {
    $lines = New-Object Collections.Generic.List[string]
    if (Test-Path -LiteralPath $path) { $lines.AddRange([IO.File]::ReadAllLines($path)) } else { $lines.Add($first) }
    foreach ($key in $changes.Keys) {
        $at = $lines.FindIndex([Predicate[string]] { param($l) $l -match "^\s*$key\s*=" })
        $text = "$key=$($changes[$key])"
        if ($at -ge 0) { $lines[$at] = $text } else { $lines.Add($text) }
    }
    [void][IO.Directory]::CreateDirectory((Split-Path -Parent $path))
    [IO.File]::WriteAllLines("$path.new", $lines)
    if (Test-Path -LiteralPath $path) { [IO.File]::Replace("$path.new", $path, [NullString]::Value) } else { [IO.File]::Move("$path.new", $path) }
}
function Show-Settings {
    $script:loading = $true
    $v = Read-Ini $portSettings
    $resolution = if ($v.Resolution -in $resolutions) { $v.Resolution } else { '640x480' }
    $ui.SetResolution.SelectedIndex = [Array]::IndexOf($resolutions, $resolution)
    $ui.SetFps.SelectedIndex = if ($v.FrameRate -in $frameRates) { [Array]::IndexOf($frameRates, $v.FrameRate) } elseif ($v.FrameLimiter -eq '0') { 1 } else { 0 }
    $ui.SetAa.SelectedIndex = [Math]::Max(0, [Math]::Min(5, [int]('0' + ($v.AntiAliasing -replace '\D'))))
    $ui.SetFull.IsChecked = $v.Fullscreen -eq '1'
    $ui.SetUps.IsChecked = $v.Upscaling -eq '1'
    $ui.SetMods.IsChecked = (Read-Ini $playerSettings).Mods -ne '0'
    $playing = Test-Running $script:game
    foreach ($name in 'SetResolution', 'SetFps', 'SetAa', 'SetFull', 'SetUps', 'SetMods') { $ui[$name].IsEnabled = -not $playing }
    $ui.SettingsNote.Text = if ($playing) { 'The game is running. Change them there: Esc, Display, Advanced.' } else { 'Saved at once, used at the next start. In the game you find them under Esc, Display, Advanced.' }
    $script:loading = $false
    Show-Page 'PageSettings'
}
function Save-Setting([Collections.IDictionary]$changes, [switch]$Player) {
    if ($script:loading) { return }
    try {
        if ($Player) { Write-Ini $playerSettings $changes '# GTA San Andreas native port: player settings.' }
        else { Write-Ini $portSettings $changes '; GTA San Andreas native port: Display settings, written by the game when they change.' }
    } catch { [void][Windows.MessageBox]::Show($window, "This setting could not be saved:`n$($_.Exception.Message)", 'GTA San Andreas') }
}

# ---- the game
function Start-Game {
    if (Test-Running $script:game) { return }
    $info = New-Object Diagnostics.ProcessStartInfo $shell
    $info.Arguments = '-NoLogo -NoProfile -ExecutionPolicy Bypass -File "{0}"' -f $starter
    $info.UseShellExecute = $false
    $info.CreateNoWindow = $true
    if ((Read-Ini $playerSettings).Mods -eq '0') { $info.EnvironmentVariables['PS2X_GTA_MODS'] = '0' }
    $script:game = [Diagnostics.Process]::Start($info)
    $ui.Play.IsEnabled = $false
    Set-Word 'Play' 'running' 0xFFFFFF
    $window.WindowState = 'Minimized'
}
function Update-Game {
    if (Test-Running $script:game) { return }
    $code = $script:game.ExitCode
    $script:game = $null
    $ui.Play.IsEnabled = $true
    Set-Word 'Play' 'play' 0xFFFFFF
    if ($code -eq 5) { $ui.HomeText.Text = "The game stopped because of an error. The newest file in this folder says more:`n$logs" }
    elseif ($ui.Update.Visibility -ne 'Visible') { $ui.HomeText.Text = '' } # the first start is over
    if ($script:page -eq 'PageHome') { Show-Home } # says again that a new version waits
    if ($code -notin 0, 5) { # Start-GtaSaNative.ps1 says the reasons it knows in a window of its own: 5, or 0 when nothing is wrong
        $ui.ErrorText.Text = "The game stopped with an error (code $code).`n`nInstall the newest driver of your graphics card and try again. The reason is in the newest file in the folder:`n$logs"
        $ui.ErrorTitle.Text = 'The game stopped'
        $ui.OtherDisc.Visibility = 'Collapsed'; $ui.Retry.Visibility = 'Visible'
        $script:retry = 'home'
        Show-Page 'PageError'
    }
    $window.WindowState = 'Normal'
    [void]$window.Activate()
}

# ---- controls and help
$poster = Join-Path $Root 'Documentation\controls-poster.png'
$posterPdf = Join-Path $Root 'Documentation\controls-poster.pdf'
$keys = Join-Path $Root 'Documentation\controls-legend.md'
function Show-Controls {
    if (-not $ui.Poster.Source -and (Test-Path -LiteralPath $poster)) {
        $image = New-Object Windows.Media.Imaging.BitmapImage
        $image.BeginInit(); $image.CacheOption = 'OnLoad'; $image.UriSource = New-Object Uri $poster; $image.EndInit()
        $ui.Poster.Source = $image
    }
    $ui.NoPoster.Visibility = if ($ui.Poster.Source) { 'Collapsed' } else { 'Visible' }
    $ui.OpenPoster.IsEnabled = Test-Path -LiteralPath $poster
    $ui.OpenPdf.IsEnabled = Test-Path -LiteralPath $posterPdf
    $ui.OpenKeys.IsEnabled = Test-Path -LiteralPath $keys
    Show-Page 'PageControls'
}
$help = @(
    'The game starts and closes', 'Install the newest driver of your graphics card (NVIDIA, AMD or Intel). The reason is in the newest file under "Log files".'
    'It is too slow', 'Settings: a lower resolution, smooth edges off, "Draw smaller and enlarge" on. If it is still too slow, choose 30 frames.'
    'The picture stands still at the first start', 'The graphics driver prepares itself, on some cards for up to two minutes. Do not close it.'
    'No sound', 'Plug in the headset or speakers. The game finds them within five seconds.'
    'The mouse is caught in the window', 'F2 frees it. A click in the window catches it again.'
    'Another version of the disc', 'Only the USA disc, version 3.00, Greatest Hits (SLUS-20946) works. Not PAL, not version 1.03, not the PC or Xbox game.'
    'The PC is slow during the installation', 'Tick "Slower" on the page of the installation: half of the PC stays free, and it takes longer. It works from the next minute on.'
    'The memory ran out during the installation', 'Close all other programs, above all the browser, and press "Go on". What is finished is kept.'
    'The tools cannot be installed', 'Install them yourself: "Visual Studio 2022 Build Tools" with "Desktop development with C++", and Git. "Open the guide" has the links. Then open this window again.'
    'Windows or a virus scanner blocks the game', 'The game is made on your PC and has no signature of a company. Allow it in the virus scanner. "Smart App Control" of Windows 11 can only be turned off in Windows Security.'
    'Where are my saves?', '"My saves" in the menu on the left. Copy this folder to keep a backup.'
)
for ($i = 0; $i -lt $help.Count; $i += 2) {
    $head = New-Object Windows.Controls.TextBlock -Property @{ Text = $help[$i]; FontWeight = 'SemiBold'; FontSize = 16; Margin = '0,0,0,3'; TextWrapping = 'Wrap' }
    $body = New-Object Windows.Controls.TextBlock -Property @{ Text = $help[$i + 1]; Style = $window.FindResource('Text') }
    [void]$ui.HelpList.Children.Add($head); [void]$ui.HelpList.Children.Add($body)
}

foreach ($r in $resolutions) { [void]$ui.SetResolution.Items.Add(($r -replace 'x', ' x ') + $(if ($r -eq '640x480') { '  (as on the PS2)' })) }
foreach ($t in '30 frames a second (as on the PS2)', '60 frames a second', 'Up to 120 (fast PC)', 'Up to 144 (fast PC)', 'No limit (fast PC)') { [void]$ui.SetFps.Items.Add($t) }
foreach ($t in 'Off', 'FXAA (fast)', 'X2', 'X4', 'X8', 'X16 (slowest)') { [void]$ui.SetAa.Items.Add($t) }

# Said only before the game has run here once.
if (Get-ChildItem -LiteralPath $logs -Filter 'gta_sa_native_*.log' -ErrorAction SilentlyContinue | Select-Object -First 1) { $ui.HomeText.Text = '' }
Set-Word 'Play' 'play' 0xFFFFFF; Set-Word 'TabHome' 'install' 0xFFFFFF; Set-Word 'TabSettings' 'settings'; Set-Word 'TabControls' 'controls'
Set-Word 'OpenSaves' 'my saves'; Set-Word 'TabHelp' 'help'; Set-Word 'Quit' 'quit'
# Alt and the first letter, as before. The words are pictures.
foreach ($key in @{ P = 'Play'; T = 'TabSettings'; C = 'TabControls'; V = 'OpenSaves'; H = 'TabHelp'; Q = 'Quit' }.GetEnumerator()) { [Windows.Input.AccessKeyManager]::Register($key.Key, $ui[$key.Value]) }
$ui.Quit.Add_Click({ if ($script:words['Quit'][0] -eq 'back') { Show-Home } else { $window.Close() } }); $ui.Close.Add_Click({ $window.Close() })
$ui.Small.Add_Click({ $window.WindowState = 'Minimized' })
$window.Add_PreviewKeyDown({ if ($_.Key -eq 'Escape' -and $script:page -in 'PageSettings', 'PageControls', 'PageHelp') { Show-Home; $_.Handled = $true } })
# The picture is 4:3 and as high as the window. A window without a frame is larger than the screen when it is maximized.
$window.Add_SizeChanged({ $ui.Art.Width = [Math]::Min($ui.Whole.ActualWidth, $ui.Whole.ActualHeight * 4 / 3) })
$window.Add_StateChanged({ $ui.Whole.Margin = if ($window.WindowState -eq 'Maximized') { '7' } else { '0' } })
$ui.TabHome.Add_Click({ Show-Home })
$ui.TabSettings.Add_Click({ Show-Settings })
$ui.TabControls.Add_Click({ Show-Controls })
$ui.TabHelp.Add_Click({ Show-Page 'PageHelp' })
$ui.Choose.Add_Click({ if (Test-Begun) { Start-Setup } elseif ($script:found) { Confirm-Disc $script:found } else { Select-Disc } })
$ui.ChooseOther.Add_Click({ Select-Disc })
$ui.Update.Add_Click({ Start-Setup })
$ui.OpenSaves.Add_Click({ if (Test-Path -LiteralPath $saves) { Open-Path $saves } else { [void][Windows.MessageBox]::Show($window, 'There are no saves yet. The game makes this folder when you save for the first time.', 'GTA San Andreas') } })
$ui.ToolsYes.Add_Click({ Start-Setup -InstallTools })
$ui.ToolsNo.Add_Click({ Show-Home })
$ui.ToolsTerms.Add_Click({ Open-Path 'https://visualstudio.microsoft.com/license-terms/'; Open-Path 'https://git-scm.com/about/free-and-open-source' })
$ui.Stop.Add_Click({ Stop-Setup })
# The setup looks for this file before every round of the compiler (Limit-Processor in CompilerEnv.ps1).
$ui.Slower.IsChecked = Test-Path -LiteralPath "$logDir\slower.txt"
$ui.Slower.Add_Click({
    try {
        if ($ui.Slower.IsChecked) { [void][IO.Directory]::CreateDirectory($logDir); [IO.File]::WriteAllText("$logDir\slower.txt", '') } else { [IO.File]::Delete("$logDir\slower.txt") }
    } catch { $ui.Slower.IsChecked = -not $ui.Slower.IsChecked }
})
$ui.ShowDetails.Add_Click({
    $on = $ui.Details.Visibility -ne 'Visible'
    $ui.Details.Visibility = if ($on) { 'Visible' } else { 'Hidden' }
    $ui.ShowDetails.Content = if ($on) { 'Hide _details' } else { 'Show _details' }
})
$ui.Play.Add_Click({ Start-Game })
$ui.SetResolution.Add_SelectionChanged({
    $r = $resolutions[$ui.SetResolution.SelectedIndex]; $w, $h = $r -split 'x'
    Save-Setting ([ordered]@{ Resolution = $r; Widescreen = [int]([int]$w * 10 -gt [int]$h * 15) }) # as the menu of the game does
})
$ui.SetFps.Add_SelectionChanged({ Save-Setting @{ FrameRate = $frameRates[$ui.SetFps.SelectedIndex]; FrameLimiter = [int]($ui.SetFps.SelectedIndex -eq 0) } })
$ui.SetAa.Add_SelectionChanged({ Save-Setting @{ AntiAliasing = $ui.SetAa.SelectedIndex } })
$ui.SetFull.Add_Click({ Save-Setting @{ Fullscreen = [int][bool]$ui.SetFull.IsChecked } })
$ui.SetUps.Add_Click({ Save-Setting @{ Upscaling = [int][bool]$ui.SetUps.IsChecked } })
$ui.SetMods.Add_Click({ Save-Setting @{ Mods = [int][bool]$ui.SetMods.IsChecked } -Player })
$ui.OpenPoster.Add_Click({ Open-Path $poster })
$ui.OpenPdf.Add_Click({ Open-Path $posterPdf })
$ui.OpenKeys.Add_Click({ Open-Path $keys })
$ui.OpenGuide.Add_Click({ Open-Path 'https://github.com/EDINMYERS/gta-sa-native-port/blob/project/GUIDE.md' })
$openLogs = { if (Test-Path -LiteralPath $logs) { Open-Path $logs } else { Open-Path $Root } }
$ui.OpenLogs.Add_Click($openLogs); $ui.ErrorLogs.Add_Click($openLogs)
$ui.Report.Add_Click({ Open-Path $issues }); $ui.ErrorReport.Add_Click({ Open-Path $issues })
$ui.Again.Add_Click({ Show-Choose 'What is finished and unchanged is kept.' })
$ui.Retry.Add_Click({ if ($script:retry -eq 'setup') { Start-Setup } else { Show-Home } })
$ui.OtherDisc.Add_Click({ Select-Disc })
$ui.CopyError.Add_Click({ try { [Windows.Clipboard]::SetText($ui.ErrorText.Text) } catch { } })
$window.Add_DragOver({ $_.Effects = if ($_.Data.GetDataPresent('FileDrop') -and -not (Test-Running $script:setup)) { 'Copy' } else { 'None' }; $_.Handled = $true })
$window.Add_Drop({ if ($_.Data.GetDataPresent('FileDrop')) { $script:dropped = [string]$_.Data.GetData('FileDrop')[0]; [void]$window.Dispatcher.BeginInvoke([Action] { Confirm-Disc $script:dropped }) } })
$window.Add_Closing({
    if (-not (Test-Running $script:setup)) { return }
    $answer = [Windows.MessageBox]::Show($window, "The installation is not finished. Stop it?`n`nWhat is finished is kept, and it goes on here the next time.", 'GTA San Andreas', 'YesNo', 'Question', 'No')
    if ($answer -eq 'Yes') { Stop-Setup } else { $_.Cancel = $true }
})
$timer = New-Object Windows.Threading.DispatcherTimer -Property @{ Interval = [TimeSpan]::FromMilliseconds(700) }
$timer.Add_Tick({
    if ($script:setup) { Update-Setup }
    if ($script:game) { Update-Game }
    if ($script:search) { Update-Search }
    if (-not $script:letters) { Read-Look } # the installation has just copied them
    # A new picture every nine seconds, only while the window is seen: nothing is drawn beside the game.
    if ($script:art -and $window.WindowState -ne 'Minimized' -and -not $script:game -and ((Get-Date) - $script:artSince).TotalSeconds -ge 9) { $script:artSince = Get-Date; Show-Art }
})
$script:artSince = Get-Date
Read-Look

if ($Shot) { # every page as a picture, without showing the window on the screen
    [void][IO.Directory]::CreateDirectory($Shot)
    $window.WindowStartupLocation = 'Manual'; $window.Left = -4000; $window.Top = 0; $window.ShowInTaskbar = $false; $window.ShowActivated = $false
    $window.Height = [Math]::Min($window.Height, 1032 / $Scale); $window.Width = [Math]::Min($window.Width, 1920 / $Scale)
    $window.Show()
    $ui.ToolsText.Text = "- Microsoft Visual Studio 2022 Build Tools with C++ and CMake (about 7 GB)`n- Git (about 60 MB)"
    $ui.WorkText.Text = 'Compiling the game'; $ui.Bar.Value = 63; $ui.Left.Text = Format-Left 370
    $ui.ErrorText.Text = "This is another version of the game, or it is damaged. The port needs the USA disc for the PS2, version 3.00 (Greatest Hits, SLUS-20946)."
    $ui.ErrorTitle.Text = 'This disc image does not work'; $ui.Retry.Visibility = 'Collapsed'
    foreach ($p in $pages + 'PageFound') {
        if ($p -eq 'PageSettings') { Show-Settings } elseif ($p -eq 'PageControls') { Show-Controls }
        elseif ($p -eq 'PageFound') { $script:found = "$Root\GTA San Andreas.iso"; Show-Choose '' } else { Show-Page $p }
        $ui.Art.Width = [Math]::Min($ui.Whole.ActualWidth, $ui.Whole.ActualHeight * 4 / 3)
        if ($p -ne 'PageHome') { Show-Art -Now }
        $window.UpdateLayout()
        $window.Dispatcher.Invoke([Action] {}, 'ApplicationIdle')
        $bitmap = New-Object Windows.Media.Imaging.RenderTargetBitmap ([int]($window.ActualWidth * $Scale)), ([int]($window.ActualHeight * $Scale)), (96 * $Scale), (96 * $Scale), ([Windows.Media.PixelFormats]::Pbgra32)
        $bitmap.Render($window)
        $encoder = New-Object Windows.Media.Imaging.PngBitmapEncoder
        $encoder.Frames.Add([Windows.Media.Imaging.BitmapFrame]::Create($bitmap))
        $file = [IO.File]::Create((Join-Path $Shot "$p.png")); $encoder.Save($file); $file.Dispose()
    }
    $window.Close()
    exit 0
}

# One window for each folder.
$name = 'GtaSaPort_' + [BitConverter]::ToString([Security.Cryptography.SHA1]::Create().ComputeHash([Text.Encoding]::UTF8.GetBytes($Root.ToLowerInvariant()))).Replace('-', '')
$first = $false
$mutex = New-Object Threading.Mutex $true, $name, ([ref]$first)
if (-not $first) { [void][Windows.MessageBox]::Show('This window is open already. Look for "GTA San Andreas" in the task bar.', 'GTA San Andreas'); exit 0 }

$window.Add_ContentRendered({
    $timer.Start()
    if ($script:setup) { return }
    if ($Source) { Confirm-Disc $Source } else { Show-Home }
})
# An installation whose window is gone (it was ended in the task manager, for example) still runs: this window shows it.
$running = Read-Status
if ($running.pid -and $running.state -eq 'work') {
    $process = Get-CimInstance Win32_Process -Filter "ProcessId=$([int]$running.pid)" -ErrorAction SilentlyContinue
    if ($process -and $process.CommandLine -like '*Install.ps1*-Window*') { $script:setup = Get-Process -Id $process.ProcessId; $null = $script:setup.Handle }
}
# On a small screen, or with everything enlarged to 200 %, the window may not be larger than the screen.
$area = [Windows.SystemParameters]::WorkArea
$window.Height = [Math]::Min($window.Height, $area.Height); $window.Width = [Math]::Min($window.Width, $area.Width)
if ($Away) { $window.WindowStartupLocation = 'Manual'; $window.Left = -4000; $window.Top = 0; $window.ShowInTaskbar = $false; $window.ShowActivated = $false }
Show-Home
try { [void]$window.ShowDialog() }
catch { [void][Windows.MessageBox]::Show("This window had to close:`n$($_.Exception.Message)`n`nThe setup also works without it: open a command prompt in the folder of the game and enter`n""Play GTA San Andreas.cmd"" /console", 'GTA San Andreas'); exit 1 }
finally { $mutex.ReleaseMutex() }
exit 0
