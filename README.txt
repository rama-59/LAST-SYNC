LAST SYNC   |   オンライン対戦FPS
HAL大阪　ゲーム制作学科　原田 煌牙

離れた相手と撃ち合うとき、画面で狙った位置と、射撃がサーバーに届いたときの
位置にはずれがあります。自分の操作にすぐ反応しながら、勝敗をサーバーで
判定できるように、クライアントとサーバーの両方を実装しました。

作品紹介   https://sites.google.com/view/haradakouga-portfolio/
プレイ動画 https://www.youtube.com/watch?v=sKvfO2P87P4

■ 1台のPCでBotと対戦する
Windows 11 x64、Visual Studio 2026（C++によるデスクトップ開発、MSVC v145、
Windows SDK、C++ CMake ツール）、Go 1.22以降が必要です。
初回はGoの依存パッケージを取得できる環境で実行してください。

1. Git LFS を有効にしてから、次のコマンドで取得します。
   git lfs install
   git clone https://github.com/rama-59/LAST-SYNC.git
2. LAST-SYNC フォルダーで Build.bat を実行します。
3. 完了したら StartLocal.bat を実行します。外部サーバーへの登録は不要です。
4. ゲームで「1対1」を選び、「マッチングに参加」を押します。
   約20秒待つと空き枠にBotが入ります。試合中はコンソールを開いたままにします。
5. ゲームを閉じるか、コンソールで Q または Enter を押すと終了します。

移動は WASD、視点はマウス、射撃は左クリック。Shift でダッシュ、Ctrl でしゃがみます。
起動できない場合は別のクライアントを終了し、TCP 28081 と UDP 28015 の使用状況を確認してください。

■ 通信で工夫したこと
自分の移動はサーバーの返答を待たずに反映し、確定した位置との差を補正します。
相手の移動は受信した位置の間を補って描画します。射撃時にはサーバーが位置の
履歴をたどり、撃った瞬間の相手に照準が合っていたかを判定します。

■ コードの読みどころ
HKClientRuntime    入力の予測と補正、他プレイヤーの位置補間、通信と描画の接続
GoBattle/server   試合の進行、射撃時点の位置を使った命中判定、相手ごとの状態配信
GoLobby           マッチング、試合プロセスの管理、対戦先の案内
HKGameShared      ゲームの共通処理
HKengine          DirectX 11による描画、衝突判定、リソース管理
Protocol          通信のデータ定義
Tests             通信の互換性や同期処理のテスト

■ 使用素材・ライブラリ
キャラクター・モーション   Mixamo
効果音ラボ   https://soundeffect-lab.info/
Kenney（CC0）     Data/Models/Portfolio/SOURCES.json
Noto Sans JP       Data/Fonts/OFL.txt
Assimp             HKengine/99-ThirdParty/Assimp/NOTICE.txt
DirectXTex         HKengine/99-ThirdParty/Include/DirectXTex/LICENSE.txt
Dear ImGui         HKengine/99-ThirdParty/Include/imgui/LICENSE.txt
