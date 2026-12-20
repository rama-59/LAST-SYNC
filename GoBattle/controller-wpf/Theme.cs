using System.Windows;
using System.Windows.Markup;
namespace GoBattleControl;
internal static class Theme
{
    public static void Apply(Window window)
    {
        const string xaml="""
<ResourceDictionary xmlns="http://schemas.microsoft.com/winfx/2006/xaml/presentation" xmlns:x="http://schemas.microsoft.com/winfx/2006/xaml">
 <Style TargetType="Button">
  <Setter Property="Background" Value="#E8EFF9"/><Setter Property="Foreground" Value="#174C86"/>
  <Setter Property="Padding" Value="17,9"/><Setter Property="Margin" Value="0,5,9,5"/>
  <Setter Property="FontWeight" Value="SemiBold"/><Setter Property="BorderBrush" Value="#CDDCEF"/><Setter Property="BorderThickness" Value="1"/>
  <Setter Property="Cursor" Value="Hand"/>
  <Setter Property="Template"><Setter.Value><ControlTemplate TargetType="Button">
   <Border x:Name="Chrome" Background="{TemplateBinding Background}" BorderBrush="{TemplateBinding BorderBrush}" BorderThickness="{TemplateBinding BorderThickness}" CornerRadius="6" Padding="{TemplateBinding Padding}">
    <ContentPresenter HorizontalAlignment="Center" VerticalAlignment="Center" RecognizesAccessKey="True"/>
   </Border>
   <ControlTemplate.Triggers>
    <Trigger Property="IsMouseOver" Value="True"><Setter TargetName="Chrome" Property="Opacity" Value="0.82"/></Trigger>
    <Trigger Property="IsPressed" Value="True"><Setter TargetName="Chrome" Property="Opacity" Value="0.65"/></Trigger>
    <Trigger Property="IsEnabled" Value="False"><Setter Property="Opacity" Value="0.4"/><Setter Property="Cursor" Value="Arrow"/></Trigger>
   </ControlTemplate.Triggers>
  </ControlTemplate></Setter.Value></Setter>
 </Style>
 <Style TargetType="TabItem">
  <Setter Property="Foreground" Value="#66758A"/><Setter Property="Padding" Value="20,12"/><Setter Property="Margin" Value="0,0,5,7"/>
  <Setter Property="Template"><Setter.Value><ControlTemplate TargetType="TabItem">
   <Border x:Name="Tab" Background="#E8EDF4" CornerRadius="7" Padding="{TemplateBinding Padding}">
    <ContentPresenter ContentSource="Header" HorizontalAlignment="Center" VerticalAlignment="Center"/>
   </Border>
   <ControlTemplate.Triggers>
    <Trigger Property="IsSelected" Value="True"><Setter TargetName="Tab" Property="Background" Value="#174C86"/><Setter Property="Foreground" Value="White"/><Setter Property="FontWeight" Value="SemiBold"/></Trigger>
    <Trigger Property="IsMouseOver" Value="True"><Setter TargetName="Tab" Property="Opacity" Value="0.86"/></Trigger>
   </ControlTemplate.Triggers>
  </ControlTemplate></Setter.Value></Setter>
 </Style>
 <Style TargetType="TabControl">
  <Setter Property="Template"><Setter.Value><ControlTemplate TargetType="TabControl">
   <DockPanel>
    <TabPanel DockPanel.Dock="Top" IsItemsHost="True"/>
    <Border Background="White" BorderBrush="#DCE4EF" BorderThickness="1" CornerRadius="10" Padding="2"><ContentPresenter ContentSource="SelectedContent"/></Border>
   </DockPanel>
  </ControlTemplate></Setter.Value></Setter>
 </Style>
 <Style TargetType="DataGridColumnHeader"><Setter Property="Background" Value="#EAF0F8"/><Setter Property="Foreground" Value="#294D76"/><Setter Property="Padding" Value="10,9"/><Setter Property="FontWeight" Value="SemiBold"/></Style>
 <Style TargetType="DataGridCell"><Setter Property="Padding" Value="6"/><Setter Property="BorderThickness" Value="0"/></Style>
</ResourceDictionary>
""";
        var resources=(ResourceDictionary)XamlReader.Parse(xaml);
        foreach(var key in resources.Keys)window.Resources[key]=resources[key];
    }
}
