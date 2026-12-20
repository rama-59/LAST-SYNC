using System.Windows;
using System.Windows.Controls;

namespace GoBattleControl;

internal sealed partial class MainWindow
{
    readonly TextBlock mapStatus = Label("未取得"), mapActualText = Label("未取得"), mapOperation = Label("操作なし");
    readonly ComboBox mapMode = new() { Width = 230, HorizontalAlignment = HorizontalAlignment.Left };
    readonly ListBox mapChoices = new() { SelectionMode = SelectionMode.Multiple, Height = 240, DisplayMemberPath = "Display" };
    Button? mapApply, mapReload, mapAbandon;
    MapState? mapActual, mapDraftBase;
    MapPending? mapPending;
    bool mapDirty, mapLoading, mapCurrent;

    void BuildMapsTab(TabControl tabs)
    {
        var panel = Panel(); Tab(tabs, "次の試合のマップ", panel);
        panel.Children.Add(Heading("ホスト全体のマップ設定"));
        panel.Children.Add(Label("選択中のVMには依存しません。新しく作成する試合だけに反映し、進行中の試合は変更しません。"));
        panel.Children.Add(mapStatus); panel.Children.Add(mapActualText); panel.Children.Add(mapOperation);
        mapMode.Items.Add(new ComboBoxItem { Content = "固定（1マップ）", Tag = "fixed" });
        mapMode.Items.Add(new ComboBoxItem { Content = "ランダム（選択した候補から）", Tag = "random" });
        mapMode.SelectedIndex = 0;
        Field(panel, "選択方式", mapMode); Field(panel, "通常マップの候補（クリックで選択・解除）", mapChoices);
        mapMode.SelectionChanged += (_, _) => MapDraftChanged();
        mapChoices.SelectionChanged += (_, _) => MapDraftChanged();
        mapApply = Button("マップ変更を確認して適用", ApplyMaps);
        mapReload = Button("マップの編集を破棄 / 実値を読込", () => { LoadMapDraft(); return Task.CompletedTask; });
        mapAbandon = Button("マップの未確認結果を手動解除", AbandonMapPending);
        panel.Children.Add(Row(mapApply, mapReload, mapAbandon));
        panel.Children.Add(Label("固定では1件、ランダムでは1件以上を選択してください。結果が不明なときは同じIDで照会し、自動再送しません。"));
    }
    void MapDraftChanged()
    {
        if (!mapLoading) mapDirty = true;
        UpdateEnabled();
    }
    MapPolicy MapDraft() => new((mapMode.SelectedItem as ComboBoxItem)?.Tag as string ?? "", mapChoices.SelectedItems.Cast<MapEntry>().Select(x => x.ID).ToArray());
    void UpdateMapsEnabled()
    {
        var free = !busy && api != null && pending == null && mapPending == null && !HasMatchPolicyPending;
        if (mapApply != null) mapApply.IsEnabled = mapDirty && free && authenticated && mapCurrent && mapDraftBase != null && MapDraft().Valid(mapDraftBase.Catalog);
        if (mapReload != null) mapReload.IsEnabled = free && mapCurrent && mapActual != null;
        if (mapAbandon != null) mapAbandon.IsEnabled = !busy && api != null && mapPending != null;
        mapMode.IsEnabled = mapChoices.IsEnabled = free && mapCurrent;

    }
    void LoadMapDraft()
    {
        if (mapActual == null || mapPending != null) return;
        mapLoading = true;
        try
        {
            mapDraftBase = mapActual;
            mapMode.SelectedIndex = mapActual.Policy.Mode == "fixed" ? 0 : 1;
            mapChoices.ItemsSource = mapActual.Catalog;
            mapChoices.SelectedItems.Clear();
            foreach (var entry in mapActual.Catalog.Where(x => mapActual.Policy.Maps.Contains(x.ID))) mapChoices.SelectedItems.Add(entry);
            mapDirty = false;
        }
        finally { mapLoading = false; }
        UpdateEnabled();
    }
    void DisconnectMaps()
    {
        mapCurrent = false; mapActual = null; mapDraftBase = null;
        mapLoading = true;
        try { mapChoices.ItemsSource = null; mapDirty = false; }
        finally { mapLoading = false; }
        mapStatus.Text = mapActualText.Text = "未接続";
        if (mapPending != null) mapOperation.Text = $"結果未確認・同じ接続先への再接続後に照会します / ID: {mapPending.ID}";
    }
    async Task RefreshMaps(CancellationToken ct)
    {
        mapCurrent = false;
        if (mapPending is { } p)
        {
            try
            {
                var r = await api!.Request("/v1/map-requests/" + p.ID, ct);
                ct.ThrowIfCancellationRequested(); ResolveMaps(r, false);
            }
            catch (Exception) when (!ct.IsCancellationRequested) { mapOperation.Text = $"結果未確認・同じIDで照会中（再送しません） / ID: {p.ID}"; }
        }
        await Section(async () =>
        {
            var r = await api!.Request("/v1/maps", ct); ct.ThrowIfCancellationRequested();
            if (r.Status == 404) { mapStatus.Text = "このサーバーはマップ設定APIに対応していません。他のタブは引き続き利用できます。"; return; }
            if (r.Status is 401 or 403) authenticated = false;
            if (!r.Ok) throw new System.IO.IOException($"HTTP {r.Status}: {r.Summary}");
            AcceptMapState(MapState.Parse(r.Body));
        }, mapStatus, ct);
    }
    void AcceptMapState(MapState state)
    {
        mapActual = state; mapCurrent = true;
        mapActualText.Text = $"現在: {(state.Policy.Mode == "fixed" ? "固定" : "ランダム")} / {string.Join("、", state.Policy.Maps.Select(id => state.Catalog.Single(x => x.ID == id).Label))}";
        mapStatus.Text = $"実値更新 {DateTime.Now:HH:mm:ss} / revision {state.Revision}";
        if (mapDirty && mapDraftBase != null && (mapDraftBase.Instance != state.Instance || mapDraftBase.Revision != state.Revision))
            mapStatus.Text += "\n編集中にサーバーの状態が変わりました。編集を破棄して実値を読み込んでください。";
        if (!mapDirty && mapPending == null && !HasMatchPolicyPending) LoadMapDraft();
    }
    async Task ApplyMaps()
    {
        if (!authenticated || ssh is not { Alive: true } || !mapCurrent || pending != null || mapPending != null || HasMatchPolicyPending)
            throw new ArgumentException("最新のマップ設定を取得し、未確認の操作結果を解決してください。");
        var original = mapDraftBase ?? throw new ArgumentException("実値を読み込んでください。");
        if (mapActual == null || original.Instance != mapActual.Instance || original.Revision != mapActual.Revision)
            throw new ArgumentException("編集中に設定が変わりました。編集を破棄して実値を読み込んでください。送信していません。");
        var desired = MapDraft();
        if (!desired.Valid(original.Catalog)) throw new ArgumentException("固定は1件、ランダムは1件以上の通常マップを選択してください。");
        var labels = desired.Maps.Select(id => original.Catalog.Single(x => x.ID == id).Display);
        if (MessageBox.Show(this, $"ホスト: {host.Text.Trim()}\n対象: 全VMの次回以降の新しい試合\nrevision: {original.Revision}\n方式: {(desired.Mode == "fixed" ? "固定" : "ランダム")}\n{string.Join("\n", labels)}\n\n進行中の試合は変更しません。適用しますか？", "マップ設定の確認", MessageBoxButton.YesNo, MessageBoxImage.Question) != MessageBoxResult.Yes) return;
        var p = new MapPending(Guid.NewGuid().ToString("N"), host.Text.Trim(), original.Instance);
        mapPending = p; mapCurrent = false; mapOperation.Text = $"送信中 / ID: {p.ID}";
        try
        {
            var r = await api!.Request("/v1/maps", lifetime!.Token, new { request_id = p.ID, instance_id = original.Instance, expected_revision = original.Revision, policy = desired.Payload });
            lifetime.Token.ThrowIfCancellationRequested(); ResolveMaps(r, true);
        }
        catch (Exception) { mapOperation.Text = $"結果未確認・再送せず照会します / ID: {p.ID}"; }
    }
    void ResolveMaps(ApiReply reply, bool posted)
    {
        if (mapPending is not { } p) return;
        if (p.IsTerminal(reply))
        {
            mapOperation.Text = $"操作結果: {reply.Summary} / ID: {p.ID}"; mapPending = null;
            if (reply.Ok) { mapDirty = false; AcceptMapState(MapState.Parse(reply.Body.GetProperty("state"))); }
            return;
        }
        // Only a direct rejection confirms non-application. Unknown lookup IDs never do.
        if (posted && reply.Status is 400 or 409 && reply.Body.TryGetProperty("error", out _) &&
            (!reply.Body.TryGetProperty("request_id", out var id) || id.GetString() == p.ID))
        {
            mapOperation.Text = $"適用前に拒否: {reply.Summary} / ID: {p.ID}。実値を確認してください。"; mapPending = null; return;
        }
        mapOperation.Text = $"結果未確認: {reply.Summary} / ID: {p.ID}（再送しません）";
    }
    async Task AbandonMapPending()
    {
        if (mapPending == null) return;
        if (MessageBox.Show(this, "結果は不明のままです。サーバー側の処理を取り消す操作ではありません。追跡を解除し、実値を再取得しますか？", "マップ設定の結果未確認", MessageBoxButton.YesNo, MessageBoxImage.Warning) != MessageBoxResult.Yes) return;
        mapPending = null; mapDirty = false; mapOperation.Text = "結果の追跡を手動解除しました。再送はしていません。";
        await RefreshMaps(lifetime!.Token);
    }
}
