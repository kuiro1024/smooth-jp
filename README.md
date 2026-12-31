# Smooth 日本語改造版（ガラスの屈折と、Mac風のウィンドウボタンつき）

Windows 11 のタスクバーなどを置き換える [Smooth](https://github.com/fursonek/smooth) の、個人による改造版です。
本家の作者とは関係ありません。無保証です。

- 上に細い情報バー、下にMac風のドック
- 後ろが曲がって見えるガラス（アクリルにも切り替えられます）
- ウィンドウの最小化・最大化・閉じるが、Mac風の黄・緑・赤の丸になります（設定で戻せます）
- Win＋ホイールで画面を拡大（カーソルのあるモニターだけ）
- 上のバーの高さを変えられます。MacBook Pro 14インチの画面（3024x1964）につないだときは、ノッチを避けて並びます
- 日本語対応

## 入れ方

1. [Releases](../../releases/latest) から `Smooth-JP.zip` をダウンロードします。
2. zipを右クリック → プロパティ →「許可する」にチェックを入れます（渡した人を信用できる場合だけ）。
3. すべて展開して、`install.cmd` をダブルクリックします。
4. 管理者の確認で「はい」を押します。屈折の部品のためで、最初の1回だけです。

消すときは `uninstall.cmd` です。

## 必ず読んでください

- 屈折の部品は、Windowsの画面を描くしくみ（DWM）の中に入り込んで動きます。**オンラインゲームのチート対策に引っかかるおそれがあります。** 対戦ゲームをする人は、展開したフォルダーのターミナルで `.\install.cmd -NoRefraction` を実行し、屈折なしで入れてください。屈折なしでも、Mac風のボタンは使えます。
- 相性が悪いと、画面が一瞬消えることがあります。2回続くと自動で止まります。
- 動作を確認したのは、ビルド26300のPC 1台だけです。屈折が入るのは26100以上28000未満で、それ以外はアクリル表示になります。
- 署名がないので、Windowsやウイルス対策ソフトの警告が出ることがあります。

くわしくは [はじめに読んでください](package/はじめに読んでください.txt) にあります。

## 中身

| 場所 | 内容 |
|---|---|
| `crates/` | Smooth本体（Rust）。本家 0.6.0 からの改造 |
| `refraction/source/` | 屈折とウィンドウボタンの部品（C++）。OpenFluidGlassからの改造 |
| `refraction/*.ps1` | 屈折の部品を入れる・更新する・消すスクリプト |
| `package/` | zipに入れる導入スクリプトと説明書 |

ビルド: 本体は `cargo build --release --locked -p smooth-shell`、部品は `refraction/source/OpenGlass/OpenGlass.Legacy.vcxproj` をVisual Studioでビルドします。

## ライセンス

[GNU GPL v3](LICENSE) です。人に渡すときは、ソースも一緒に渡してください。2026年12月に改造しました。

- [Smooth](https://github.com/fursonek/smooth)（本家の説明: [README.upstream.md](README.upstream.md)）
- [OpenFluidGlass](https://github.com/DreY85/OpenFluidGlass)
- [OpenGlass](https://github.com/ALTaleX531/OpenGlass)
