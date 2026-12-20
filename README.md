# DX12_VertexTransform

DirectX 12 で **頂点変換だけ** を使って、回転する立方体を描画するサンプルです。
ライティングやテクスチャは使わず、ワールド・ビュー・プロジェクション行列で頂点を変換する処理に絞っています。

解説記事: [DirectX 12で頂点変換だけを使って立方体を回転させる｜Visual Studio 2026用ソリューション付き](https://massie0414.com/index.php/game_production/directx/directx12/18414/)

![実行画面: 頂点カラーのグラデーションが付いた立方体が回転している](docs/screenshot.png)

## 動作環境

- Windows 10 / 11 (x64)
- Visual Studio 2026 (「C++ によるデスクトップ開発」ワークロード)
  - プラットフォームツールセット: `v145`
  - Windows 10/11 SDK (インストール済みの最新版を使用)
- DirectX 12 対応 GPU (無い場合は WARP によるソフトウェア描画で動作)

## ビルドと実行

### Visual Studio から

1. `DX12_VertexTransform.sln` を開く
2. 構成を `Debug|x64` または `Release|x64` にする
3. F5 で実行

### コマンドラインから

```powershell
& "C:\Program Files\Microsoft Visual Studio\18\Community\MSBuild\Current\Bin\MSBuild.exe" DX12_VertexTransform.sln /p:Configuration=Release /p:Platform=x64
```

実行ファイルは `x64\Release\DX12_VertexTransform.exe` に出力されます。

## 操作

| キー | 動作 |
| ---- | ---- |
| Esc  | 終了 |

## ファイル構成

```
DX12_VertexTransform.sln               ソリューションファイル
DX12_VertexTransform/
  DX12_VertexTransform.vcxproj         プロジェクトファイル
  main.cpp                             プログラム本体 (HLSL も埋め込み)
docs/
  screenshot.png                       実行画面のスクリーンショット
```

## 仕組み

### 頂点シェーダ

頂点座標に行列を 1 回掛けて、クリップ空間へ変換するだけです。

```hlsl
cbuffer Transform : register(b0)
{
    float4x4 gWorldViewProj;
};

VSOutput VSMain(VSInput input)
{
    VSOutput output;
    output.position = mul(float4(input.position, 1.0f), gWorldViewProj);
    output.color    = input.color;
    return output;
}
```

ピクセルシェーダは頂点カラーをそのまま出力します。

### 変換行列

CPU 側で DirectXMath を使い、毎フレーム次の行列を合成します。

- **ワールド行列**: 経過時間に応じた Y 軸・X 軸回転
- **ビュー行列**: `XMMatrixLookAtLH` (カメラ位置 `(0, 0, -6)` から原点を見る)
- **プロジェクション行列**: `XMMatrixPerspectiveFovLH` (視野角 60°)

HLSL の `float4x4` は既定で列優先 (column_major) なので、合成した行列を転置してから渡しています。

### 行列の渡し方

定数バッファは使わず、ルートシグネチャの **ルート定数** (32bit 値 × 16 = 4x4 行列 1 つ) で
`SetGraphicsRoot32BitConstants` を使って頂点シェーダへ直接渡しています。

### その他

- シェーダはソースに文字列として埋め込み、実行時に `D3DCompile` でコンパイルします (`vs_5_0` / `ps_5_0`)。
- 頂点・インデックスバッファは小さな静的データなので、簡単のため UPLOAD ヒープに直接置いています。
- Debug ビルドでは D3D12 デバッグレイヤーを有効にします (グラフィックスツールがインストールされている場合)。
